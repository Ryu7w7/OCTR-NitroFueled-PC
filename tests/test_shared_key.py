"""run.py own_key: a key the server calls shared is replaced by one of this PC alone (server: shared_keys.go)."""
import hashlib
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import run  # noqa: E402

SHARED, OTHER = 'ab' * 32, 'cd' * 32
HOST = 'server.test'


class OwnKey(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        self.data, self.store = Path(self.folder.name, 'data'), Path(self.folder.name, 'store')
        self.data.mkdir()
        self.store.mkdir()
        (self.data / 'ryunet_online.key').write_text(SHARED + '\n')
        (self.store / 'ryunet_online.key').write_text(SHARED + '\n')
        self.asked = []
        for name, value in (('key_store', lambda: self.store), ('ryunet_json', self.server), ('say', lambda *a: None)):
            patch = mock.patch.object(run, name, value)
            patch.start()
            self.addCleanup(patch.stop)
        self.check, self.rekey = {'status': 'yours', 'shared_key': True}, {'status': 'changed'}

    def server(self, host, port, target, timeout, method='GET', headers=None, body=None, session=None):
        sent = headers(method, target)
        self.asked.append((method, target, sent, run.known_keys()))
        answer = self.rekey if '/rekey' in target else self.check
        if callable(answer):
            answer = answer(sent)
        if isinstance(answer, Exception):
            raise answer
        return answer, None

    def own(self):
        return run.own_key(self.data, HOST, '8080', 'Racer', SHARED)

    def file(self, folder):
        return (folder / 'ryunet_online.key').read_text().strip()

    def test_shared(self):
        key = self.own()
        self.assertNotEqual(key, SHARED)
        self.assertEqual((self.file(self.data), self.file(self.store)), (key, key))
        method, target, sent, known = self.asked[-1]
        new = sent['X-RyuNET-New-Key']
        self.assertEqual((method, new), ('POST', run.key_hash(run.server_key(key, HOST))))
        self.assertIn('bind=' + hashlib.sha256(new.encode()).hexdigest(), target)
        self.assertNotIn(new, target)
        self.assertIn(key, known)  # written down before it was asked for

    def test_left_alone(self):
        for check, rekey in (({'status': 'yours'}, None), ({'status': 'free'}, None), ({'status': 'taken'}, None),
                             ({'status': 'yours', 'shared_key': True}, {'status': 'taken'}),
                             ({'status': 'yours', 'shared_key': True}, OSError('gone')), (OSError('gone'), None), ([], None)):
            self.check, self.rekey = check, rekey
            self.assertEqual(self.own(), SHARED)
            self.assertEqual(self.file(self.data), SHARED)

    def test_answer_lost(self):
        """The server changed the key and the answer did not come: the next start finds the new one."""
        self.rekey = OSError('gone')
        self.assertEqual(self.own(), SHARED)
        fresh = [k for k in run.known_keys() if k != SHARED][0]
        import hmac
        def taken_but_for_it(sent):
            _, when, nonce, mac = sent['X-RyuNET-Proof'].split('.')
            message = f'{when}\n{nonce}\nGET\n/ryunet/nick?name=Racer'
            mine = hmac.new(run.key_hash(run.server_key(fresh, HOST)).encode(), message.encode(), hashlib.sha256).hexdigest()
            return {'status': 'yours' if mac == mine else 'taken'}
        self.check = taken_but_for_it
        self.assertEqual(self.own(), fresh)
        self.assertEqual(self.file(self.data), fresh)


if __name__ == '__main__':
    unittest.main()
