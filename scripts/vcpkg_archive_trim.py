"""Delete the vcpkg binary archives this run superseded, before the cache is saved.

#2213: a manifest or runner-image change restores the previous binary cache, builds the changed
ports, and saves everything together. Nothing ever left, so on 2026-12-23 the Windows entry held
about six generations (4452 MiB, where one is about 720) and the Linux entry five (1678 MiB,
where one is 327). Every hosted job downloads the entry, and the dead part, 4.4 GiB, was the
room the Actions store needed for other caches (docs/agent-rules/actions-cache-budget.md).

An archive is deleted only when this run installed the SAME package for the same triplet under
another ABI hash, which is what makes it superseded. Archives of packages this run does not
install stay (another job may configure more features), the newest one per package. When the
installed set cannot be read, nothing is deleted.
"""
import argparse
from pathlib import Path
import re
import sys
import zipfile

ABI = re.compile(r'[0-9a-f]{64}')


def paragraphs(text):
    """vcpkg's Debian-style control text -> one dict per blank-line separated paragraph."""
    for block in re.split(r'\r?\n\s*\r?\n', text):
        fields = dict(re.findall(r'^([A-Za-z-]+):[ \t]*(.*?)[ \t\r]*$', block, re.MULTILINE))
        if fields:
            yield fields


def installed(status_text):
    """-> {(package, triplet): ABI hash} of the packages that are installed."""
    return {(p['Package'], p.get('Architecture')): p['Abi'] for p in paragraphs(status_text)
            if 'Abi' in p and 'Package' in p and p.get('Status', '').endswith(' installed')}


def identity(archive):
    """-> (package, triplet) from the CONTROL file in an archive, or None when it is unreadable."""
    try:
        with zipfile.ZipFile(archive) as content:
            first = next(paragraphs(content.read('CONTROL').decode('utf-8', errors='replace')), {})
    except (OSError, KeyError, zipfile.BadZipFile):
        return None
    return (first['Package'], first.get('Architecture')) if 'Package' in first else None


def plan(archives, used):
    """archives: [(path, ABI, identity, mtime)] -> the superseded ones."""
    current, newest = set(used.values()), {}
    for _, abi, who, mtime in archives:
        if who is not None and who not in used and mtime > newest.get(who, (-1.0, ''))[0]:
            newest[who] = (mtime, abi)
    return [path for path, abi, who, _ in archives
            if abi not in current and who is not None
            and (who in used or newest[who][1] != abi)]


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--cache', required=True, type=Path, help='the vcpkg binary cache directory')
    parser.add_argument('--root', required=True, type=Path, help='tree that holds a vcpkg_installed directory')
    args = parser.parse_args()

    used = {}
    for status in sorted(args.root.glob('*/vcpkg_installed/vcpkg/status')) + \
            sorted(args.root.glob('vcpkg_installed/vcpkg/status')):
        used.update(installed(status.read_text(encoding='utf-8', errors='replace')))
    archives = [(path, path.stem, identity(path), path.stat().st_mtime)
                for path in sorted(args.cache.glob('*/*.zip')) if ABI.fullmatch(path.stem)]
    total = sum(path.stat().st_size for path, *_ in archives)
    present = {abi for _, abi, _, _ in archives} & set(used.values())
    if not present:
        # A configure that failed before its install, a self-hosted layout, or a vcpkg that
        # changed its files: whichever it is, this script does not know what is superseded.
        print(f'::warning::vcpkg cache not trimmed: {len(used)} installed packages found under {args.root}, '
              f'none of them among the {len(archives)} archives in {args.cache}')
        return 0
    freed = 0
    remove = plan(archives, used)
    for path in remove:
        freed += path.stat().st_size
        path.unlink()
    print(f'vcpkg cache: {len(archives)} archives / {total // 1048576} MiB; this run uses {len(present)}; '
          f'deleted {len(remove)} superseded / {freed // 1048576} MiB')
    return 0


if __name__ == '__main__':
    sys.exit(main())
