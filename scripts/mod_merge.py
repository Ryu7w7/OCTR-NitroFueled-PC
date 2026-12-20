"""Two mods that change the same archive of the game: each keeps the entries it really changes.
Most mods ship a whole archive with a few entries changed. split() compares it with the player's own copy of the game
and gives those entries as archive_asset operations (scripts/mod_overlays.py), so another mod's entries of the same
archive fit beside them. The load order and the file by file winner follow the mod kit of bine (deadinside28).
SPDX-License-Identifier: GPL-2.0-or-later
"""
from pathlib import Path
import json,os,re,shutil,tempfile
from archive_patch import encrypted
from archive_reader import Archive
from mod_components import kept_sha,long_path,save_json,sha_bytes

RAW=0xffffffff
# An outfit's archives go together: one mod's model with another's textures is neither of them.
OUTFIT=re.compile(r'archives/(.+?)_(?:cutscene_)?(?:skins|materials?)\.pak\Z')

def family(target):
    """The name the archives of one outfit share; None for any other file"""
    m=OUTFIT.match(target.split('::')[0]);return m.group(1) if m else None

def related(a,b):
    """Whether two claimed keys (scripts/mod_content.py) are one file, or one is inside the other"""
    return a==b or a.startswith(b+'::') or b.startswith(a+'::')

def stored(a,f):
    """An entry as the archive has it (kind, block table, bytes), without unpacking it; None when that is not known"""
    if f['compression']==RAW:return (RAW,(),memoryview(a.data)[f['offset']:f['offset']+f['size']])
    size=f['size'];shift=7 if size<=127*a.sector else 15 if size<=32767*a.sector else 31
    table=a.tables[{7:2,15:1,31:0}[shift]];first=f['compression']&0xfffffff;blocks=table[first:first+(size+32767)//32768]
    if not blocks:return None
    last=blocks[-1];at=f['offset']+(last&((1<<shift)-1))*a.sector;prefix=4 if a.version>=13 else 2
    end=at+((size-1)%32768+1 if not last>>shift else prefix+5+int.from_bytes(a.data[at:at+prefix],'little'))
    return (f['compression']>>28,blocks,memoryview(a.data)[f['offset']:min(end,len(a.data))])

def same(a,f,b,g):
    if f['size']!=g['size']:return False
    if a.version==b.version and a.sector==b.sector:
        one,two=stored(a,f),stored(b,g)
        try:
            if one and two and one[:2]==two[:2] and one[2]==two[2]:return True
            if one and two and one[0]==two[0]==RAW:return False
        finally:
            for s in (one,two):
                if s:s[2].release()
    return a.extract(f)==b.extract(g)

def split(game,key,source,store,log=print):
    """The folder with a whole archive's changes (split.json: archive_asset operations, and their payloads), kept in
    store for the next launches. None when the archive cannot be taken apart: the game has none of that name, or the
    mod's has other entries than the game's."""
    name=key.removeprefix('archives/');folder=Path(game)/'archives'
    own=next((p for p in folder.iterdir() if p.name.casefold()==name),None) if folder.is_dir() else None
    if own is None or encrypted(own) or encrypted(source):return None
    stat=own.stat();done=Path(store)/sha_bytes(json.dumps([1,kept_sha(source),own.name,stat.st_size,stat.st_mtime_ns]).encode())[:24]
    if (done/'split.json').is_file():return done
    mod=Archive(source)
    try:
        original=Archive(own)
        try:
            theirs={f['path'].casefold():f for f in mod.files}
            if len(theirs)!=len(mod.files) or theirs.keys()!={f['path'].casefold() for f in original.files}:return None
            Path(store).mkdir(parents=True,exist_ok=True)
            log('OCTR mods: comparing '+own.name+' of a mod with the game, to load only what it changes')
            staging=long_path(tempfile.mkdtemp(prefix='stage-',dir=store))
            try:
                operations=[]
                for f in original.files:
                    changed=theirs[f['path'].casefold()]
                    if same(mod,changed,original,f):continue
                    before,after=original.extract(f),mod.extract(changed)
                    if before==after:continue
                    payload='%d.bin'%f['index'];(staging/payload).write_bytes(after)
                    operations.append({'kind':'archive_asset','archive':own.name,'asset':f['path'],'index':f['index'],
                        'original_sha256':sha_bytes(before),'patched_sha256':sha_bytes(after),'payload':payload})
                save_json(staging/'split.json',operations);os.replace(staging,long_path(done))
            except BaseException:
                shutil.rmtree(staging,ignore_errors=True);raise
        finally:original.data.close();original._file.close()
    finally:mod.data.close();mod._file.close()
    return done

def operations(folder):return json.loads((Path(folder)/'split.json').read_text(encoding='utf-8'))

def prune(store,used):
    """Deletes the comparisons no mod of this launch uses"""
    from cache_cleanup import linked
    store=Path(store);keep={Path(p).name for p in used}
    for p in store.iterdir() if store.is_dir() and not linked(store) else ():
        if p.is_dir() and not linked(p) and p.name not in keep and re.fullmatch(r'[0-9a-f]{24}|stage-\w+',p.name):
            shutil.rmtree(long_path(p),ignore_errors=True)
