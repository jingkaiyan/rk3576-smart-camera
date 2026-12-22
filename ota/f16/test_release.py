import os,unittest,shutil,tempfile
from pathlib import Path
from unittest.mock import patch
from cryptography.exceptions import InvalidSignature
import release as r

class Test(unittest.TestCase):
    def setUp(self):
        old=Path.cwd()
        tmp=tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.addCleanup(os.chdir,old)
        os.chdir(tmp.name)
        for name in ('offer','manifest.pub'):
            shutil.copyfile(old/name,name)
        self.data=Path('offer').read_bytes()
        self.sha,_,_,_=r.manifest(self.data)
        self.db=r.Store()
        self.addCleanup(self.db.db.close)
        self.ids=['a'*64,'b'*64,'c'*64]
        for device in self.ids:self.db.admin("enable",device)
        db=self.db.db
        with db:
            db.execute("INSERT INTO releases VALUES(?,?,100,2,0)",(self.sha,self.data))
            db.execute("INSERT INTO current VALUES(1,?)",(self.sha,))
    def check(self,i,q='kickpi-k7-f13 stable A 1.5.0'):
        return self.db.api(self.ids[i],'/v1/check',q)[0]
    def report(self,i,s='rollback'):
        return self.db.api(self.ids[i],'/v1/result',self.sha+' '+s)[0]
    def test_pause(self):
        self.assertEqual(self.report(0),409)
        for i in (0,1):
            self.assertEqual(self.check(i),200)
            self.assertEqual(self.report(i),204)
            self.assertEqual(self.report(i),204)
            self.assertEqual(self.report(i,'confirmed'),409)
        self.assertEqual(self.check(2),204)
        reopened=r.Store()
        self.assertEqual(reopened.db.execute('SELECT paused FROM releases').fetchone(),(1,))
        reopened.db.close()
        self.db.admin('resume',self.sha)
        self.assertEqual(self.check(2),200)
        self.assertEqual(self.check(0),204)
    def test_gate(self):
        for q,status in [('other stable A 1.5.0',409),('kickpi-k7-f13 beta A 1.5.0',409),
                         ('kickpi-k7-f13 stable B 1.5.0',204),('kickpi-k7-f13 stable A 1.6.0',204),
                         ('kickpi-k7-f13 stable A 1.10.0',204)]:
            self.assertEqual(self.check(0,q),status)
        self.db.admin('disable',self.ids[0])
        self.assertEqual(self.check(0),403)
        with self.assertRaises(ValueError):r.version('1.06.0')
    def test_tamper(self):
        with self.assertRaises(InvalidSignature):
            r.manifest(self.data.replace(b'1.6.0',b'1.7.0'))
        with patch('time.time',return_value=int(self.data.split()[8])):
            with self.assertRaises(ValueError):r.manifest(self.data)
        Path(self.sha+'.raucb').write_bytes(b'bad')
        with self.assertRaisesRegex(ValueError,'artifact'):
            self.db.admin('publish','offer','100','1')
if __name__=='__main__':unittest.main()
