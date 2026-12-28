"""localized_strings operations on a small synthetic .lng (IGZ) only; no game data."""
from paths import ROOT
import struct,unittest
import test_mod_packages as fixtures
from test_mod_assets import pak
from igz_file import Igz,write_strings,pack_offsets
from mod_components import sha_bytes
import archive_patch,mod_strings
import mod_format as fmt

FIELD='CRacerBaseData::_displayName'

def lng(texts):
    """An IGZ with one igLocalizedStringData per {(object, field): text}."""
    names=sorted({o for o,_ in texts});fields=sorted({f for _,f in texts})
    strings=list(dict.fromkeys([*texts.values(),*names,*fields,'SystemData','metafield']))
    exnm=b''.join(struct.pack('<II',strings.index(n),strings.index('SystemData')) for n in names)
    exnm+=b''.join(struct.pack('<II',strings.index(f),strings.index('metafield')) for f in fields)
    data=bytearray();starts=[]
    for (o,f),text in texts.items():
        starts.append(len(data))
        data+=struct.pack('<QQQQQ',0,0,strings.index(text),names.index(o),fields.index(f))
    blocks=[('TSTR',len(strings),write_strings(strings)),('TMET',1,write_strings(['igLocalizedStringData'])),
        ('MTSZ',1,struct.pack('<I',40)),('EXNM',len(names)+len(fields),exnm),
        ('RVTB',len(starts),pack_offsets(starts)),('RSTT',len(starts),pack_offsets([s+16 for s in starts])),('ROFS',0,b'')]
    fixups=b''
    for tag,count,raw in blocks:
        raw+=bytes(-len(raw)%4);fixups+=struct.pack('<4sIII',tag.encode(),count,16+len(raw),16)+raw
    header=bytearray(0x800);struct.pack_into('<5I',header,0,0x49475A01,10,0,0,len(blocks))
    struct.pack_into('<4I',header,0x14,0,0x800,len(fixups),16)
    struct.pack_into('<4I',header,0x24,0,0x800+len(fixups),len(data),16)
    return bytes(header)+fixups+bytes(data)

ORIGINAL=lng({('Driver_A',FIELD):'Crash',('Driver_B',FIELD):'Coco',('Skin_A','CMarketplaceItem::_storeDisplayName'):'Crash'})

def names(blob):
    z=Igz(blob);return {k:z.string_at(off+0x10) for k,off in mod_strings.texts(z).items()}

def op(strings,original=ORIGINAL):
    return {'kind':'localized_strings','archive':'update3.pak','asset':'ui/example.igz','index':0,
        'original_sha256':sha_bytes(original),'strings':strings}

class StringTests(unittest.TestCase):
    def test_texts_change_and_unchanged_file_is_identical(self):
        self.assertEqual(mod_strings.apply(ORIGINAL,{}),ORIGINAL)
        out=mod_strings.apply(ORIGINAL,{('Driver_A',FIELD):'Mario',('Driver_B',FIELD):'Sonic ñ'})
        self.assertEqual(names(out),{('Driver_A',FIELD):'Mario',('Driver_B',FIELD):'Sonic ñ',
            ('Skin_A','CMarketplaceItem::_storeDisplayName'):'Crash'})
        with self.assertRaisesRegex(ValueError,'No localized string'):
            mod_strings.apply(ORIGINAL,{('Driver_C',FIELD):'Link'})
    def test_validation(self):
        m={'schemaVersion':2,'id':'names','name':'n','version':'1.0.0','author':'a','description':'d',
           'requiresCapabilities':['localized-strings'],'compatibility':{'online':'allowed'},
           'files':[{'file':fmt.MARKER,'sha256':'0'*64,'bytes':19}],'operations':[op({'Driver_A':{FIELD:'Mario'}})]}
        fmt.validate_manifest(m)
        for bad in ({'Driver_A':{}},{},{'Driver_A':{FIELD:'a\0b'}}):
            with self.assertRaises(ValueError):fmt.validate_manifest(m|{'operations':[op(bad)]})
        with self.assertRaisesRegex(ValueError,'missing capabilities'):fmt.validate_manifest(m|{'requiresCapabilities':[]})
        with self.assertRaises(ValueError):fmt.validate_manifest(m|{'operations':[op({'Driver_A':{FIELD:'M'}})|{'patched_sha256':'0'*64}]})

class ComposeTests(unittest.TestCase):
    setUp=fixtures.PackageTests.setUp
    manifest=fixtures.PackageTests.manifest
    package=fixtures.PackageTests.package
    scan=fixtures.PackageTests.scan
    enable=fixtures.PackageTests.enable
    prepare=fixtures.PackageTests.prepare
    def names_package(self,ident,strings):
        m=self.manifest(ident)|{'requiresCapabilities':['localized-strings'],'operations':[op(strings)]}
        self.package(ident,m)
    def entry(self):
        source=self.game/'archives/update3.pak';patch,=self.port.rglob('*.bbpatch')
        record=archive_patch.view(source,patch,60,16);offset,extra,length,_=struct.unpack('<4I',record)
        return archive_patch.view(source,patch,offset|((extra&255)<<32),length)
    def test_different_texts_of_one_entry_compose(self):
        (self.game/'archives').mkdir();(self.game/'archives/update3.pak').write_bytes(pak(ORIGINAL))
        self.names_package('mario',{'Driver_A':{FIELD:'Mario'}})
        self.names_package('sonic',{'Driver_B':{FIELD:'Sonic'}})
        self.enable(*self.scan()['entries']);self.prepare()
        self.assertEqual(names(self.entry()),{('Driver_A',FIELD):'Mario',('Driver_B',FIELD):'Sonic',
            ('Skin_A','CMarketplaceItem::_storeDisplayName'):'Crash'})
    def test_same_text_conflicts(self):
        (self.game/'archives').mkdir();(self.game/'archives/update3.pak').write_bytes(pak(ORIGINAL))
        self.names_package('mario',{'Driver_A':{FIELD:'Mario'}})
        self.names_package('luigi',{'Driver_A':{FIELD:'Luigi'}})
        self.enable(*self.scan()['entries']);self.prepare()   # one is left out, the game starts
        self.assertEqual(names(self.entry())[('Driver_A',FIELD)],'Luigi')
    def test_whole_entry_edit_conflicts_with_texts(self):
        (self.game/'archives').mkdir();(self.game/'archives/update3.pak').write_bytes(pak(ORIGINAL))
        self.names_package('mario',{'Driver_A':{FIELD:'Mario'}})
        m=self.manifest('edit')|{'requiresCapabilities':['archive-assets'],'operations':[
            {'kind':'archive_asset','archive':'update3.pak','asset':'ui/example.igz','index':0,
             'payload':'payload.bin','original_sha256':sha_bytes(ORIGINAL),'patched_sha256':sha_bytes(b'edit')}]}
        self.package('edit',m,{'payload.bin':b'edit'});self.enable(*self.scan()['entries']);self.prepare()
        self.assertEqual(self.entry(),b'edit')

def lng_pak(blob,path='looseData/systemData_en.lng'):
    """An IGA v13 archive with one uncompressed entry."""
    names=struct.pack('<I',4)+b'kind\0'+path.encode()+b'\0'
    head=bytearray(2048);struct.pack_into('<5I',head,0,0x1a414749,13,0,1,2048)
    struct.pack_into('<QI',head,40,76,len(names));struct.pack_into('<4I',head,60,2048,0,len(blob),0xffffffff)
    head[76:76+len(names)]=names
    return bytes(head)+blob

class LaterCopyTests(unittest.TestCase):
    """A racer registration (another update archive) carries the whole .lng, and the game reads the last copy:
    a package's texts go into it too, over its own texts."""
    def test_texts_reach_a_registrations_copy(self):
        import tempfile,mod_file_paths
        from pathlib import Path
        from unittest.mock import patch
        from mod_overlays import file_map,later_texts
        with tempfile.TemporaryDirectory() as tmp:
            tmp=Path(tmp);game=tmp/'game';(game/'archives').mkdir(parents=True)
            (game/'archives/update2.pak').write_bytes(lng_pak(ORIGINAL))
            # the registration: the game's texts and a new racer's, without Driver_B
            registration=lng({('Driver_A',FIELD):'Crash',('Driver_M',FIELD):'Miku',
                ('Skin_A','CMarketplaceItem::_storeDisplayName'):'Crash'})
            mod=tmp/'content/update4.pak';mod.parent.mkdir();mod.write_bytes(lng_pak(registration))
            file_map(game,tmp/'map',tmp/'dirs',[(Path('archives/update4.pak'),mod)])
            env={'BB_MOD_FILE_MAP':str(tmp/'map'),'BB_MOD_SOURCE_GAME':str(game.resolve())}
            op={'kind':'localized_strings','archive':'update2.pak','asset':'looseData/systemData_en.lng','index':0,
                'original_sha256':sha_bytes(ORIGINAL),'strings':{'Driver_A':{FIELD:'Mario'},'Driver_B':{FIELD:'Sonic'}}}
            said=[]
            with patch.object(mod_file_paths,'_settings',env):
                made=later_texts(game,tmp/'out',[(op,tmp)],{},said.append)
            self.assertEqual(list(made),['/app0/archives/update4.pak'])  # update2.pak's own entry: compose()
            record=archive_patch.view(mod,made['/app0/archives/update4.pak'],60,16)
            offset,extra,length,_=struct.unpack('<4I',record)
            seen=archive_patch.view(mod,made['/app0/archives/update4.pak'],offset|((extra&255)<<32),length)
            self.assertEqual(names(seen),{('Driver_A',FIELD):'Mario',('Driver_M',FIELD):'Miku',
                ('Skin_A','CMarketplaceItem::_storeDisplayName'):'Crash'})
            self.assertTrue(any('Driver_B' in s for s in said))
            # other texts and other files: nothing to do
            other=op|{'asset':'ui/example.igz'}
            with patch.object(mod_file_paths,'_settings',env):
                self.assertEqual(later_texts(game,tmp/'out',[(other,tmp)],{}),{})

if __name__=='__main__':unittest.main()
