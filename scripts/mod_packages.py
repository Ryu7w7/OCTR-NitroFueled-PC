"""Native launcher adapter for declarative Mod packages. Author: tcosi. GPL-2.0-or-later."""
from pathlib import Path
import atexit,json,os,shutil,sys,uuid,subprocess
from functools import lru_cache
sys.path.insert(0,str(Path(__file__).resolve().parent))
from mod_components import copy_tree,save_json,save_digests,apply_shader,under
from mod_library import scan,prune_packages,PREFIX
from mod_session import launch_lock,adopt_mod_profile
ACTIVE=None

class PatchOverlap(ValueError):
    """Two patches of the executable write the same bytes: `owners`, their keys"""
    def __init__(self,first,second):
        super().__init__('Overlapping executable patches: '+first+' / '+second);self.owners=(first,second)

@lru_cache(maxsize=8)
def engine_features(executable,digest):
    """Negotiate features once per engine, without any per-mod build allowlist."""
    try:
        result=subprocess.run([str(executable),'--mod-capabilities'],capture_output=True,text=True,
            timeout=15,creationflags=getattr(subprocess,'CREATE_NO_WINDOW',0))
        value=json.loads(result.stdout) if result.returncode==0 else {}
        return value if isinstance(value,dict) else {}
    except (OSError,ValueError,subprocess.TimeoutExpired):return {}

def preflight(profile,config,selection,extra_dirs=(),title_id='CUSA13795',app_version='01.21',game=None):
    from prepare import parse_self
    from patches import all_external_patches,external_selection,read_settings,render_patches,compile_external,eboot_segments,optional_game_patch,tacho_pack_patches
    elf,*_=parse_self(((Path(game) if game is not None else profile/'game')/'eboot.bin').read_bytes())
    settings=read_settings(Path(config))  # run.py passes bbport.ini's path as text without a widescreen layout
    selected=(external_selection(all_external_patches([profile/'patches',*extra_dirs],app_version,title_id),selection,settings)
              +tacho_pack_patches(settings,app_version,title_id)+render_patches(settings))
    claims=[]
    for key,path,meta in selected:
        # Built-in render patches have no XML path.
        mod_content=path is not None and path.name=='OCTR-Mod-Content.xml'
        writes=compile_external([(key,path,meta)],eboot_segments(elf),elf,
            strict=mod_content,require_verification=mod_content)
        if len(writes)!=len(list(meta.iter('Line'))):
            # A bundled game patch (60 FPS, motion blur) whose code this build of the update
            # lacks starts without it, as without mods; anything else must apply whole.
            if not writes and optional_game_patch(key):
                print('OCTR mods: '+key+' is not in this game executable; starting without it',flush=True)
                continue
            raise ValueError('Incomplete executable patch: '+key)
        for offset,data in writes:
            for old,raw,owner in claims:
                if offset<old+len(raw) and old<offset+len(data):raise PatchOverlap(owner,key)
            claims.append((offset,data,key))
    print('OCTR mods:',len(claims),'verified non-overlapping executable writes',flush=True)
    return len(claims)

KEEP_SESSIONS = 3


def prune_sessions(sessions, keep=KEEP_SESSIONS):
    """Deletes old mod sessions (settings, logs and shader cache), keeping the `keep` latest.
    Saves are never in them: a session plays on the player's own (BB_PROGRESS_DIR). A session
    from before v0.7.6 that crashed or is unfinished stays, as its saves may be the only copy.
    Returns the deleted folders."""
    sessions = Path(sessions)
    if not sessions.is_dir():
        return []
    from cache_cleanup import discard_tree, linked
    found = sorted((p for p in sessions.iterdir() if p.is_dir() and not linked(p)),
                   key=lambda p: p.stat().st_mtime, reverse=True)
    for session in found:
        discard_tree(session/'cache-before-reset')
    deleted = []
    for session in found[keep:]:
        try:
            ended = json.loads((session / 'result.json').read_text()).get('exit_code') == 0
        except (OSError, ValueError, AttributeError):
            ended = False
        if ended or not (session / 'user/savedata').is_dir():
            shutil.rmtree(session, ignore_errors=True)
            deleted.append(session)
    return deleted


def finish(code):
    if ACTIVE is None:return
    session,state=ACTIVE
    save_json(session/'result.json',{'exit_code':code})

def prepare(port,data,environment,game,config,prepare_only=False,log=print):
    """The launch's mods. The port's own packages (scripts/tacho_cnk.py) are on by default: one that does not go with
    the player's mods, patches or game files is left out, it never stops the launch. Nor do two mods whose code
    patches overlap: one of them is left out."""
    before=dict(environment);left=set()
    def restore():
        for key in [k for k in environment if k not in before]:del environment[key]
        environment.update(before)
    # First without the optional ones (Crash Nitro Kart, loadouts): one of them that fails used to take the
    # Grand Prix and the port's racers with it.
    for own,gone in ((True,"Crash Nitro Kart and the loadouts"),('content',"the port's own packages"),(False,'')):
        while True:
            try:return _prepare(port,data,environment,game,config,prepare_only,log,own,left)
            except PatchOverlap as error:
                out=loser(error.owners)
                if out is None or out in left:reason=error
                else:
                    left.add(out);restore()
                    log('OCTR mods: '+out+' is left out of this launch: '+str(error));continue
                if not OWN_PACKAGES:raise
            except (OSError,ValueError,RuntimeError,LookupError) as error:
                if not OWN_PACKAGES:raise
                reason=error
            log('OCTR mods: '+gone+' are left out of this launch ('+str(reason)+')');restore();break

PATCH_OWNER='OCTR-Mod-Content.xml/'
def loser(owners):
    """Of two executable patches' keys, the package to leave out: the one lower in the list (RANKED, the last launch's
    packages, the first wins; a patch of the port or of the player's list is above them all). None: no package."""
    names=[key.removeprefix(PATCH_OWNER).split(': ')[0] if key.startswith(PATCH_OWNER) else None for key in owners]
    ours=[n for n in names if n in RANKED]
    return max(ours,key=RANKED.index) if ours else None
RANKED=[]

def in_order(names,content,prefer=()):
    """The packages, the one that wins a file first: the port's content (everyone online has it), the player's mods in
    the order the player gave them (Mods page; by name without one) and the port's optional packages"""
    prefer=list(prefer);rank=lambda n:0 if n in content else 2 if n in OWN_PACKAGES else 1
    return sorted(names,key=lambda n:(rank(n),prefer.index(n) if n in prefer else len(prefer),n.casefold(),n))

def settle(root,names,content,game,config,state,log,prefer=()):
    """What can go together, (names, fix, notes). Two mods that change the same file: the first in the list (in_order)
    has it, and the other one loses that file only, not the rest of it. Whole archives are taken apart for it
    (scripts/mod_merge.py). A mod that changes the executable is left out whole, as its code counts on all its files;
    so is one that is left with nothing. A mod that needs another one goes over it. The port's packages are never
    taken apart. fix: mod_content.placed. notes: [(mod, kind, other, files)], for the Mods page."""
    import mod_content as nx,mod_options,tacho_cnk,mod_merge,mod_format as fmt
    names=in_order(names,content,prefer);notes=[]
    info={n:nx.metadata(nx.package_folder(root,n)) for n in names}
    needs=lambda a,b:any(r['id']==b for r in info[a].get('requires',[]))
    title=lambda n:info[n].get('name') or nx.zip_entries(root).get(n,{}).get('name') or n
    def drop(out,kind,other,why,files=()):
        gone=[out]
        for n in names:   # and the mods that need it
            if any(needs(n,g) for g in gone) and n not in gone:gone.append(n)
        log('OCTR mods: '+out+' is left out of this launch: '+why);notes.append((out,kind,other,list(files)))
        for n in gone[1:]:
            log('OCTR mods: '+n+' is left out of this launch: it needs '+out);notes.append((n,'needs',out,[]))
        names[:]=[n for n in names if n not in gone]
    # Mods that cannot be on at the same time, whatever their files: the lower one goes out.
    for n in list(names):
        if n not in names:continue
        above=names[:names.index(n)]
        other=next((o for o in above if o in info[n].get('conflicts',[]) or n in info[o].get('conflicts',[])),None)
        if other:drop(n,'out',other,'its author or that of '+other+' says they do not go together');continue
        try:nx.launch_settings(root,[n],config)
        except ValueError:continue   # alone neither: prepare() says why
        try:nx.launch_settings(root,above+[n],config)
        except ValueError as error:drop(n,'out',above[-1],str(error))
    settings=nx.launch_settings(root,names,config) if names else {}
    options=mod_options.load(state/'options.json')
    flat=lambda n:fmt.resolve(info[n],settings,options.get(n))[1] if 'schemaVersion' in info[n] else {}
    for n in list(names):
        if n not in names:continue
        mine=flat(n)
        for other in names[:names.index(n)]:
            theirs=flat(other)
            key=next((k for f in ('settings','environment') for k,v in mine.get(f,{}).items() if theirs.get(f,{}).get(k,v)!=v),None)
            if key:drop(n,'out',other,other+' sets another value of '+key);break
    store=state/'extensions/split';fix={'split':{},'skip':{}};whole=set()
    def divide(n,target):
        """Takes a mod's whole archive apart; False when it is not one, or it cannot be"""
        if n in OWN_PACKAGES or '::' in target or (n,target) in whole or not target.startswith('archives/') or mod_merge.family(target):return False
        whole.add((n,target))
        item=next((i for i in nx.placed(root,n,settings,options,moves,fix) if i[0]==target),None)
        if item is None:return False
        op,folder=item[2],item[3]
        if op is not None and op['kind']!='game_file':return False
        try:done=mod_merge.split(game,target,nx.under(folder,op['payload'] if op else target),store,log) if op or (folder/target).is_file() else \
            mod_merge.split(game,target,next(s for p,s in nx.mods.mod_files(folder) if p.as_posix().casefold()==target),store,log)
        except (OSError,ValueError,IndexError,AssertionError,StopIteration) as error:
            log('OCTR mods: '+target+' of '+n+' stays whole ('+str(error)+')');return False
        if done is None:return False
        fix['split'].setdefault(n,{})[target]=str(done);return True
    while True:
        moves=nx.update_moves(root,names,game,settings,options,content)
        found=nx.clashes(root,names,game,settings,options,moves,fix)
        if not found:break
        _,first,second=found[0];pair=[k for k,a,b in found if {a,b}=={first,second}]
        out=first if needs(second,first) else second
        other=first if out==second else second
        files=sorted(set(pair));shown=', '.join(files[:3])+(', ...' if len(files)>3 else '')
        if out==tacho_cnk.CNK_ID and options.get(out,{}).get('track-order'):
            # only its track list is in the way of a track mod: the rest of it stays
            options[out]=dict(options[out],**{'track-order':False})
            mod_options.save(state/'options.json',out,info[out],options[out])
            log("OCTR mods: Crash Nitro Kart's track order is off in this launch: "+other+' changes the same list ('+shown+')')
            continue
        why="it replaces the port's own content (" if other in content else 'it changes the same files as '+other+' ('
        mine=flat(out)
        if needs(other,out) and (out in OWN_PACKAGES or mine.get('patches')):   # an add-on of a mod that must stay whole
            out,other=other,out;mine=flat(out);why='it changes the same files as '+other+' ('
        if out in OWN_PACKAGES or mine.get('patches') or any(op['kind'].startswith('shader_') for op in mine.get('operations',[])):
            drop(out,'out',other,why+shown+')',files);continue
        divided=False
        for target in {k.split('::')[0] for k in pair}:
            for n in (out,other):divided|=divide(n,target)
        if divided:continue
        taken=set(pair)
        for target in pair:   # the whole outfit goes with the mod that has one of its archives
            group=mod_merge.family(target)
            if group:taken|={i[0] for i in nx.placed(root,out,settings,options,moves,fix) if mod_merge.family(i[0])==group}
        fix['skip'][out]=sorted({*fix['skip'].get(out,()),*taken})
        left=nx.placed(root,out,settings,options,moves,fix)
        if not left:
            fix['skip'].pop(out);fix['split'].pop(out,None);drop(out,'out',other,why+shown+')',files);continue
        log('OCTR mods: '+other+' has priority over '+out+' in '+str(len(taken))+' file(s) ('+shown+'); the rest of '+out+' is used')
        notes.append((out,'files',other,sorted(taken)))
    fix={k:{n:v for n,v in d.items() if n in names} for k,d in fix.items()}
    mod_merge.prune(store,[p for d in fix['split'].values() for p in d.values()])
    return names,fix,[(out,kind,title(other),files) for out,kind,other,files in notes]

def save_notes(state,notes):
    """mod-state/conflicts.txt, a line per mod that lost something in the last launch (the launcher's Mods page):
    mod, "files", "out" or "needs", the name of the other one, how many files, the first of them"""
    clean=lambda s:' '.join(str(s).split())
    text=''.join('\t'.join((out,kind,clean(other),str(len(files)),', '.join(files[:12])))+'\n' for out,kind,other,files in notes)
    target=state/'conflicts.txt'
    if not text:target.unlink(missing_ok=True);return
    state.mkdir(parents=True,exist_ok=True);target.write_text(text,encoding='utf-8')

OWN_PACKAGES=[]

def _prepare(port,data,environment,game,config,prepare_only,log,own=True,without=()):
    global ACTIVE
    OWN_PACKAGES.clear()
    from patches import external_patches,external_selection,read_settings
    import mods
    import mod_content as nx
    for key in ('BB_MOD_FILE_MAP','BB_MOD_FILE_DIRS','BB_MOD_SOURCE_GAME','BB_MOD_ARCHIVE_PLAN','BB_MOD_PACKAGES_USED','BB_OWN_CONTENT'):
        environment.pop(key,None)
    import mod_file_paths
    mod_file_paths.configure({})
    root=Path(environment.get('BB_MODS_DIR',Path(data)/'mods'))
    # Preserve the zero-package path, including custom patches/settings/data locations.
    if environment.get('BB_MODS_ENABLED','1')=='0':return Path(game),str(config)
    from game_check import sfo_info
    game_info=sfo_info(game)
    title_id,app_version=game_info.get('TITLE_ID'),game_info.get('APP_VER')
    supported=title_id in ('CUSA13795','CUSA14876') and app_version=='01.21'
    if not root.is_dir():
        # The release's zip carries no empty folders, so a new install has no mods folder until the Mods page is
        # opened: the port's own content (the Grand Prix, its racers) was left out, and nothing said so.
        if not supported:return Path(game),str(config)
        root.mkdir(parents=True,exist_ok=True)
    state=root.parent/'mod-state'
    lock=launch_lock(state);lock.__enter__()
    try:
        # BB_MOD_LIBRARY_DIR: where the library's patch file goes (run.sh: the data folder's
        # patches/, as the Linux package's own folder is read-only); the bundled patches/ otherwise.
        library=Path(environment.get('BB_MOD_LIBRARY_DIR') or Path(port)/'patches')
        builtin,content={},{}
        try:  # Tacho: the port's own packages the player turned on in the game's Options
            import tacho_cnk
            builtin=tacho_cnk.active(environment,data,title_id,root,game) if supported and own is True else {}
        except (OSError,ValueError,KeyError,ImportError) as error:  # the game starts without them
            log('Crash Nitro Kart / loadouts: '+str(error))
        try:  # the port's own content (scripts/builtin_content.py)
            import builtin_content
            if supported and own:content=builtin_content.active(environment,data,title_id,log)
            builtin.update(content)
        except (OSError,ValueError,KeyError,ImportError) as error:
            log('Built-in content: '+str(error))
        OWN_PACKAGES.extend(builtin)
        catalog=scan(root,library,list(builtin.values()))
        for message in catalog['messages']:log('OCTR mods: '+message)
        selection=Path(environment.get('BB_PATCHES_CONFIG',Path(data)/'patches.json'))
        if not supported:
            # Every package ships a mods folder: a game the packages cannot target (EU 1.00, no
            # readable param.sfo) starts as before, and is refused only with a package enabled.
            enabled=json.loads(selection.read_text()).get('enabled',[]) if selection.exists() else []
            if any(key.startswith(PREFIX) and key.removeprefix(PREFIX) in catalog['entries'] for key in enabled):
                raise ValueError('Mod packages require a supported CTR edition at 01.21 (this game: '+
                    (title_id or 'unknown')+' '+(app_version or 'unknown version')+')')
            if catalog['entries'] or catalog['messages']:environment['BB_MODS_ENABLED']='0'  # not loose mods
            lock.__exit__(None,None,None);return Path(game),str(config)
        patchdir=Path(environment.get('BB_PATCHES_DIR',Path(port)/'patches'))
        found=external_patches(patchdir,app_version,title_id)
        if library.resolve()!=patchdir.resolve():
            found+=[p for p in external_patches(library,app_version,title_id) if p[0].startswith(PREFIX)]
        selected=external_selection(found,selection,read_settings(Path(config)))
        names=[key.removeprefix(PREFIX) for key,_,_ in selected if key.startswith(PREFIX)]
        names+=[n for n in builtin if n in catalog['entries'] and n not in names]
        # The port's own content (scripts/builtin_content.py) is everyone's: a player's mod that replaces the same
        # files or archive entries is left out, not the content (it would conflict, and online the others would
        # not see what this player sees).
        own_content=[n for n in content if n in names]
        if own_content:environment['BB_OWN_CONTENT']=','.join(own_content)  # racer_registry's base
        overlapped=[(n,'out','',[]) for n in names if n in without]   # prepare(): their code patches
        names=[n for n in names if n not in without];fix=None;notes=[]
        names=[n for n in names if not any(r['id'] in without for r in nx.metadata(nx.package_folder(root,n)).get('requires',[]))]
        if len(names)>1:
            prefer=json.loads(selection.read_text(encoding='utf-8')).get('mod_order',[]) if selection.exists() else []
            names,fix,notes=settle(root,names,own_content,game,config,state,log,prefer if isinstance(prefer,list) else [])
        RANKED[:]=names;save_notes(state,overlapped+notes)
        # The performance report's mods (scripts/perf_report.py): BB_MODS_ENABLED=0 below only
        # keeps loose mods out, so the packages in use are named here.
        if names:environment['BB_MOD_PACKAGES_USED']=','.join(names)
        original=json.loads(selection.read_text()) if selection.exists() else {'enabled':[],'disabled':[]}
        # A problem with one of the port's own packages leaves that one out, and says nothing about the player's mods
        # (an enabled one that is not installed here is not a damaged one).
        own_files=tuple(Path(p).name+':' for p in builtin.values())
        problems=[m for m in catalog['messages'] if not m.startswith(own_files)]
        if problems and any(key.startswith(PREFIX) and key.removeprefix(PREFIX) not in catalog['entries'] for key in original.get('enabled',[])):
            raise ValueError('An enabled mod could not be validated; check the OCTR mod messages')
        if catalog['entries'] or catalog['messages']:environment['BB_MODS_ENABLED']='0'  # own validated selection
        if not names:lock.__exit__(None,None,None);return Path(game),str(config)
        shutil.copy2(config,state/'bbport.ini')
        prefs=state/'selection.json';save_json(prefs,{'order':names,'disabled':[n for n in catalog['entries'] if n not in names]})
        plan=nx.prepare(port,state,game,root,prefs,state/'bbport.ini',environment,log=log,fix=fix)
        save_digests()
        import struct
        file_count,=struct.unpack_from('<I',plan['file_map'].read_bytes(),8)
        if file_count and engine_features(nx.engine(port),plan['engine']).get('file_overlays')!=1:
            raise ValueError('This engine lacks native mod file redirection. Update the engine and launcher together; no game-copy fallback is permitted.')
        prune_sessions(state/'sessions')
        # (in a try without the port's packages these would be taken for old ones)
        if own is True:prune_packages(root,catalog,log)
        # A short name: the engine's shader cache and the settings' own files go deeper still, and with 32 letters
        # here a launcher in a folder of 160 lost all the port's content (Windows' 259 characters).
        session=state/'sessions'/uuid.uuid4().hex[:8];session.mkdir(parents=True)
        user=session/'user';user.mkdir()
        # One save for the player, with or without mods: the session writes saves and trophies to
        # the player's own folder. The separate mod profile of earlier versions is merged once.
        progress=Path(environment.get('BB_USER_DIR',Path(data)/'user')).resolve();progress.mkdir(parents=True,exist_ok=True)
        for message in adopt_mod_profile(state,progress):log('OCTR mod saves: '+message)
        environment['BB_PROGRESS_DIR']=str(progress)
        cache=state/'extensions/vanilla-cache'/plan['engine']
        if cache.exists():
            from cache_cleanup import prune
            prune(cache,'CUSA13795/profile.bin',r'[0-9a-f]{64}',log)
            copy_tree(cache,user/'cache')
        elif (progress/'cache').exists():copy_tree(progress/'cache',user/'cache')  # the player's shaders so far
        if environment.get('BB_CLEAR_SHADER_CACHE')=='1' and (user/'cache').exists():
            from cache_cleanup import discard_tree
            discard_tree(user/'cache',log)
        ini=session/'bbport.ini';ini.write_text(''.join(k+'='+v+'\n' for k,v in plan['settings'].items()),encoding='utf-8')
        snapshot=session/'patches.json';save_json(snapshot,original)
        writes=preflight(plan['profile'],ini,snapshot,title_id=title_id,app_version=app_version,game=plan['game'])
        if plan['has_shaders'] and not prepare_only:
            from mod_shaders import ensure_shaders
            ensure_shaders(port,state,game,user,plan,environment,lambda stage,message:print(message,flush=True))
            for op,folder in plan['operations']:
                if op['kind'].startswith('shader_'):apply_shader(under(user,op['target']),op,folder)
        save_json(session/'launch.json',{'packages':names,'variants':plan['variants'],'writes':writes,
            'resolution':plan['selection_settings'].get('output_res'),'online':plan['settings'].get('online','0')})
        environment.update(plan['environment'])
        # Discord invites are written by the launcher beside its original config,
        # including while the game runs with this session's isolated settings.
        environment['BB_LAUNCHER_CONFIG']=str(Path(config).resolve())
        environment.update(BB_CONFIG=str(ini),BB_USER_DIR=str(user),BB_PROGRESS_DIR=str(progress),BB_PATCHES_DIR=str(plan['profile']/'patches'),BB_PATCHES_CONFIG=str(snapshot),BB_MODS_ENABLED='0',BB_CLEAR_SHADER_CACHE='0',BB_MOD_ARCHIVE_PLAN=str(plan['archive_plan']),BB_MOD_FILE_MAP=str(plan['file_map']),BB_MOD_FILE_DIRS=str(plan['file_dirs']),BB_MOD_SOURCE_GAME=str(game))
        mod_file_paths.configure(environment)
        log('OCTR mod session: '+', '.join(names)+' at '+str(plan['selection_settings'].get('output_res')))
        log('Mod session (settings, logs, shader cache): '+str(session)+'; saves and trophies: '+str(progress))
        ACTIVE=(session,state);atexit.register(lock.__exit__,None,None,None)
        return plan['game'],str(ini)
    except BaseException:
        lock.__exit__(*sys.exc_info());raise

if __name__=='__main__':
    import argparse
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--scan',type=Path,required=True,metavar='PORTABLE_ROOT')
    parser.add_argument('--remove',metavar='MOD_ID')
    parser.add_argument('--configure',metavar='MOD_ID')
    parser.add_argument('--option',action='append',default=[],metavar='ID=VALUE')
    parser.add_argument('--expected-sha',metavar='ZIP_SHA256')
    args=parser.parse_args()
    if args.remove and args.configure:parser.error('Choose remove or configure')
    if bool(args.remove or args.configure)!=bool(args.expected_sha):parser.error('--remove/--configure requires --expected-sha')
    if args.option and not args.configure:parser.error('--option requires --configure')
    if args.configure:
        from mod_library import configure
        values={}
        for value in args.option:
            key,sep,choice=value.partition('=')
            if not sep or key in values:parser.error('Invalid or duplicate --option')
            values[key]=choice
        configure(args.scan/'mods',args.scan/'patches',args.configure,args.expected_sha,values)
        print('Mod options saved.')
    elif args.remove:
        from mod_library import remove
        print('Mod moved to:',remove(args.scan/'mods',args.scan/'patches',args.remove,args.expected_sha))
    else:
        with launch_lock(args.scan/'mod-state'):
            result=scan(args.scan/'mods',args.scan/'patches')
        for message in result['messages']:print(message)
        print('Mod packages:',len(result['entries']))
