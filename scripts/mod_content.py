"""Shared package discovery and composition for OCTR. Author: tcosi.
SPDX-License-Identifier: GPL-2.0-or-later
"""
from pathlib import Path
import json,os,shutil,tempfile,time
import xml.etree.ElementTree as ET
import mods
import mod_format as fmt
from mod_library import folder as package_folder,entries as zip_entries
from mod_components import kept_sha as sha,sha_bytes,under,regular_tree,snapshot,read_ini,save_json,long_path,plain_path

def engine(root):
    """The game executable: bin/sacredfire.exe on Windows; on Linux bin/sacredfire in a packaged
    build (BB_PREBUILT, the AppImage), else build.sh's out/sacredfire; the first that exists."""
    root=Path(root)
    if os.name=='nt':return root/'bin/sacredfire.exe'
    names=['bin/sacredfire','out/sacredfire'] if os.environ.get('BB_PREBUILT') else ['out/sacredfire','bin/sacredfire']
    return next((root/n for n in names+['bin/sacredfire.exe'] if (root/n).is_file()),root/names[0])

def metadata(folder):
    path=Path(folder)/'mod.json'
    return json.loads(path.read_text(encoding='utf-8')) if path.is_file() else {}
def extended(folder):return 'schemaVersion' in metadata(folder)

def overlay_files(cache):
    files=[cache/'archive-plan.json']
    for name in ('files','archives','patches'):
        files.extend(regular_tree(cache/name))
    return {p.relative_to(cache).as_posix():sha(p) for p in files}

def discard_unfinished(overlays,log):
    """The preparations that never became a profile (a launch that failed or was closed): up to v0.9.9 each stayed
    in the disk, about 1 GB per launch. The caller holds the mod session's lock, so none is in use."""
    from cache_cleanup import discard_tree,linked
    if not overlays.is_dir():return
    left=[p for p in overlays.iterdir() if p.name.startswith('building-') and p.is_dir() and not linked(p)]
    for folder in left:discard_tree(folder,log)
    if left:log(f'OCTR mods: {len(left)} unfinished preparation(s) of earlier launches removed')

def publish_profile(staging,cache,log):
    """Publish generated mod metadata, allowing transient Windows locks to clear."""
    for attempt in range(8):
        try:
            os.replace(staging,cache)
            return
        except OSError as error:
            # Never overwrite another prepared directory or retry unrelated errors.
            if getattr(error,'winerror',None) not in (5,32,33) or cache.exists() or attempt==7:
                raise
            if attempt==0:log('Waiting briefly for Windows to release the prepared mod folder...')
            time.sleep(.1*(attempt+1))
def discover(root):
    root=Path(root)
    if not root.exists():return []
    found=set()
    for name in zip_entries(root):
        folder=package_folder(root,name)
        if folder.is_dir():
            m=metadata(folder)
            if 'schemaVersion' in m:fmt.validate_manifest(m)
            found.add(name)
    return sorted(found,key=lambda s:(s.casefold(),s))
def selected(root,config):
    available=discover(root)
    prefs=json.loads(Path(config).read_text()) if Path(config).is_file() else {}
    for key in ('order','disabled'):
        if not isinstance(prefs.get(key,[]),list) or not all(isinstance(n,str) for n in prefs.get(key,[])):raise ValueError('Invalid mod selection '+key)
    return list(dict.fromkeys(n for n in [*prefs.get('order',[]),*available] if n in available and n not in prefs.get('disabled',[])))
def operation_keys(op):
    # Texts claim object::field under their entry: packages changing different texts of one
    # entry compose, and a whole-entry edit of it still conflicts with them.
    if op['kind']=='localized_strings':
        keys=['archives/'+op['archive']+'::'+op['asset']+'::'+name+'::'+field for name,fields in op['strings'].items() for field in fields]
    elif op['kind']=='archive_asset':keys=['archives/'+op['archive']+'::'+op['asset']]
    elif op['kind'].startswith('shader_'):keys=['@shader/'+op['target']]
    else:keys=[op['target']]
    return [key.casefold() for key in keys]
def claims(folder,settings=None,options=None):
    folder=Path(folder)
    if not extended(folder):return [(p.as_posix().casefold(),source) for p,source in mods.mod_files(folder)]
    m=fmt.validate_manifest(metadata(folder));items=[]
    for r in m['files']:
        if r['file'].startswith('archives/'):items.append((r['file'].casefold(),under(folder,r['file'])))
    alternatives=[fmt.resolve(m,settings,options)[1]] if settings is not None else [flat for _,flat in fmt.expanded_variants(m)]
    operations=[op for flat in alternatives for op in flat.get('operations',[])]
    for op in operations:items.extend((key,folder/'mod.json') for key in operation_keys(op))
    return list(dict(items).items()) if settings is None else items
def mod_files(folder):return [(Path(key),source) for key,source in claims(folder)]
def contents(folder,settings=None,options=None):
    """{claimed key: (digest of what it puts there, its operation or None)}: what two mods claiming one key are told
    apart by; a key not here (texts, shaders) has nothing to compare."""
    folder=Path(folder)
    if not extended(folder):return {p.as_posix().casefold():(sha(source),None) for p,source in mods.mod_files(folder)}
    m=fmt.validate_manifest(metadata(folder));flat=fmt.resolve(m,settings,options)[1] if settings is not None else m
    found={r['file'].casefold():(r['sha256'],None) for r in m['files'] if r['file'].startswith('archives/')}
    for op in flat.get('operations',[]):
        if op['kind']=='archive_asset':found[('archives/'+op['archive']+'::'+op['asset']).casefold()]=(op['patched_sha256'],op)
        elif op['kind']=='game_file':found[op['target'].casefold()]=(op['patched_sha256'],op)
    return found
def update_moves(root,names,game=None,settings=None,options=None,first=()):
    """{(mod, 'archives/updateN.pak'): its own number} for the mods whose update archive has the number of another
    mod's. Every racer or skin mod ships update4.pak, as the port's own content does, and only one file can have that
    name: each gets the next free one, the game loads them all in order, and scripts/racer_registry.py makes one
    registration of theirs. `first` (the port's content) keep theirs."""
    from mod_overlays import update_number
    asked=[];used=set()
    if game is not None:used={n for n in (update_number(p.name) for p in (Path(game)/'archives').glob('update*.pak')) if n}
    theirs=set(used)
    for name in sorted(names,key=lambda n:n not in first):
        folder=package_folder(root,name);chosen=(options or {}).get(name)
        keys=[key for key,_ in claims(folder,settings,chosen)];what=contents(folder,settings,chosen)
        for key in dict.fromkeys(keys):
            number=update_number(key[9:]) if key.startswith('archives/') else None
            if not number or number<3:continue
            used.add(number)
            replaces=(what.get(key,(None,None))[1] or {}).get('original_sha256') is not None   # the game's own file
            if number not in theirs and not replaces and not any(k.startswith(key+'::') for k in keys):asked.append((name,key,number))
    taken=set();moves={}
    for name,key,number in asked:
        if number in taken:
            while number in used:number+=1
            used.add(number);moves[name,key]='archives/update%d.pak'%number
        taken.add(number)
    return moves
def placed(root,name,settings=None,options=None,moves=None,fix=None):
    """[(key, digest, operation, its folder)] of what a mod puts in the launch, after what fix takes from it.
    fix (scripts/mod_packages.py settle): {'split':{mod:{archive key: scripts/mod_merge.py's folder}},'skip':{mod:[keys]}}"""
    from mod_merge import operations,related
    folder=package_folder(root,name);chosen=(options or {}).get(name);what=contents(folder,settings,chosen)
    divided=(fix or {}).get('split',{}).get(name,{});skip=(fix or {}).get('skip',{}).get(name,());out=[]
    for key,_ in claims(folder,settings,chosen):
        target=(moves or {}).get((name,key),key)
        if target not in divided:out.append((target,*what.get(key,(None,None)),folder));continue
        for op in operations(divided[target]):out.append((operation_keys(op)[0],op['patched_sha256'],op,Path(divided[target])))
    return [item for item in out if not any(related(item[0],key) for key in skip)]
def clashes(root,names,game=None,settings=None,options=None,moves=None,fix=None):
    """[(key, earlier mod, later mod)]: what two mods change and cannot both have. The same bytes from both, and
    changes to different parts of one asset (mod_overlays.combined), go together."""
    from mod_overlays import combined
    from mod_components import payload_bytes
    from mod_merge import related
    owners={};found=[];merged={}   # by archive or file: related keys always share that part
    for name in names:
        for target,digest,op,folder in placed(root,name,settings,options,moves,fix):
            together=True;others=owners.setdefault(target.split('::')[0],[])
            for prior,owner,other in others:
                if owner==name or not related(target,prior):continue
                if target==prior and digest and digest==other[0]:continue
                if target==prior and game is not None and op and other[1] and op['kind']==other[1]['kind']=='archive_asset':
                    try:
                        original=game_entry(game,op)
                        if target not in merged:merged[target]=payload_bytes(other[1],other[2],original)
                        merged[target]=combined(original,merged[target],payload_bytes(op,folder,original));continue
                    except (OSError,ValueError,IndexError,KeyError):pass
                found.append((target,owner,name));together=False
            if together:others.append((target,name,(digest,op,folder)))
    return found
def without(name,operations,fix):
    """A mod's [(operation, folder)] after fix: its divided archives as their entries, without what another mod has"""
    from mod_merge import operations as entries,related
    divided=(fix or {}).get('split',{}).get(name,{});skip=(fix or {}).get('skip',{}).get(name,())
    gone=lambda key:key in divided or any(related(key,k) for k in skip)
    out=[]
    for op,folder in [*operations,*((op,Path(p)) for p in divided.values() for op in entries(p))]:
        if op['kind']=='localized_strings' and skip:
            base='archives/'+op['archive']+'::'+op['asset']+'::'
            strings={obj:{f:t for f,t in fields.items() if not gone((base+obj+'::'+f).casefold())} for obj,fields in op['strings'].items()}
            strings={obj:fields for obj,fields in strings.items() if fields}
            if strings:out.append((dict(op,strings=strings),folder))
        elif not any(gone(key) for key in operation_keys(op)):out.append((op,folder))
    return out
def game_entry(game,op):
    """The game's own bytes of the archive entry an archive_asset operation changes"""
    from archive_reader import Archive
    a=Archive(Path(game)/'archives'/op['archive'])
    try:
        entry=a.files[op['index']]
        if entry['path']!=op['asset']:raise ValueError('Archive asset/index mismatch: '+op['asset'])
        return a.extract(entry)
    finally:a.data.close();a._file.close()
def launch_settings(root,names,config):
    """The settings the mods' variants are chosen by (as prepare)"""
    from mod_variants import choose
    base=read_ini(config);base.setdefault('widescreen_layout','off')
    return choose([metadata(package_folder(root,n)) for n in names],base)[0]
def conflicts(root,config,settings=None,options=None,game=None,moves=None,fix=None):
    from mod_options import load as load_options
    saved_options=options if options is not None else load_options(Path(root).parent/'mod-state/options.json')
    names=selected(root,config);problems=[];installed={n:metadata(package_folder(root,n)) for n in names}
    for name in names:
        m=installed[name]
        if 'schemaVersion' in m:
            for r in m.get('requires',[]):
                dep=installed.get(r['id'])
                if dep is None:problems.append(name+': enable dependency '+r['id'])
                elif not fmt.matches(dep.get('version',''),r['version']):problems.append(name+': dependency '+r['id']+' needs '+r['version'])
            for other in m.get('conflicts',[]):
                if other in installed:problems.append(name+': incompatible with '+other)
    visiting=set();visited=set()
    def visit(name):
        if name in visiting:
            problems.append('Dependency cycle involving '+name);return
        if name in visited:return
        visiting.add(name)
        for dep in installed[name].get('requires',[]):
            if dep['id'] in installed:visit(dep['id'])
        visiting.remove(name);visited.add(name)
    for name in names:visit(name)
    if settings is not None:problems=[key+': '+a+' / '+b for key,a,b in clashes(root,names,game,settings,saved_options,moves,fix)]+problems
    return list(dict.fromkeys(problems))

def has_extended(root,config):return any((n in zip_entries(root) or extended(package_folder(root,n))) for n in selected(root,config))

def prepare(root,state,game,mod_root,selection,base_config,environment,log=print,fix=None):
    root=Path(root).resolve();state=Path(state).resolve();game=Path(game).resolve();mod_root=Path(mod_root)
    from prepare import sfo
    game_info=sfo((game/'sce_sys/param.sfo').read_bytes())
    title_id,app_version=game_info.get('TITLE_ID'),game_info.get('APP_VER')
    if title_id not in ('CUSA13795','CUSA14876') or app_version!='01.21':
        raise ValueError('Mod packages require a supported CTR edition at 01.21')
    from mod_options import load as load_options,effective as effective_options
    saved_options=load_options(state/'options.json')
    base=read_ini(base_config)
    base.setdefault('widescreen_layout','off')
    problems=conflicts(mod_root,selection,options=saved_options)
    if problems:raise ValueError('Mod conflicts: '+'; '.join(problems))
    names=selected(mod_root,selection)
    from mod_variants import choose
    base,automatic_settings=choose([metadata(package_folder(mod_root,n)) for n in names],base)
    moves=update_moves(mod_root,names,game,base,saved_options,[n for n in environment.get('BB_OWN_CONTENT','').split(',') if n])
    problems=conflicts(mod_root,selection,base,saved_options,game,moves,fix)
    if problems:raise ValueError('Mod conflicts: '+'; '.join(problems))
    for (name,key),target in moves.items():log('OCTR mods: '+name+': '+key.split('/')[-1]+' goes as '+target.split('/')[-1]+' (another mod has that one)')
    packages=[];operations=[];settings={};overrides={};patches=[];whole=[]
    runtime=sha(engine(root))
    effective=base.copy();source_state=snapshot(game);chosen_variants={}
    from mod_merge import related
    stays=lambda name,target:target.casefold() not in (fix or {}).get('split',{}).get(name,{}) and \
        not any(related(target.casefold(),key) for key in (fix or {}).get('skip',{}).get(name,()))
    added={}  # mod -> the archives it adds (whole files, new or replaced game files)
    for name in names:
        folder=package_folder(mod_root,name)
        if extended(folder):
            raw=fmt.validate_folder(folder)
            option_values=effective_options(raw,saved_options.get(name))
            variant,m=fmt.resolve(raw,base,option_values)
            if variant:chosen_variants[name]=variant
            if m['id']!=name:raise ValueError('Package ID/folder mismatch: '+name)
            compat=m['compatibility']
            # Compatibility is established from affected assets and executable sites,
            # not a whole-file executable or engine allowlist.
            if compat['online']=='offline-only' and environment.get('BB_ONLINE',effective.get('online','0'))=='1':
                raise ValueError(name+': offline-only until online compatibility is tested. Set online=0 in this profile bbport.ini.')
            for field,target in (('settings',settings),('environment',overrides)):
                for key,value in m.get(field,{}).items():
                    if key in target and target[key]!=value:raise ValueError('Conflicting '+field+': '+key)
                    target[key]=value
            placed=lambda target:moves.get((name,target.casefold()),target)   # update_moves: its own number
            m=dict(m,operations=[dict(op,target=placed(op['target'])) if op['kind']=='game_file' else op for op in m.get('operations',[])])
            kept=without(name,[(op,folder) for op in m['operations']],fix);operations.extend(kept)
            for patch_name in m.get('patches',[]):
                patch_path=under(folder,patch_name)
                patch_xml=ET.parse(patch_path).getroot()
                patch_ids=[node.text for node in patch_xml.findall('./TitleID/ID')]
                if patch_ids!=[title_id] or any(meta.get('AppVer')!=app_version for meta in patch_xml.iter('Metadata')):
                    raise ValueError(name+': executable patch targets a different game edition/version')
                patches.append((patch_path,name))
            files=[(under(folder,r['file']),placed(r['file'])) for r in m['files'] if r['file'].startswith('archives/') and stays(name,placed(r['file']))]
            whole.extend(files);added[name]=[target for _,target in files]+[op['target'] for op,_ in kept if op['kind']=='game_file']
            packages.append({'id':name,'manifest':sha(folder/'mod.json'),'variant':variant,'options':option_values})
        else:
            files=[(Path(moves.get((name,path.as_posix().casefold()),path.as_posix())),source) for path,source in mods.mod_files(folder)]
            files=[(path,source) for path,source in files if stays(name,path.as_posix())]
            operations.extend(without(name,[],fix))
            whole.extend((source,path.as_posix()) for path,source in files)
            added[name]=[path.as_posix() for path,_ in files]
            packages.append({'id':name,'files':[[p.as_posix(),sha(s)] for p,s in files]})
    effective.update(settings)
    for name in names:
        raw=metadata(package_folder(mod_root,name))
        m=fmt.resolve(raw,base,saved_options.get(name))[1] if 'schemaVersion' in raw else raw
        for key,values in m.get('constraints',{}).items():
            if effective.get(key) not in values:raise ValueError(name+': '+key+' must be one of '+', '.join(values))
    identity={'game':str(game),'target':[title_id,app_version],'target_policy':1,'source_files':source_state,'packages':packages,'settings':effective,
        'environment':overrides,'engine':runtime,'run':sha(root/'run.py'),
        'patch_compiler':sha(root/'scripts/patches.py'),'racer_registry':sha(Path(__file__).with_name('racer_registry.py')),
        'generators':{name:sha(Path(__file__).with_name(name)) for name in (
            'mod_content.py','mod_components.py','mod_format.py','mod_overlays.py',
            'nitro_components.py','nitro_format.py','mod_file_paths.py')},
        'base_patches':{p.name:sha(p) for p in (root/'patches').glob('*.xml')}}
    if fix and (fix.get('split') or fix.get('skip')):
        identity['fix']={'skip':fix.get('skip',{}),'split':{n:{k:Path(p).name for k,p in d.items()} for n,d in fix.get('split',{}).items()},
            'mod_merge':sha(Path(__file__).with_name('mod_merge.py'))}
    if moves:identity['update_moves']=sorted([n,k,t] for (n,k),t in moves.items())
    key=sha_bytes(json.dumps(identity,sort_keys=True).encode())[:24]
    # New namespace: old full-game profiles must never be reused by this loader.
    # The extended form (mod_components.long_path): a folder deep in the player's disk and a mod's long
    # file names pass Windows' 259 characters, and the launch then left the packages out. The engine
    # is told the usual form (plain_path) of the files it opens.
    cache=long_path(state)/'extensions/overlays'/key;ready=cache/'ready.json'
    from cache_cleanup import discard_tree
    discard_unfinished(cache.parent,log)
    if ready.exists():
        r=json.loads(ready.read_text())
        if r['identity']!=identity or r['files']!=overlay_files(cache):
            raise ValueError('Prepared files changed; preserved for inspection: '+str(plain_path(cache)))
    else:
        cache.parent.mkdir(parents=True,exist_ok=True)
        staging=Path(tempfile.mkdtemp(prefix='building-',dir=cache.parent))
        try:
            log('Preparing mod overlays (no game copies): '+', '.join(names))
            (staging/'files').mkdir()
            for op,folder in operations:
                if op['kind']=='game_file':
                    original=under(game,op['target'])
                    if op.get('original_sha256') is None:
                        if original.exists():raise ValueError('Expected a new file: '+op['target'])
                        data=under(folder,op['payload']).read_bytes()
                        if sha_bytes(data)!=op['patched_sha256']:raise ValueError('Replacement checksum mismatch')
                    else:
                        if sha(original)!=op['original_sha256']:raise ValueError('Original content checksum mismatch')
                        data=under(folder,op['payload']).read_bytes()
                        if sha_bytes(data)!=op['patched_sha256']:raise ValueError('Replacement checksum mismatch')
                    # Only the mod's replacement content, never an unchanged game file.
                    dest=under(staging/'files',op['target']);dest.parent.mkdir(parents=True,exist_ok=True);dest.write_bytes(data)
            # Racers of several mods: one registration (racer_registry.py) in the highest update archive.
            import racer_registry
            sources=[];whole_sources={target.casefold():source for source,target in whole}
            for name in names:
                for target in added.get(name,[]):
                    if racer_registry.update_number(target) is None:continue
                    staged=under(staging/'files',target)
                    sources.append((name,target,staged if staged.is_file() else whole_sources[target.casefold()],added[name]))
            merged=racer_registry.prepare(game,staging/'files',sources,log,
                [n for n in environment.get('BB_OWN_CONTENT','').split(',') if n])
            if merged:save_json(staging/'registry.json',{'target':merged})
            records=[{'operation':op,'folder':str(folder)} for op,folder in operations if op['kind'] in ('archive_asset','localized_strings')]
            save_json(staging/'archive-plan.json',records)
            from mod_overlays import compose
            compose(game,staging/'archives',[(r['operation'],r['folder']) for r in records],{})
            (staging/'patches').mkdir()
            for p in (root/'patches').glob('*.xml'):shutil.copy2(p,staging/'patches'/p.name)
            if (staging/'patches/OCTR-Mod-Content.xml').exists():raise ValueError('Reserved generated patch filename is already used')
            xml=ET.Element('Patch');ids=ET.SubElement(xml,'TitleID');ET.SubElement(ids,'ID').text=title_id
            for path,name in patches:
                for meta in ET.parse(path).getroot().iter('Metadata'):
                    meta.set('Name',name+': '+meta.get('Name',''));meta.set('isEnabled','true');xml.append(meta)
            ET.ElementTree(xml).write(staging/'patches/OCTR-Mod-Content.xml',encoding='utf-8',xml_declaration=True)
            if source_state!=snapshot(game):raise ValueError('Original game changed while preparing the view')
            save_json(staging/'ready.json',{'identity':identity,
                'files':overlay_files(staging)})
            publish_profile(staging,cache,log)
        except BaseException:
            discard_tree(staging,log);raise   # about 1 GB; the error says what stopped it
    from cache_cleanup import prune
    prune(cache, 'ready.json', r'[0-9a-f]{24}', log)
    # Full PAKs/loose files are read directly from mod storage by the engine.
    registry=json.loads((cache/'registry.json').read_text())['target'].casefold() if (cache/'registry.json').exists() else None
    staged={p.relative_to(cache/'files').as_posix().casefold() for p in regular_tree(cache/'files')}
    once={}   # two mods with the same file (clashes: the same bytes): one redirection
    for source,target in whole:
        if target.casefold()!=registry and target.casefold() not in staged:once.setdefault(target.casefold(),(Path(target),source))
    replacements=list(once.values())
    replacements.extend((p.relative_to(cache/'files'),p) for p in regular_tree(cache/'files'))
    from mod_overlays import file_map
    file_map(game,cache/'file-map.bin',cache/'directories',replacements)
    # Its patches are read by the launch's own scripts, the rest by the engine too.
    profile=plain_path(cache) if len(str(plain_path(cache)))<150 else cache
    return {'profile':profile,'game':game,'archive_plan':plain_path(cache/'archive-plan.json'),'file_map':plain_path(cache/'file-map.bin'),
            'file_dirs':plain_path(cache/'directories'),'settings':effective,'environment':overrides,'operations':operations,
            'engine':runtime,'packages':names,'variants':chosen_variants,
            'selection_settings':base,'automatic_settings':automatic_settings,
            'has_shaders':any(op['kind'].startswith('shader_') for op,_ in operations)}
