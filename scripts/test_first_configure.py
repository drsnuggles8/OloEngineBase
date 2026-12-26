"""Tests for the first-configure scripts (#2212), with the real vcpkg, git and CMake.

The vcpkg ports here only write a header, so nothing is downloaded or compiled. Every vcpkg call
uses private directories and never waits for an install running on the machine.
"""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[1]
SEED_PACKAGES = REPO / 'scripts/Seed-VcpkgPackages.ps1'
SEED_SOURCES = REPO / 'scripts/Seed-VendoredSources.ps1'
SET_PRIORITY = REPO / 'scripts/Set-ConfigurePriority.ps1'
VCPKG_ROOT = Path(os.environ.get('VCPKG_ROOT', 'missing'))
TRIPLET = 'olo-test'
SEEDED, NOT_SEEDED = 0, 2

ENV = {k: v for k, v in os.environ.items() if k.upper() not in ('CI', 'VCPKG_OVERLAY_PORTS', 'VCPKG_OVERLAY_TRIPLETS')}
ENV['VCPKG_BINARY_SOURCES'] = 'clear'
ENV['VCPKG_DISABLE_METRICS'] = '1'

ROOT_CMAKE = '''cmake_minimum_required(VERSION 3.27)
include("{module}")
set(VCPKG_MANIFEST_FEATURES "")
olo_prepare_vcpkg_packages()
{before_project}
project(FirstConfigure LANGUAGES NONE)
{after_project}
set(FETCHCONTENT_BASE_DIR "${{CMAKE_SOURCE_DIR}}/OloEngine/vendor/clang" CACHE PATH "" FORCE)
olo_prepare_fetched_sources("${{CMAKE_SOURCE_DIR}}/pins.cmake")
include("{cpm}")
include(pins.cmake)
message(STATUS "declared=${{declared_SOURCE_DIR}} downloaded=${{downloaded_SOURCE_DIR}}")
'''
PINS = '''FetchContent_Declare(
    declared  # used with MakeAvailable
    GIT_REPOSITORY "{url}"
    GIT_TAG {declared_commit}  # main
)
FetchContent_MakeAvailable(declared)
CPMAddPackage(NAME downloaded
    GIT_REPOSITORY "{url}"
    GIT_TAG {downloaded_commit}
    DOWNLOAD_ONLY YES)
'''


def run(command, **kwargs):
    return subprocess.run([str(part) for part in command], capture_output=True, text=True, errors='replace',
                          env=ENV, **kwargs)


def checked(command, **kwargs):
    result = run(command, **kwargs)
    if result.returncode:
        raise AssertionError(f'{command} failed:\n{result.stdout}\n{result.stderr}')
    return result.stdout


def git(where, *arguments):
    return checked(['git', '-C', where, '-c', 'user.name=t', '-c', 'user.email=t@t', '-c', 'commit.gpgsign=false',
                    '-c', 'core.hooksPath=none', *arguments])


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding='utf-8', newline='\n')


def write_port(tree, name, content):
    port = tree / 'cmake/overlay-ports' / name
    write(port / 'vcpkg.json', json.dumps({'name': name, 'version-string': '1'}))
    write(port / 'portfile.cmake',
          f'file(WRITE "${{CURRENT_PACKAGES_DIR}}/include/{name}.h" "{content}")\n'
          f'file(WRITE "${{CURRENT_PACKAGES_DIR}}/share/{name}/copyright" "none")\n'
          f'file(WRITE "${{CURRENT_PACKAGES_DIR}}/tools/{name}/tool.txt" "{content}")\n')


@unittest.skipUnless(os.name == 'nt' and shutil.which('pwsh') and (VCPKG_ROOT / 'vcpkg.exe').is_file(),
                     'Windows with PowerShell 7 and VCPKG_ROOT')
class FirstConfigure(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # Beside a running build, vcpkg's idle children would make these tests take an hour.
        checked(['pwsh', '-NoProfile', '-File', SET_PRIORITY])

    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='olo-first-configure-', ignore_cleanup_errors=True)
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name).resolve()
        self.donor = self.root / 'donor'
        write(self.donor / 'vcpkg.json', json.dumps({
            'name': 'first-configure', 'version-string': '1', 'dependencies': ['olo-a'],
            'features': {'extra': {'description': 'x', 'dependencies': ['olo-b']}}}))
        write_port(self.donor, 'olo-a', 'first a')
        write_port(self.donor, 'olo-b', 'first b')
        # A toolchain file of its own keeps vcpkg from starting Visual Studio's environment.
        write(self.donor / 'cmake/triplets/empty.cmake', '')
        write(self.donor / f'cmake/triplets/{TRIPLET}.cmake',
              'set(VCPKG_TARGET_ARCHITECTURE x64)\nset(VCPKG_CRT_LINKAGE dynamic)\nset(VCPKG_LIBRARY_LINKAGE static)\n'
              'set(VCPKG_CHAINLOAD_TOOLCHAIN_FILE "${CMAKE_CURRENT_LIST_DIR}/empty.cmake")\n'
              'set(VCPKG_DISABLE_COMPILER_TRACKING ON)\n')
        write(self.donor / '.gitignore', 'build*/\nOloEngine/vendor/\n')
        checked(['git', 'init', '-q', self.donor])
        # vcpkg hashes the bytes of a port, so every worktree must get the same line endings.
        git(self.donor, 'config', 'core.autocrlf', 'false')
        self.commit(self.donor)

    def commit(self, tree):
        git(tree, 'add', '-A')
        git(tree, 'commit', '-q', '-m', 'x')

    def worktree(self, name):
        git(self.donor, 'worktree', 'add', '-q', '--detach', self.root / name)
        return self.root / name

    def installed(self, tree):
        return tree / 'build-cached/vcpkg_installed'

    def header(self, tree, port='olo-a'):
        return self.installed(tree) / TRIPLET / f'include/{port}.h'

    def install(self, tree, *features):
        checked([VCPKG_ROOT / 'vcpkg.exe', 'install', '--triplet', TRIPLET, f'--host-triplet={TRIPLET}',
                 '--vcpkg-root', VCPKG_ROOT, f'--x-manifest-root={tree}', f'--x-install-root={self.installed(tree)}',
                 f'--x-buildtrees-root={self.root / "own/buildtrees"}', f'--x-packages-root={self.root / "own/packages"}',
                 f'--overlay-ports={tree / "cmake/overlay-ports"}', f'--overlay-triplets={tree / "cmake/triplets"}',
                 *(f'--x-feature={feature}' for feature in features)])

    def seed_command(self, tree, features=''):
        return [shutil.which('pwsh'), '-NoProfile', '-File', str(SEED_PACKAGES),
                '-InstalledDir', str(self.installed(tree)), '-VcpkgRoot', str(VCPKG_ROOT), '-ManifestDir', str(tree),
                '-TargetTriplet', TRIPLET, '-HostTriplet', TRIPLET, '-Features', features,
                '-OverlayPorts', str(tree / 'cmake/overlay-ports'), '-OverlayTriplets', str(tree / 'cmake/triplets')]

    def seed(self, tree, features=''):
        result = run(self.seed_command(tree, features))
        self.assertFalse(list(self.installed(tree).parent.glob('vcpkg_installed.*')), 'left its working directories')
        return result

    def assert_not_seeded(self, result, tree, *phrases):
        self.assertEqual(result.returncode, NOT_SEEDED, result.stdout + result.stderr)
        self.assertFalse(self.installed(tree).exists())
        for phrase in phrases:
            self.assertIn(phrase, result.stdout)

    def test_same_packages_are_linked_and_vcpkg_accepts_them(self):
        self.install(self.donor, 'extra')
        tree = self.worktree('new')
        # What a first configure leaves when it is stopped while it waits for vcpkg's lock.
        write(self.installed(tree) / 'vcpkg/vcpkg-running.lock', '')
        result = self.seed(tree, 'extra')
        self.assertEqual(result.returncode, SEEDED, result.stdout + result.stderr)
        for port in ('olo-a', 'olo-b'):
            self.assertTrue(os.path.samefile(self.header(tree, port), self.header(self.donor, port)))
        for record in ('vcpkg/status', f'vcpkg/info/olo-a_1_{TRIPLET}.list'):
            self.assertFalse(os.path.samefile(self.installed(tree) / record, self.installed(self.donor) / record))
        before = self.header(tree).stat().st_mtime_ns
        self.install(tree, 'extra')
        self.assertTrue(os.path.samefile(self.header(tree), self.header(self.donor)), 'vcpkg installed it again')
        self.assertEqual(self.header(tree).stat().st_mtime_ns, before)

    def test_any_difference_is_left_to_vcpkg_and_named(self):
        self.install(self.donor)
        with self.subTest('manifest'):
            tree = self.worktree('manifest')
            manifest = json.loads((tree / 'vcpkg.json').read_text())
            manifest['dependencies'].append('olo-b')
            write(tree / 'vcpkg.json', json.dumps(manifest))
            self.assert_not_seeded(self.seed(tree), tree, f'not installed there: olo-b:{TRIPLET}')
        with self.subTest('port'):
            tree = self.worktree('port')
            write_port(tree, 'olo-a', 'second a')
            self.assert_not_seeded(self.seed(tree), tree, 'port olo-a (portfile.cmake)')
        with self.subTest('triplet'):
            tree = self.worktree('triplet')
            with (tree / f'cmake/triplets/{TRIPLET}.cmake').open('a') as triplet:
                triplet.write('set(VCPKG_C_FLAGS "")\nset(VCPKG_CXX_FLAGS "")\n')
            self.assert_not_seeded(self.seed(tree), tree, f'triplet {TRIPLET}')
        with self.subTest('feature'):
            tree = self.worktree('feature')
            self.assert_not_seeded(self.seed(tree, 'extra'), tree, f'not installed there: olo-b:{TRIPLET}')
        with self.subTest('a feature less'):
            self.install(self.donor, 'extra')
            tree = self.worktree('less')
            self.assert_not_seeded(self.seed(tree), tree, f'not wanted here: olo-b:{TRIPLET}')

    def test_an_unfinished_tree_is_not_used(self):
        self.install(self.donor)
        status = self.installed(self.donor) / 'vcpkg/status'
        finished = status.read_text()
        tree = self.worktree('new')
        with self.subTest('an install step is recorded and not folded in'):
            step = self.installed(self.donor) / 'vcpkg/updates/0000000001'
            write(step, 'Package: olo-b\n')
            self.assert_not_seeded(self.seed(tree), tree, 'its install has not ended')
            step.unlink()
        with self.subTest('a package is half installed'):
            write(status, finished.replace('install ok installed', 'install ok half-installed'))
            self.assert_not_seeded(self.seed(tree), tree, 'half-installed')
            write(status, finished)
        with self.subTest('a package list is truncated before abi info'):
            package_list = self.installed(self.donor) / f'vcpkg/info/olo-a_1_{TRIPLET}.list'
            original_list = package_list.read_text()
            write(package_list, f'{TRIPLET}/\n')
            self.assert_not_seeded(self.seed(tree), tree, 'is incomplete')
            write(package_list, original_list)
        with self.subTest('a package list is truncated after abi info'):
            package_list = self.installed(self.donor) / f'vcpkg/info/olo-a_1_{TRIPLET}.list'
            original_list = package_list.read_text()
            abi_entry = f'{TRIPLET}/share/olo-a/vcpkg_abi_info.txt'
            lines = original_list.splitlines()
            abi_index = lines.index(abi_entry)
            self.assertLess(abi_index, len(lines) - 1, 'expected entries after vcpkg_abi_info.txt')
            write(package_list, '\n'.join(lines[:abi_index + 1]) + '\n')
            self.assert_not_seeded(self.seed(tree), tree, 'package list is incomplete')
            write(package_list, original_list)
        with self.subTest('a file is missing'):
            self.header(self.donor).unlink()
            self.assert_not_seeded(self.seed(tree), tree, 'include/olo-a.h')

    def test_an_install_that_began_here_is_continued(self):
        self.install(self.donor)
        tree = self.worktree('new')
        begun = self.installed(tree) / f'{TRIPLET}/include/olo-a.h'
        write(begun, 'half')
        result = self.seed(tree)
        self.assertEqual(result.returncode, NOT_SEEDED, result.stdout + result.stderr)
        self.assertEqual(begun.read_text(), 'half')

    def test_two_worktrees_at_once(self):
        self.install(self.donor)
        trees = [self.worktree('one'), self.worktree('two')]
        running = [subprocess.Popen(self.seed_command(tree), stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    text=True, errors='replace', env=ENV) for tree in trees]
        for tree, process in zip(trees, running):
            output, _ = process.communicate(timeout=300)
            self.assertEqual(process.returncode, SEEDED, output)
            self.assertEqual(self.header(tree).read_text(), 'first a')

    def test_a_later_install_changes_only_its_own_worktree(self):
        self.install(self.donor)
        tree = self.worktree('new')
        self.assertEqual(self.seed(tree).returncode, SEEDED)
        self.assertTrue(os.path.samefile(self.header(tree), self.header(self.donor)))
        records = (self.installed(self.donor) / 'vcpkg/status').read_bytes()
        write_port(tree, 'olo-a', 'second a')
        self.install(tree)
        self.assertEqual(self.header(tree).read_text(), 'second a')
        self.assertEqual(self.header(self.donor).read_text(), 'first a')
        self.assertEqual((self.installed(self.donor) / 'vcpkg/status').read_bytes(), records)

    def cmake_tree(self, tree, commit, before_project='', downloaded_commit=None, after_project=''):
        write(tree / 'CMakeLists.txt', ROOT_CMAKE.format(
            module=(REPO / 'cmake/FirstConfigure.cmake').as_posix(), cpm=(REPO / 'cmake/CPM.cmake').as_posix(),
            before_project=before_project, after_project=after_project))
        write(tree / 'pins.cmake', PINS.format(
            url=(self.root / 'upstream').as_posix(),
            declared_commit=commit,
            downloaded_commit=downloaded_commit or commit))

    def configure(self, tree, env=None, extra_args=()):
        # VCPKG_BINARY_SOURCES switches the package seeding off, so the private archives are
        # chosen the other way.
        archives = self.root / 'archives'
        archives.mkdir(exist_ok=True)
        environment = {k: v for k, v in ENV.items() if k != 'VCPKG_BINARY_SOURCES'}
        environment |= {'VCPKG_DEFAULT_BINARY_CACHE': str(archives), **(env or {})}
        return subprocess.run(
            ['cmake', '-S', str(tree), '-B', str(tree / 'build-cached'), '-G', 'Ninja',
             f'-DCMAKE_TOOLCHAIN_FILE={(VCPKG_ROOT / "scripts/buildsystems/vcpkg.cmake").as_posix()}',
             f'-DVCPKG_TARGET_TRIPLET={TRIPLET}', f'-DVCPKG_HOST_TRIPLET={TRIPLET}',
             f'-DVCPKG_OVERLAY_PORTS={(tree / "cmake/overlay-ports").as_posix()}',
             f'-DVCPKG_OVERLAY_TRIPLETS={(tree / "cmake/triplets").as_posix()}',
             *extra_args],
            capture_output=True, text=True, errors='replace', env=environment)

    def upstream_commit(self, text):
        upstream = self.root / 'upstream'
        if not upstream.exists():
            checked(['git', 'init', '-q', upstream])
            git(upstream, 'config', 'core.autocrlf', 'false')
        write(upstream / 'source.txt', text)
        self.commit(upstream)
        return git(upstream, 'rev-parse', 'HEAD').strip()

    def cache(self, tree):
        return (tree / 'build-cached/CMakeCache.txt').read_text(encoding='utf-8', errors='replace')

    def seeded_source(self, name, commit):
        """A clone in the donor as FetchContent leaves it."""
        source = self.donor / f'OloEngine/vendor/clang/{name}-src'
        checked(['git', 'clone', '-q', self.root / 'upstream', source])
        git(source, 'checkout', '-q', '--detach', commit)

    def test_configure_takes_both_and_leaves_no_override_behind(self):
        first, second = self.upstream_commit('first'), self.upstream_commit('second')
        for name in ('declared', 'downloaded'):
            self.seeded_source(name, first)
        self.install(self.donor)
        # A configure that fails after project() (when vcpkg.cmake has written OFF into the cache)
        # still restores VCPKG_MANIFEST_INSTALL=ON on a normal retry, while honoring an explicit
        # -DVCPKG_MANIFEST_INSTALL=OFF on retry.
        retry_on = self.worktree('retry-on')
        self.cmake_tree(retry_on, first, after_project='message(FATAL_ERROR "stopped after project")')
        stopped = self.configure(retry_on)
        self.assertNotEqual(stopped.returncode, 0)
        self.assertIn('VCPKG_MANIFEST_INSTALL:BOOL=OFF', self.cache(retry_on))
        self.cmake_tree(retry_on, first)
        recovered = self.configure(retry_on)
        self.assertEqual(recovered.returncode, 0, recovered.stdout + recovered.stderr)
        self.assertIn('VCPKG_MANIFEST_INSTALL:BOOL=ON', self.cache(retry_on))
        self.assertNotIn('OLO_VCPKG_INSTALL_SKIPPED', self.cache(retry_on))

        retry_off = self.worktree('retry-off')
        self.cmake_tree(retry_off, first, after_project='message(FATAL_ERROR "stopped after project")')
        stopped = self.configure(retry_off)
        self.assertNotEqual(stopped.returncode, 0)
        self.assertIn('VCPKG_MANIFEST_INSTALL:BOOL=OFF', self.cache(retry_off))
        shutil.rmtree(self.installed(retry_off))
        self.cmake_tree(retry_off, first)
        opted_out = self.configure(retry_off, extra_args=('-DVCPKG_MANIFEST_INSTALL=OFF',))
        self.assertEqual(opted_out.returncode, 0, opted_out.stdout + opted_out.stderr)
        self.assertNotIn('Running vcpkg install', opted_out.stdout + opted_out.stderr)
        self.assertFalse(self.installed(retry_off).exists())
        self.assertIn('VCPKG_MANIFEST_INSTALL:BOOL=OFF', self.cache(retry_off))

        # A fresh configure takes both packages and fetched sources, leaving no override behind.
        tree = self.worktree('new')
        self.cmake_tree(tree, first)
        vendor = tree / 'OloEngine/vendor/clang'
        result = self.configure(tree)
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, output)
        self.assertTrue(os.path.samefile(self.header(tree), self.header(self.donor)), output)
        self.assertNotIn('Running vcpkg install', output)
        self.assertIn('2 taken from other worktrees', output)
        self.assertFalse(list(vendor.glob('*-subbuild')), output)
        self.assertIn(f'declared={(vendor / "declared-src").as_posix()}', output)
        self.assertIn(f'downloaded={(vendor / "downloaded-src").as_posix()}', output)
        cache = self.cache(tree)
        self.assertIn('VCPKG_MANIFEST_INSTALL:BOOL=ON', cache)
        self.assertNotIn('OLO_VCPKG_INSTALL_SKIPPED', cache)
        self.assertNotRegex(cache, r'FETCHCONTENT_SOURCE_DIR_DECLARED:PATH=.')
        self.assertRegex((tree / 'build-cached/build.ninja').read_text(), r'[ /\\]vcpkg\.json\b',
                         'a changed manifest would not configure again')

        # Updating only one dependency's pin fetches that one even while another still pins the old commit.
        write(tree / 'pins.cmake', PINS.format(
            url=(self.root / 'upstream').as_posix(), declared_commit=second, downloaded_commit=first))
        result = subprocess.run(['cmake', '-S', str(tree), '-B', str(tree / 'build-cached'), '-DVCPKG_MANIFEST_INSTALL=OFF'],
                                capture_output=True, text=True, errors='replace', env=ENV)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual((vendor / 'declared-src/source.txt').read_text(), 'second')
        self.assertEqual((vendor / 'downloaded-src/source.txt').read_text(), 'first')
        self.assertFalse((vendor / 'downloaded-subbuild').exists())

        # Updating the second dependency's pin fetches it too.
        write(tree / 'pins.cmake', PINS.format(
            url=(self.root / 'upstream').as_posix(), declared_commit=second, downloaded_commit=second))
        result = subprocess.run(['cmake', '-S', str(tree), '-B', str(tree / 'build-cached'), '-DVCPKG_MANIFEST_INSTALL=OFF'],
                                capture_output=True, text=True, errors='replace', env=ENV)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual((vendor / 'downloaded-src/source.txt').read_text(), 'second')

    def test_source_override_preserved_on_retry_after_failed_configure(self):
        commit = self.upstream_commit('first')
        for name in ('declared', 'downloaded'):
            self.seeded_source(name, commit)
        self.install(self.donor)
        tree = self.worktree('retry-src-override')
        self.cmake_tree(tree, commit)
        # Fail after olo_prepare_fetched_sources() has recorded OLO_SEEDED_SOURCES.
        write(tree / 'CMakeLists.txt', (tree / 'CMakeLists.txt').read_text() + '\nmessage(FATAL_ERROR "stopped after pins")\n')
        stopped = self.configure(tree)
        self.assertNotEqual(stopped.returncode, 0)
        self.assertIn('OLO_SEEDED_SOURCES:INTERNAL=DECLARED', self.cache(tree))
        custom = self.root / 'custom-declared'
        write(custom / 'source.txt', 'custom')
        self.cmake_tree(tree, commit)
        retried = self.configure(tree, extra_args=(f'-DFETCHCONTENT_SOURCE_DIR_DECLARED={custom.as_posix()}',))
        output = retried.stdout + retried.stderr
        self.assertEqual(retried.returncode, 0, output)
        self.assertIn(f'declared={custom.as_posix()}', output)

    def test_a_local_cpm_checkout_wins_over_the_seeded_source(self):
        commit = self.upstream_commit('first')
        for name in ('declared', 'downloaded'):
            self.seeded_source(name, commit)
        self.install(self.donor)
        tree = self.worktree('local-cpm')
        self.cmake_tree(tree, commit)
        pins = (tree / 'pins.cmake').read_text()
        # Mixed case: CPM's variable keeps it, FetchContent's directory does not.
        write(tree / 'pins.cmake', pins.replace('NAME downloaded', 'NAME DownLoaded'))
        write(tree / 'CMakeLists.txt', (tree / 'CMakeLists.txt').read_text().replace(
            '${downloaded_SOURCE_DIR}', '${DownLoaded_SOURCE_DIR}'))
        custom = self.root / 'custom-downloaded'
        write(custom / 'source.txt', 'custom')
        result = self.configure(tree, extra_args=(f'-DCPM_DownLoaded_SOURCE={custom.as_posix()}',))
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, output)
        self.assertTrue((tree / 'OloEngine/vendor/clang/downloaded-src/.git/olo-pin').is_file(), output)
        self.assertIn(f'downloaded={custom.as_posix()}', output)
        self.assertEqual((custom / 'source.txt').read_text(), 'custom')

        # CPM also accepts a normal variable, which a toolchain file or a CMakeLists.txt can set.
        write(tree / 'CMakeLists.txt', (tree / 'CMakeLists.txt').read_text().replace(
            'olo_prepare_fetched_sources(', f'set(CPM_DownLoaded_SOURCE "{custom.as_posix()}")\nolo_prepare_fetched_sources('))
        result = self.configure(tree, extra_args=('-UCPM_DownLoaded_SOURCE',))
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, output)
        self.assertNotIn('CPM_DownLoaded_SOURCE', self.cache(tree))
        self.assertNotIn('CMake Warning', output)
        self.assertIn(f'downloaded={custom.as_posix()}', output)

    def test_seed_opt_out_disables_marker_reuse(self):
        commit = self.upstream_commit('first')
        for name in ('declared', 'downloaded'):
            self.seeded_source(name, commit)
        self.install(self.donor)
        tree = self.worktree('opt-out')
        self.cmake_tree(tree, commit)
        vendor = tree / 'OloEngine/vendor/clang'
        first_run = self.configure(tree)
        self.assertEqual(first_run.returncode, 0, first_run.stdout + first_run.stderr)
        self.assertTrue((vendor / 'declared-src/.git/olo-pin').is_file())
        self.assertFalse((vendor / 'declared-subbuild').exists())

        # With -DOLO_SEED_FROM_WORKTREES=OFF, marker reuse is disabled so FetchContent runs its subbuild.
        opt_out = self.configure(tree, extra_args=('-DVCPKG_MANIFEST_INSTALL=OFF', '-DOLO_SEED_FROM_WORKTREES=OFF'))
        self.assertEqual(opt_out.returncode, 0, opt_out.stdout + opt_out.stderr)
        self.assertTrue((vendor / 'declared-subbuild').is_dir())

    def test_added_patch_skips_marker_reuse(self):
        commit = self.upstream_commit('first')
        for name in ('declared', 'downloaded'):
            self.seeded_source(name, commit)
        self.install(self.donor)
        tree = self.worktree('added-patch')
        self.cmake_tree(tree, commit)
        vendor = tree / 'OloEngine/vendor/clang'
        first_run = self.configure(tree)
        self.assertEqual(first_run.returncode, 0, first_run.stdout + first_run.stderr)
        self.assertTrue((vendor / 'declared-src/.git/olo-pin').is_file())
        self.assertTrue((vendor / 'downloaded-src/.git/olo-pin').is_file())
        self.assertFalse((vendor / 'declared-subbuild').exists())
        self.assertFalse((vendor / 'downloaded-subbuild').exists())

        # Adding PATCH_COMMAND while keeping the same GIT_TAG and existing olo-pin markers skips
        # marker reuse for both FetchContent_Declare and CPMAddPackage, so the patches run.
        declared_patch = (vendor / 'declared-src/patched.txt').as_posix()
        downloaded_patch = (vendor / 'downloaded-src/patched.txt').as_posix()
        write(tree / 'pins.cmake', f'''FetchContent_Declare(
    declared
    GIT_REPOSITORY "{(self.root / 'upstream').as_posix()}"
    GIT_TAG {commit}
    PATCH_COMMAND ${{CMAKE_COMMAND}} -E touch "{declared_patch}"
)
FetchContent_MakeAvailable(declared)
CPMAddPackage(NAME downloaded
    GIT_REPOSITORY "{(self.root / 'upstream').as_posix()}"
    GIT_TAG {commit}
    DOWNLOAD_ONLY YES
    PATCH_COMMAND ${{CMAKE_COMMAND}} -E touch "{downloaded_patch}")
''')
        patched = self.configure(tree, extra_args=('-DVCPKG_MANIFEST_INSTALL=OFF',))
        self.assertEqual(patched.returncode, 0, patched.stdout + patched.stderr)
        self.assertTrue((vendor / 'declared-src/patched.txt').is_file())
        self.assertTrue((vendor / 'downloaded-src/patched.txt').is_file())

    def test_two_vendored_source_seeders_at_once(self):
        commit = self.upstream_commit('concurrent')
        self.seeded_source('declared', commit)
        tree = self.worktree('concurrent-sources')
        self.cmake_tree(tree, commit)
        base_dir = tree / 'OloEngine/vendor/clang'
        cmd = [shutil.which('pwsh'), '-NoProfile', '-File', str(SEED_SOURCES),
               '-BaseDir', str(base_dir), '-SourceDir', str(tree), '-PinFiles', str(tree / 'pins.cmake')]
        procs = [subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  text=True, errors='replace', env=ENV) for _ in range(2)]
        results = [(proc.communicate(timeout=120)[0], proc.returncode) for proc in procs]
        for output, returncode in results:
            self.assertEqual(returncode, 0, output)
        self.assertFalse(list(base_dir.glob('*.seeding*')), 'left staging directories behind')
        self.assertEqual((base_dir / 'declared-src/.git/olo-pin').read_text().strip(), commit)
        self.assertEqual((base_dir / 'declared-src/source.txt').read_text(), 'concurrent')

    def test_quoted_repository_with_hash_and_parentheses(self):
        upstream = self.root / 'dir (1) #2/upstream'
        checked(['git', 'init', '-q', upstream])
        git(upstream, 'config', 'core.autocrlf', 'false')
        write(upstream / 'source.txt', 'special-path')
        self.commit(upstream)
        commit = git(upstream, 'rev-parse', 'HEAD').strip()
        for name in ('declared', 'downloaded'):
            source = self.donor / f'OloEngine/vendor/clang/{name}-src'
            checked(['git', 'clone', '-q', upstream, source])
            git(source, 'checkout', '-q', '--detach', commit)
        self.install(self.donor)

        tree = self.worktree('special-url')
        self.cmake_tree(tree, commit)
        write(tree / 'pins.cmake', PINS.format(
            url=upstream.as_posix(), declared_commit=commit, downloaded_commit=commit))
        vendor = tree / 'OloEngine/vendor/clang'
        result = self.configure(tree)
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, output)
        self.assertIn('2 taken from other worktrees', output)
        self.assertFalse(list(vendor.glob('*-subbuild')), output)
        self.assertIn(f'declared={(vendor / "declared-src").as_posix()}', output)
        self.assertIn(f'downloaded={(vendor / "downloaded-src").as_posix()}', output)
        for name in ('declared', 'downloaded'):
            self.assertEqual(git(vendor / f'{name}-src', 'remote', 'get-url', 'origin').strip(),
                             upstream.as_posix())
            self.assertEqual((vendor / f'{name}-src/source.txt').read_text(), 'special-path')

    def test_legacy_vcpkg_installed_dir_override_is_not_seeded(self):
        commit = self.upstream_commit('first')
        self.install(self.donor)
        tree = self.worktree('legacy-override')
        self.cmake_tree(tree, commit, 'message(FATAL_ERROR "reached project()")')
        custom_dir = (self.root / 'custom-empty').as_posix()
        result = self.configure(tree, extra_args=(f'-D_VCPKG_INSTALLED_DIR={custom_dir}',))
        self.assertIn('reached project()', result.stderr)
        self.assertIn("does not use a preset's triplet and directories", result.stdout)
        self.assertFalse(self.installed(tree).exists())

    def test_chosen_binary_sources_are_not_bypassed(self):
        commit = self.upstream_commit('first')
        self.install(self.donor)
        tree = self.worktree('cold')
        self.cmake_tree(tree, commit, 'message(FATAL_ERROR "reached project()")')
        result = self.configure(tree, {'VCPKG_BINARY_SOURCES': 'clear'})
        self.assertIn('reached project()', result.stderr)
        self.assertIn('the environment sets VCPKG_BINARY_SOURCES', result.stdout)
        self.assertFalse(self.installed(tree).exists())

    def test_ci_takes_nothing(self):
        commit = self.upstream_commit('first')
        for name in ('declared', 'downloaded'):
            self.seeded_source(name, commit)
        self.install(self.donor)
        tree = self.worktree('new')
        # Stops before vcpkg.cmake would install, which waits for the machine's lock.
        self.cmake_tree(tree, commit, 'message(FATAL_ERROR "reached project()")')
        result = self.configure(tree, {'CI': 'true'})
        self.assertIn('reached project()', result.stderr)
        self.assertNotIn('vcpkg packages', result.stdout)
        self.assertFalse(self.installed(tree).exists())


@unittest.skipUnless(os.name == 'nt' and shutil.which('pwsh'), 'Windows with PowerShell 7')
class ConfigurePriority(unittest.TestCase):
    PARENT = '''import ctypes, subprocess, sys
if sys.argv[1] != 'none':
    subprocess.run([sys.argv[2], '-NoProfile', '-File', sys.argv[1]], check=True)
child = subprocess.Popen([sys.executable, '-c', 'input()'], stdin=subprocess.PIPE,
                         creationflags=subprocess.IDLE_PRIORITY_CLASS)
kernel = ctypes.WinDLL('kernel32')
kernel.GetPriorityClass.argtypes = [ctypes.c_void_p]
print(kernel.GetPriorityClass(int(child._handle)))
child.communicate(b'\\n')
'''

    def child_priority(self, script, parent_class):
        return int(subprocess.run([sys.executable, '-c', self.PARENT, str(script), shutil.which('pwsh')],
                                  capture_output=True, text=True, check=True, creationflags=parent_class).stdout)

    def test_a_child_started_idle_runs_at_the_configures_priority(self):
        normal, above = subprocess.NORMAL_PRIORITY_CLASS, subprocess.ABOVE_NORMAL_PRIORITY_CLASS
        self.assertEqual(self.child_priority('none', normal), subprocess.IDLE_PRIORITY_CLASS)
        self.assertEqual(self.child_priority(SET_PRIORITY, normal), normal)
        # Not a class below normal: on a busy PC that one waits minutes for the CPU.
        self.assertEqual(self.child_priority(SET_PRIORITY, above), above)


if __name__ == '__main__':
    unittest.main()
