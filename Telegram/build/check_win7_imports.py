#!/usr/bin/env python3
# This file is part of Telegram Desktop,
# the official desktop application for the Telegram messaging service.
#
# For license and copyright information please follow this link:
# https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
"""
Check that Windows builds can start on Windows 7 SP1.

Every .exe in the given portable zips (or the given .exe files
themselves) may import at load time only the functions Windows 7 SP1
exports. Delay-loaded imports are not checked: the release builds load
them only when they are used. Neither are the bundled DLLs, which are
loaded only when needed.

The checker and the Windows 7 SP1 export list come from the Windows 7
gate of qt6_windows7_patches, at the revision Telegram/build/prepare/
prepare.py pins. They are downloaded once and kept in
$XDG_CACHE_HOME/tdesktop-win7-gate/<revision> (~/.cache by default).

Usage:
  python3 check_win7_imports.py td-portable-win-x64-7.5.0.zip ...
"""
import importlib.util, os, re, sys, urllib.request, zipfile

def pinned_revision():
    path = os.path.join(
        os.path.dirname(os.path.realpath(__file__)),
        'prepare',
        'prepare.py')
    with open(path, encoding='utf-8') as f:
        match = re.search(
            r'qt6_windows7_patches\.git qt6_windows7\s+'
            r'cd qt6_windows7\s+'
            r'git checkout ([0-9a-f]{40})',
            f.read())
    if not match:
        sys.exit('[ERROR] qt6_windows7 revision not found in prepare.py.')
    return match.group(1)

def load_gate(revision):
    cache = os.environ.get('XDG_CACHE_HOME') \
        or os.path.join(os.path.expanduser('~'), '.cache')
    folder = os.path.join(cache, 'tdesktop-win7-gate', revision)
    os.makedirs(folder, exist_ok=True)
    for name in ['check_imports.py', 'win7sp1_exports.txt']:
        path = os.path.join(folder, name)
        if os.path.exists(path):
            continue
        url = 'https://raw.githubusercontent.com/desktop-app/' \
            + 'qt6_windows7_patches/' + revision + '/win7_gate/' + name
        try:
            data = urllib.request.urlopen(url, timeout=60).read()
        except Exception as e:
            sys.exit('[ERROR] Could not download ' + url + ': ' + str(e))
        with open(path + '.tmp', 'wb') as f:
            f.write(data)
        os.replace(path + '.tmp', path)
    spec = importlib.util.spec_from_file_location(
        'check_imports',
        os.path.join(folder, 'check_imports.py'))
    gate = importlib.util.module_from_spec(spec)
    sys.dont_write_bytecode = True
    spec.loader.exec_module(gate)
    return gate, os.path.join(folder, 'win7sp1_exports.txt')

def binaries(path):
    if not path.lower().endswith('.zip'):
        with open(path, 'rb') as f:
            yield path, f.read()
        return
    with zipfile.ZipFile(path) as archive:
        for name in archive.namelist():
            if name.lower().endswith('.exe'):
                yield path + ':' + name, archive.read(name)

def problems(gate, database, data):
    entries, absent, known = database
    result = set()
    for dll, func, _ in gate.Pe(data).imports():
        dll = dll.lower()
        if dll in absent:
            result.add('DLL-ABSENT-ON-WIN7 ' + dll)
        elif dll not in known:
            result.add('DLL-NOT-IN-DB ' + dll)
        elif not gate.resolve(entries, dll, func):
            result.add('MISSING ' + dll + ' ' + func)
    return sorted(result)

def main(paths):
    if not paths:
        print(__doc__.strip())
        return 2
    gate, exports = load_gate(pinned_revision())
    database = gate.load_db(exports)
    failed = False
    checked = 0
    for path in paths:
        for name, data in binaries(path):
            checked += 1
            found = problems(gate, database, data)
            if found:
                failed = True
                print('[ERROR] ' + name + " can't start on Windows 7:")
                for line in found:
                    print('  ' + line)
            else:
                print('Windows 7 imports OK: ' + name)
    if not checked:
        print('[ERROR] No Windows binaries found in: ' + ' '.join(paths))
        return 1
    return 1 if failed else 0

if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
