"""Two mods that change the same archive or file: the order of the list, the file by file winner and the whole archives
taken apart (scripts/mod_merge.py, scripts/mod_packages.py settle). Synthetic archives only; no game data."""
import json,unittest
from contextlib import nullcontext
from pathlib import Path
from unittest.mock import patch
import test_mod_packages as fixtures
import mod_packages as adapter
import mod_file_paths
from archive_reader import Archive
from mod_components import save_json,sha_bytes

A={'ui/one.igz':b'one original','ui/two.igz':b'two original','ui/three.igz':b'three original'}

class MergeTests(fixtures.PackageTests):
    def pak(self,entries):
        from graphics_tab import write_archive
        class Template:flags=1
        path=self.root/'pak.tmp'
        write_archive(path,[(p,p,i<<8,d) for i,(p,d) in enumerate(entries.items())],Template)
        return path.read_bytes()
    def archive(self,name,entries=A):
        (self.game/'archives').mkdir(exist_ok=True);(self.game/'archives'/name).write_bytes(self.pak(entries))
    def whole(self,ident,changes,name='hud.pak',base=A,**more):
        """A mod with the whole archive, as most are"""
        data=self.pak({**base,**changes});original=(self.game/'archives'/name)
        m=self.manifest(ident)|{'requiresCapabilities':['game-files',*(['dependencies'] if 'requires' in more else [])],'operations':[{'kind':'game_file','target':'archives/'+name,
            'original_sha256':sha_bytes(original.read_bytes()) if original.exists() else None,'patched_sha256':sha_bytes(data),'payload':'a.pak'}]}|more
        self.package(ident,m,{'a.pak':data})
    def play(self,*names,order=()):
        from mod_library import PREFIX
        save_json(self.prefs,{'enabled':[PREFIX+n for n in names],'disabled':[],'mod_order':list(order)});self.prepare()
        return self.environment['BB_MOD_PACKAGES_USED'].split(',')
    def entries(self,name='hud.pak'):
        """What the game reads of the archive in the prepared launch"""
        from item_rules import current
        from mod_overlays import compose
        records=json.loads(Path(self.environment['BB_MOD_ARCHIVE_PLAN']).read_text(encoding='utf-8'))
        with patch.object(mod_file_paths,'_settings',self.environment):
            made=compose(self.game,self.root/'made',[(r['operation'],r['folder']) for r in records],{})
            path=mod_file_paths.resolve(self.game/'archives'/name)
        a=Archive(path)
        try:return {f['path']:current(a,path,f,made.get('/app0/archives/'+name)) for f in a.files}
        finally:a.data.close();a._file.close()
    def notes(self):
        p=self.port/'mod-state/conflicts.txt'
        return [l.split('\t') for l in p.read_text(encoding='utf-8').splitlines()] if p.exists() else []
    def test_two_whole_archives_with_different_changes_go_together(self):
        self.archive('hud.pak');self.whole('one',{'ui/one.igz':b'ONE'});self.whole('two',{'ui/two.igz':b'TWO, longer than before'})
        self.assertEqual(self.play('one','two'),['one','two'])
        self.assertEqual(self.entries(),{**A,'ui/one.igz':b'ONE','ui/two.igz':b'TWO, longer than before'})
        self.assertEqual(self.notes(),[])
    def test_the_same_entry_is_of_the_first_in_the_list(self):
        self.archive('hud.pak')
        self.whole('one',{'ui/one.igz':b'1','ui/three.igz':b'3 of one'});self.whole('two',{'ui/one.igz':b'two','ui/two.igz':b'2 of two'})
        self.assertEqual(self.play('one','two'),['one','two'])
        self.assertEqual(self.entries(),{'ui/one.igz':b'1','ui/two.igz':b'2 of two','ui/three.igz':b'3 of one'})
        self.assertEqual(self.notes(),[['two','files','one','1','archives/hud.pak::ui/one.igz']])
        self.assertEqual(self.play('one','two',order=['two','one']),['two','one'])
        self.assertEqual(self.entries(),{'ui/one.igz':b'two','ui/two.igz':b'2 of two','ui/three.igz':b'3 of one'})
        self.assertEqual(self.notes()[0][:3],['one','files','two'])
    def test_an_archive_with_other_entries_is_not_taken_apart(self):
        self.archive('hud.pak');self.whole('one',{'ui/new.igz':b'added'});self.whole('two',{'ui/two.igz':b'2'})
        self.archive('map.pak')
        self.assertEqual(self.play('one','two'),['one'])
        self.assertEqual(self.notes()[0][:3],['two','out','one'])
    def test_an_outfit_is_never_half_of_each_mod(self):
        for n in ('driverx_outfit_a_skins.pak','driverx_outfit_a_materials.pak','other.pak'):self.archive(n)
        def skin(ident,names):
            ops,files=[],{}
            for n in names:
                data=self.pak({**A,'ui/one.igz':ident.encode()+n.encode()});files[n]=data
                ops.append({'kind':'game_file','target':'archives/'+n,'original_sha256':sha_bytes((self.game/'archives'/n).read_bytes()),'patched_sha256':sha_bytes(data),'payload':n})
            self.package(ident,self.manifest(ident)|{'requiresCapabilities':['game-files'],'operations':ops},files)
        skin('one',['driverx_outfit_a_skins.pak']);skin('two',['driverx_outfit_a_skins.pak','driverx_outfit_a_materials.pak','other.pak'])
        self.assertEqual(self.play('one','two'),['one','two'])
        original=(self.game/'archives/other.pak').read_bytes()
        self.assertEqual(self.read_game('archives/driverx_outfit_a_materials.pak'),original)
        self.assertNotEqual(self.read_game('archives/other.pak'),original)
        self.assertEqual(self.notes()[0][3],'2')
    def test_an_add_on_goes_over_the_mod_it_needs(self):
        self.archive('hud.pak');self.whole('aaa',{'ui/one.igz':b'base','ui/two.igz':b'base 2'})
        self.whole('zzz',{'ui/one.igz':b'add-on'},requires=[{'id':'aaa','version':'>=1.0.0'}])
        self.play('aaa','zzz');self.assertEqual(self.entries(),{**A,'ui/one.igz':b'add-on','ui/two.igz':b'base 2'})
    def test_mods_declared_incompatible_start_with_the_first(self):
        self.package('one',self.manifest('one')|{'requiresCapabilities':['dependencies'],'conflicts':['two']});self.package('two')
        self.assertEqual(self.play('one','two'),['one']);self.assertEqual(self.notes()[0][:3],['two','out','one'])
        self.assertEqual(self.play('one','two',order=['two']),['two'])
    def test_overlapping_code_patches_leave_one_mod_out(self):
        self.package('one');self.package('two')
        from mod_library import PREFIX
        save_json(self.prefs,{'enabled':[PREFIX+'one',PREFIX+'two'],'disabled':[]});calls=[]
        def preflight(*args,**more):
            calls.append(1)
            if len(calls)==1:raise adapter.PatchOverlap('OCTR-Mod-Content.xml/two: Speed','OCTR-Mod-Content.xml/one: Jump')
            return 0
        self.environment={}
        with patch.object(adapter,'preflight',preflight),patch.object(adapter,'engine_features',return_value={'file_overlays':1}),patch.object(adapter,'launch_lock',return_value=nullcontext()):
            adapter.prepare(self.port,self.port,self.environment,self.game,self.ini,prepare_only=True)
        self.assertEqual(self.environment['BB_MOD_PACKAGES_USED'].split(',')[0],'one');self.assertNotIn('two',self.environment['BB_MOD_PACKAGES_USED'])
        self.assertEqual(self.notes()[0][:2],['two','out'])
    def test_the_ports_content_stays_and_the_mod_keeps_the_rest(self):
        import builtin_content
        self.archive('hud.pak');own=self.root/'own.zip';path=self.game/'archives/hud.pak';a=Archive(path)
        index=next(f['index'] for f in a.files if f['path']=='ui/one.igz');a.data.close();a._file.close()
        self.package('content',self.manifest('content')|{'requiresCapabilities':['archive-assets'],'operations':[{'kind':'archive_asset','archive':'hud.pak',
            'asset':'ui/one.igz','index':index,'original_sha256':sha_bytes(A['ui/one.igz']),'patched_sha256':sha_bytes(b'port'),'payload':'one.igz'}]},{'one.igz':b'port'})
        (self.mods/'content.zip').replace(own)
        self.whole('aaa',{'ui/one.igz':b'mod','ui/two.igz':b'mod 2'})
        from mod_library import PREFIX
        save_json(self.prefs,{'enabled':[PREFIX+'aaa'],'disabled':[],'mod_order':['aaa']})
        with patch.object(builtin_content,'active',return_value={'content':own}):self.prepare()
        self.assertEqual(self.notes()[0][:3],['aaa','files','content'])
        self.assertEqual(self.entries(),{**A,'ui/one.igz':b'port','ui/two.igz':b'mod 2'})

for name in [n for n in dir(fixtures.PackageTests) if n.startswith('test_')]:setattr(MergeTests,name,None)   # its own run
if __name__=='__main__':unittest.main()
