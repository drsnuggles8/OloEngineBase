"""Trimming the vcpkg cache may drop superseded archives only, and nothing when it is unsure."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile
import unittest
import zipfile

SCRIPT = Path(__file__).with_name('vcpkg_archive_trim.py')
TRIPLET = 'x64-windows-static-md'


def abi(letter):
    return letter * 64


class TrimTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.cache = self.root / 'cache'

    def archive(self, letter, package, triplet=TRIPLET, age=0):
        path = self.cache / (letter * 2) / f'{abi(letter)}.zip'
        path.parent.mkdir(parents=True, exist_ok=True)
        with zipfile.ZipFile(path, 'w') as content:
            content.writestr('CONTROL', f'Package: {package}\nVersion: 1\nArchitecture: {triplet}\n\n'
                                        f'Package: {package}\nFeature: extra\nArchitecture: {triplet}\n')
        os.utime(path, (1_000_000 - age, 1_000_000 - age))
        return path

    def status(self, *packages, where='build'):
        path = self.root / where / 'vcpkg_installed' / 'vcpkg' / 'status'
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text('\n'.join(f'Package: {name}\nVersion: 1\nArchitecture: {triplet}\nMulti-Arch: same\n'
                                  f'Abi: {abi(letter)}\nStatus: install ok {state}\n'
                                  for name, letter, triplet, state in packages), encoding='utf-8')

    def trim(self):
        return subprocess.run([sys.executable, str(SCRIPT), '--cache', str(self.cache), '--root', str(self.root)],
                              capture_output=True, text=True, timeout=30, check=False)

    def test_only_an_older_build_of_an_installed_package_goes(self):
        new, old = self.archive('a', 'zlib'), self.archive('b', 'zlib', age=50)
        other_triplet = self.archive('c', 'zlib', triplet='x64-linux', age=50)
        self.status(('zlib', 'a', TRIPLET, 'installed'))
        result = self.trim()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((new.exists(), old.exists(), other_triplet.exists()), (True, False, True))
        self.assertIn('deleted 1 superseded', result.stdout)

    def test_a_package_only_another_job_installs_keeps_its_newest_archive(self):
        self.archive('a', 'zlib')
        newest, older = self.archive('d', 'usd', age=10), self.archive('e', 'usd', age=90)
        self.status(('zlib', 'a', TRIPLET, 'installed'))
        self.trim()
        self.assertEqual((newest.exists(), older.exists()), (True, False))

    def test_an_unreadable_archive_stays(self):
        self.archive('a', 'zlib')
        broken = self.cache / 'ff' / f"{abi('f')}.zip"
        broken.parent.mkdir()
        broken.write_bytes(b'not a zip')
        self.status(('zlib', 'a', TRIPLET, 'installed'))
        self.assertEqual(self.trim().returncode, 0)
        self.assertTrue(broken.exists())

    def test_nothing_goes_when_the_installed_set_is_missing_or_unrelated(self):
        old = self.archive('b', 'zlib', age=50)
        result = self.trim()  # no status file at all
        self.assertIn('::warning::', result.stdout)
        self.assertTrue(old.exists())
        self.status(('zlib', 'a', TRIPLET, 'installed'))  # its archive is not in this cache
        result = self.trim()
        self.assertEqual(result.returncode, 0)
        self.assertIn('::warning::', result.stdout)
        self.assertTrue(old.exists())

    def test_a_package_that_is_not_installed_supersedes_nothing(self):
        self.archive('a', 'zlib')
        old = self.archive('b', 'curl', age=50)
        self.status(('zlib', 'a', TRIPLET, 'installed'), ('curl', 'c', TRIPLET, 'half-installed'))
        self.trim()
        self.assertTrue(old.exists())


if __name__ == '__main__':
    unittest.main()
