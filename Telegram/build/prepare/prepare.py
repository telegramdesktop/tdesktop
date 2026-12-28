import os, sys, pprint, re, json, pathlib, hashlib, subprocess, glob, tempfile, plistlib, shutil, stat

executePath = os.getcwd()
sys.dont_write_bytecode = True
scriptPath = os.path.dirname(os.path.realpath(__file__))
sys.path.append(scriptPath + '/..')
import qt_version
import build_mac
import msvc

def finish(code):
    global executePath
    os.chdir(executePath)
    sys.exit(code)

def error(text):
    print('[ERROR] ' + text)
    finish(1)

def nativeToolsError():
    error('Make sure to run from Native Tools Command Prompt.')

win = (sys.platform == 'win32')
mac = (sys.platform == 'darwin')

if win and not 'Platform' in os.environ:
    nativeToolsError()

win32 = win and (os.environ['Platform'] == 'x86')
win64 = win and (os.environ['Platform'] == 'x64')
winarm = win and (os.environ['Platform'] == 'arm64')

arch = ''
if win32:
    arch = 'x86'
elif win64:
    arch = 'x64'
elif winarm:
    arch = 'arm'
if not qt_version.resolve(arch):
    error('Usupported platform.')

qt = os.environ.get('QT')

if win and not 'COMSPEC' in os.environ:
    error('COMSPEC environment variable is not set.')

if win and not win32 and not win64 and not winarm:
    nativeToolsError()

os.chdir(scriptPath + '/../../../..')

pathSep = ';' if win else ':'
libsLoc = 'Libraries' if not win64 else (os.path.join('Libraries', 'win64'))
keysLoc = 'cache_keys'

rootDir = os.getcwd()
libsDir = os.path.realpath(os.path.join(rootDir, libsLoc))
thirdPartyDir = os.path.realpath(os.path.join(rootDir, 'ThirdParty'))
usedPrefix = os.path.realpath(os.path.join(libsDir, 'local'))

optionsList = [
    'skip-release',
    'build-stackwalk',
    'qt-asserts',
]
options = []
runCommand = []
customRunCommand = False
for arg in sys.argv[1:]:
    if customRunCommand:
        runCommand.append(arg)
    if arg in optionsList:
        options.append(arg)
    elif arg == 'run':
        customRunCommand = True
    elif arg == 'shell':
        customRunCommand = True
        runCommand.append('shell')

pathPrefixes = [
    'ThirdParty\\msys64\\ucrt64\\bin',
    'ThirdParty\\jom',
    'ThirdParty\\gyp',
] if win else [
    'ThirdParty/gyp',
]
pathPrefix = ''
for singlePrefix in pathPrefixes:
    pathPrefix = pathPrefix + os.path.join(rootDir, singlePrefix) + pathSep

environment = {
    'USED_PREFIX': usedPrefix,
    'ROOT_DIR': rootDir,
    'LIBS_DIR': libsDir,
    'THIRDPARTY_DIR': thirdPartyDir,
    'PATH_PREFIX': pathPrefix,
    'CMAKE_GENERATOR': 'Ninja Multi-Config',
}
if (win32):
    environment.update({
        'SPECIAL_TARGET': 'win',
        'X8664': 'x86',
    })
elif (win64):
    environment.update({
        'SPECIAL_TARGET': 'win64',
        'X8664': 'x64',
    })
elif (winarm):
    environment.update({
        'SPECIAL_TARGET': 'winarm',
        'X8664': 'ARM64',
    })
elif (mac):
    macToolchain = pathlib.Path(rootDir) / 'Toolchains/CommandLineTools-26.6'
    macToolchainChoice = os.environ.get('TDESKTOP_MAC_TOOLCHAIN', 'auto')
    if macToolchainChoice not in ('auto', '26.6', 'system'):
        error('TDESKTOP_MAC_TOOLCHAIN must be auto, 26.6, or system.')
    macRelease = macToolchainChoice == '26.6' or (macToolchainChoice == 'auto'
        and (pathlib.Path(rootDir) / 'DesktopPrivate').is_dir())
    if macRelease:
        if os.environ.get('MACOSX_DEPLOYMENT_TARGET', '10.13') != '10.13':
            error('Official dependency preparation requires deployment target 10.13.')
        try:
            macEnvironment, macSdk = build_mac.toolchain_environment(macToolchain)
        except (OSError, RuntimeError, subprocess.CalledProcessError) as exception:
            error(str(exception))
        macSdk = str(macSdk)
        macDeployment = '10.13'
        environment['PATH_PREFIX'] = str(macToolchain / 'usr/bin') + pathSep + pathPrefix
        for variable, program in (('CC', 'clang'), ('CXX', 'clang++'),
                ('OBJC', 'clang'), ('OBJCXX', 'clang++'),
                ('AR', 'ar'), ('RANLIB', 'ranlib'), ('LD', 'ld')):
            environment[variable] = str(macToolchain / 'usr/bin' / program)
        macCompiler = environment['CC']
        for target in ('AARCH64_APPLE_DARWIN', 'X86_64_APPLE_DARWIN'):
            environment['CARGO_TARGET_' + target + '_LINKER'] = macCompiler
            for variable in ('CC', 'CXX', 'AR'):
                environment[variable + '_' + target.lower()] = environment[variable]
        if 'build-stackwalk' in options:
            error('Legacy stackwalk preparation still requires full Xcode 26.6.')
    else:
        macSdk = subprocess.check_output(
            ['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()
        macCompiler = subprocess.check_output(['xcrun', '--find', 'clang'], text=True).strip()
    with open(os.path.join(macSdk, 'SDKSettings.plist'), 'rb') as file:
        macSdkSettings = plistlib.load(file)
    macMinimum = macSdkSettings['SupportedTargets']['macosx']['MinimumDeploymentTarget']
    if not macRelease:
        macDeployment = os.environ.get('MACOSX_DEPLOYMENT_TARGET', macMinimum)
    if tuple(map(int, macDeployment.split('.'))) < tuple(map(int, macMinimum.split('.'))):
        error('The selected macOS SDK requires deployment target ' + macMinimum
            + ' or newer; select the older toolchain to build for ' + macDeployment + '.')
    environment.update({
        'SPECIAL_TARGET': 'mac',
        'MAKE_THREADS_CNT': '-j' + str(os.cpu_count()),
        'SDKROOT': macSdk,
        'MACOSX_DEPLOYMENT_TARGET': macDeployment,
        'UNGUARDED': '-Werror=unguarded-availability-new',
        'MIN_VER': '-mmacosx-version-min=' + macDeployment,
        'CMAKE_GENERATOR': 'Ninja',
    })

ignoreInCacheForThirdParty = [
    'USED_PREFIX',
    'LIBS_DIR',
    'SPECIAL_TARGET',
    'X8664',
]

environmentKeyString = ''
envForThirdPartyKeyString = ''
for key in environment:
    part = key + '=' + environment[key] + ';'
    environmentKeyString += part
    if not key in ignoreInCacheForThirdParty:
        envForThirdPartyKeyString += part
if mac:
    environmentKeyString += subprocess.check_output(
        [macCompiler, '--version'], text=True)
    environmentKeyString += json.dumps(macSdkSettings, sort_keys=True)
environmentKey = hashlib.sha1(environmentKeyString.encode('utf-8')).hexdigest()
envForThirdPartyKey = hashlib.sha1(envForThirdPartyKeyString.encode('utf-8')).hexdigest()

modifiedEnv = os.environ.copy()
if mac and macRelease:
    modifiedEnv.pop('TOOLCHAINS', None)
    modifiedEnv['PREPARE_DIR'] = scriptPath
for key in environment:
    modifiedEnv[key] = environment[key]
if win and 'NoDefaultCurrentDirectoryInExePath' in modifiedEnv:
    del modifiedEnv['NoDefaultCurrentDirectoryInExePath']

modifiedEnv['PATH'] = environment['PATH_PREFIX'] + modifiedEnv['PATH']

if mac:
    toolchainState = pathlib.Path(libsDir) / 'macos_toolchain.json'
    purpose = 'release' if macRelease else 'development'
    if toolchainState.is_file():
        previous = json.loads(toolchainState.read_text())
        if previous['purpose'] != purpose:
            error('Libraries was prepared for ' + previous['purpose']
                + ' builds. Use a separate dependency directory for ' + purpose + ' builds.')
    pathlib.Path(libsDir).mkdir(parents=True, exist_ok=True)
    toolchainState.write_text(json.dumps({
        'purpose': purpose,
        'compiler': macCompiler,
        'sdk': macSdk,
        'deployment_target': macDeployment,
    }, indent=2) + '\n')

pathlib.Path(os.path.join(libsDir, keysLoc)).mkdir(parents=True, exist_ok=True)
pathlib.Path(os.path.join(thirdPartyDir, keysLoc)).mkdir(parents=True, exist_ok=True)

def computeFileHash(path):
    sha1 = hashlib.sha1()
    with open(path, 'rb') as f:
        while True:
            data = f.read(256 * 1024)
            if not data:
                break
            sha1.update(data)
    return sha1.hexdigest()

def computeCacheKey(stage):
    if (stage['location'] == 'ThirdParty'):
        envKey = envForThirdPartyKey
    else:
        envKey = environmentKey
    objects = [
        envKey,
        stage['location'],
        stage['name'],
        stage['version'],
        stage['commands']
    ]
    if winarm and stage['name'] == 'ffmpeg':
        objects.append('MSVC=' + str(stage['msvc_version']))
    for pattern in stage['dependencies']:
        pathlist = glob.glob(os.path.join(libsDir, pattern))
        items = [pattern]
        if len(pathlist) == 0:
            pathlist = glob.glob(os.path.join(thirdPartyDir, pattern))
        if len(pathlist) == 0:
            error('Nothing found: ' + pattern)
        for path in pathlist:
            if not os.path.exists(path):
                error('Not found: ' + path)
            items.append(computeFileHash(path))
        objects.append(':'.join(items))
    return hashlib.sha1(';'.join(objects).encode('utf-8')).hexdigest()

def keyPath(stage):
    return os.path.join(stage['directory'], keysLoc, stage['name'])

def checkCacheKey(stage):
    if not 'key' in stage:
        error('Key not set in stage: ' + stage['name'])
    key = keyPath(stage)
    if not os.path.exists(os.path.join(stage['directory'], stage['name'])):
        return 'NotFound'
    if not os.path.exists(key):
        return 'Stale'
    with open(key, 'r') as file:
        return 'Good' if (file.read() == stage['key']) else 'Stale'

def clearCacheKey(stage):
    key = keyPath(stage)
    if os.path.exists(key):
        os.remove(key)

def writeCacheKey(stage):
    if not 'key' in stage:
        error('Key not set in stage: ' + stage['name'])
    key = keyPath(stage)
    with open(key, 'w') as file:
        file.write(stage['key'])

stages = []

def removeDir(folder):
    if win:
        return 'if exist ' + folder + ' rmdir /Q /S ' + folder + '\nif exist ' + folder + ' exit /b 1'
    return 'rm -rf ' + folder

def setVar(key, multilineValue):
    singlelineValue = ' '.join(multilineValue.replace('\n', '').split());
    if win:
        return 'SET "' + key + '=' + singlelineValue + '"';
    return key + '="' + singlelineValue + '"';

def filterByPlatform(commands):
    commands = commands.split('\n')
    result = ''
    dependencies = []
    version = '0'
    skip = False
    for command in commands:
        m = re.match(r'(!?)([a-z0-9_]+):', command)
        if m and m.group(2) != 'depends' and m.group(2) != 'version':
            scopes = m.group(2).split('_')
            inscope = 'common' in scopes
            if win and 'win' in scopes:
                inscope = True
            if win32 and 'win32' in scopes:
                inscope = True
            if win64 and 'win64' in scopes:
                inscope = True
            if winarm and 'winarm' in scopes:
                inscope = True
            if mac and 'mac' in scopes:
                inscope = True
            # if linux and 'linux' in scopes:
            #     inscope = True
            if 'release' in scopes:
                if 'skip-release' in options:
                    inscope = False
                elif len(scopes) == 1:
                    continue
            if 'asserts' in scopes:
                inscope = inscope and 'qt-asserts' in options
            skip = inscope if m.group(1) == '!' else not inscope
        elif not skip and not re.match(r'\s*#', command):
            if m and m.group(2) == 'version':
                version = version + '.' + command[len(m.group(0)):].strip()
            elif m and m.group(2) == 'depends':
                pattern = command[len(m.group(0)):].strip()
                dependencies.append(pattern)
            else:
                command = command.strip()
                if len(command) > 0:
                    result = result + command + '\n'
    return [result, dependencies, version]

def stage(name, commands, location = 'Libraries'):
    if location == 'Libraries':
        directory = libsDir
    elif location == 'ThirdParty':
        directory = thirdPartyDir
    else:
        error('Unknown location: ' + location)
    [commands, dependencies, version] = filterByPlatform(commands)
    if len(commands) > 0:
        stages.append({
            'name': name,
            'location': location,
            'directory': directory,
            'commands': commands,
            'version': version,
            'dependencies': dependencies
        })

def winFailOnEach(command):
    commands = command.split('\n')
    result = ''
    startingCommand = True
    for command in commands:
        command = re.sub(r'\$([A-Za-z0-9_]+)', r'%\1%', command)
        if re.search(r'\$[^<]', command):
            error('Bad command: ' + command)
        appendCall = startingCommand and not re.match(r'(if|for) ', command)
        called = 'call ' + command if appendCall else command
        result = result + called
        if command.endswith('^'):
            startingCommand = False
        else:
            startingCommand = True
            result = result + '\r\nif %errorlevel% neq 0 exit /b %errorlevel%\r\n'
    return result

def printCommands(commands):
    print('---------------------------------COMMANDS-LIST----------------------------------')
    print(commands, end='')
    print('--------------------------------------------------------------------------------')

def run(commands, env = None):
    if env is None:
        env = modifiedEnv
    printCommands(commands)
    if win:
        if os.path.exists("command.bat"):
            os.remove("command.bat")
        with open("command.bat", 'w') as file:
            file.write('@echo OFF\r\nset "NoDefaultCurrentDirectoryInExePath="\r\n' + winFailOnEach(commands))
        batPath = os.path.abspath("command.bat")
        result = subprocess.run(batPath, shell=True, env=env).returncode == 0
        if result and os.path.exists("command.bat"):
            os.remove("command.bat")
        return result
    elif re.search(r'\%', commands):
        error('Bad command: ' + commands)
    else:
        return subprocess.run("set -e\n" + commands, shell=True, env=env).returncode == 0

# Thanks https://stackoverflow.com/a/510364
class _Getch:
    """Gets a single character from standard input.  Does not echo to the
screen."""
    def __init__(self):
        try:
            self.impl = _GetchWindows()
        except ImportError:
            self.impl = _GetchUnix()

    def __call__(self): return self.impl()

class _GetchUnix:
    def __init__(self):
        import tty, sys

    def __call__(self):
        import sys, tty, termios
        fd = sys.stdin.fileno()
        old_settings = termios.tcgetattr(fd)
        try:
            tty.setraw(sys.stdin.fileno())
            ch = sys.stdin.read(1)
        finally:
            termios.tcsetattr(fd, termios.TCSADRAIN, old_settings)
        return ch

class _GetchWindows:
    def __init__(self):
        import msvcrt

    def __call__(self):
        import msvcrt
        return msvcrt.getch().decode('ascii')

getch = _Getch()

def unchangedQtTree(folder, built):
    # The build itself patches Qt submodules. Check for later edits instead.
    info = os.lstat(folder) if isinstance(folder, pathlib.Path) else folder.stat(follow_symlinks=False)
    if (info.st_file_attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT
            or info.st_mtime_ns > built):
        return False
    if stat.S_ISDIR(info.st_mode):
        with os.scandir(folder) as children:
            return all(unchangedQtTree(child, built) for child in children)
    return stat.S_ISREG(info.st_mode)

def removeOldQt():
    root = pathlib.Path(libsDir)
    keys = root / keysLoc
    if keys.resolve(strict=True) != keys:
        return
    config = 'lib/cmake/Qt6/Qt6Config.cmake'
    if not (root / ('Qt-' + qt) / config).is_file():
        return

    # An existing Telegram build may still need the old installation.
    cache = pathlib.Path(scriptPath).parents[2] / 'out' / 'CMakeCache.txt'
    settings = cache.read_bytes().lower() if cache.exists() else b''
    current = tuple(map(int, qt.split('.')))
    for key in keys.glob('qt_*'):
        match = re.fullmatch(r'qt_([0-9]+\.[0-9]+\.[0-9]+)', key.name)
        if not match:
            continue
        version = match[1]
        if tuple(map(int, version.split('.'))) >= current:
            continue
        source = root / key.name
        prefix = root / ('Qt-' + version)
        if not source.is_dir() or not prefix.is_dir():
            continue
        if any(p.name.lower().encode() in settings for p in (source, prefix)):
            print('Keeping Qt ' + version + ' referenced by ' + str(cache))
            continue
        if (key.resolve(strict=True) != key or key.stat().st_size != 40
                or not re.fullmatch(b'[0-9a-f]{40}', key.read_bytes())):
            continue
        built = key.stat().st_mtime_ns
        if not all(unchangedQtTree(p, built) for p in (source, prefix)):
            continue
        if not (source / '.git').is_dir() or not (prefix / config).is_file():
            continue
        expected = 'CMAKE_INSTALL_PREFIX:PATH=' + prefix.as_posix()
        buildCache = source / 'CMakeCache.txt'
        if not buildCache.is_file() or expected.encode() not in buildCache.read_bytes().splitlines():
            continue

        print('Removing older Qt ' + version)
        key.unlink()
        shutil.rmtree(source, onerror=removeReadOnly)
        shutil.rmtree(prefix, onerror=removeReadOnly)

def removeReadOnly(function, path, error):
    if function not in (os.unlink, os.remove) or not isinstance(error[1], PermissionError):
        raise error[1]
    info = os.lstat(path)
    if (info.st_nlink != 1 or info.st_file_attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT
            or not info.st_file_attributes & stat.FILE_ATTRIBUTE_READONLY):
        raise error[1]
    os.chmod(path, stat.S_IWRITE)
    function(path)

def runStages():
    qtReady = False
    onlyStages = []
    rebuildStale = False
    for arg in sys.argv[1:]:
        if arg in options:
            continue
        elif arg == 'silent':
            rebuildStale = True
            continue
        found = False
        for stage in stages:
            if stage['name'] == arg:
                onlyStages.append(arg)
                found = True
                break
        if not found:
            error('Unknown argument: ' + arg)
    count = len(stages)
    index = 0
    for stage in stages:
        if len(onlyStages) > 0 and not stage['name'] in onlyStages:
            continue
        stageEnvironment = modifiedEnv
        if winarm and stage['name'] == 'ffmpeg':
            try:
                stageEnvironment, stage['msvc_version'] = msvc.ffmpeg_environment(modifiedEnv)
            except RuntimeError as exception:
                error(str(exception))
        index = index + 1
        version = ('#' + str(stage['version'])) if (stage['version'] != '0') else ''
        prefix = '[' + str(index) + '/' + str(count) + '](' + stage['location'] + '/' + stage['name'] + version + ')'
        print(prefix + ': ', end = '', flush=True)
        stage['key'] = computeCacheKey(stage)
        commands = removeDir(stage['name']) + '\n' + stage['commands']
        checkResult = 'Forced' if len(onlyStages) > 0 else checkCacheKey(stage)
        if checkResult == 'Good':
            print('SKIPPING')
            continue
        elif checkResult == 'NotFound':
            print('NOT FOUND, ', end='')
        elif checkResult == 'Stale' or checkResult == 'Forced':
            if checkResult == 'Stale':
                print('CHANGED, ', end='')
            if rebuildStale:
                checkResult == 'Rebuild'
            else:
                print('(r)ebuild, rebuild (a)ll, (s)kip, (p)rint, (q)uit?: ', end='', flush=True)
                while True:
                    ch = 'r' if rebuildStale else getch()
                    if ch == 'q':
                        finish(0)
                    elif ch == 'p':
                        printCommands(commands)
                        checkResult = 'Printed'
                        break
                    elif ch == 's':
                        checkResult = 'Skip'
                        break
                    elif ch == 'r':
                        checkResult = 'Rebuild'
                        break
                    elif ch == 'a':
                        checkResult = 'Rebuild'
                        rebuildStale = True
                        break
        if checkResult == 'Printed':
            continue
        if checkResult == 'Skip':
            print('SKIPPING')
            continue
        clearCacheKey(stage)
        print('BUILDING:')
        os.chdir(stage['directory'])
        if not run(commands, stageEnvironment):
            print(prefix + ': FAILED')
            finish(1)
        writeCacheKey(stage)
        if stage['name'] == 'qt_' + qt:
            qtReady = True

    if win and qtReady and not onlyStages:
        try:
            removeOldQt()
        except OSError as e:
            print('Warning: Could not clean up older Qt builds:', e)

if customRunCommand:
    os.chdir(executePath)
    if len(runCommand) == 1 and runCommand[0] == 'shell':
        print('Preparing interactive mode..')
        if win:
            modifiedEnv['PROMPT'] = '(prepare) $P$G'
            subprocess.run("cmd.exe", shell=True, env=modifiedEnv)
        else:
            prompt = '(prepare) %~ %# '
            with tempfile.NamedTemporaryFile(mode='w', delete=False) as tmp_zshrc:
                tmp_zshrc.write(f'export PS1="{prompt}"\n')
                tmp_zshrc_path = tmp_zshrc.name
            subprocess.run(['zsh', '--rcs', tmp_zshrc_path], shell=True, env=modifiedEnv)
            os.remove(tmp_zshrc_path)
    elif not run(' '.join(runCommand) + '\n'):
        print('FAILED :(')
        finish(1)
    finish(0)

stage('patches', """
    git clone https://github.com/desktop-app/patches.git
    cd patches
    git checkout cd9c2782daac50d674a02c696dae4d257a1ea4b2
mac:
    sed -i '' "s/10.13/$MACOSX_DEPLOYMENT_TARGET/g" macos_meson_*.txt
    git clone https://github.com/desktop-app/qt6_highsierra_patches.git qt6_highsierra
    cd qt6_highsierra
    git checkout df21d71753b075f205e595effb7575b3435012c6
""")

stage('msys64', """
win:
    SET PATH=%THIRDPARTY_DIR%\\msys64\\usr\\bin;%PATH%
    SET CHERE_INVOKING=enabled_from_arguments
    SET MSYS2_PATH_TYPE=inherit

    powershell -Command "iwr -OutFile ./msys64.exe https://github.com/msys2/msys2-installer/releases/download/2026-09-27/msys2-base-x86_64-20260927.sfx.exe"
    msys64.exe
    del msys64.exe

    bash -c "pacman-key --init; pacman-key --populate; pacman -Syu --noconfirm"
    pacman -Syu --noconfirm ^
        make ^
        mingw-w64-ucrt-x86_64-diffutils ^
        mingw-w64-ucrt-x86_64-gperf ^
        mingw-w64-ucrt-x86_64-nasm ^
        mingw-w64-ucrt-x86_64-perl ^
        mingw-w64-ucrt-x86_64-pkgconf
""", 'ThirdParty')

stage('python', """
version: """ + (subprocess.run(['python', '-V'], capture_output=True, text=True, env=modifiedEnv).stdout.strip().split()[-1] if win else '0') + """
win:
    python -m venv python
    python\\Scripts\\activate.bat
    pip install pywin32 six meson
    deactivate
""", 'ThirdParty')

stage('NuGet', """
win:
    mkdir NuGet
    powershell -Command "iwr -OutFile ./NuGet/nuget.exe https://dist.nuget.org/win-x86-commandline/latest/nuget.exe"
""", 'ThirdParty')

stage('jom', """
win:
    powershell -Command "iwr -OutFile ./jom.zip https://master.qt.io/official_releases/jom/jom_1_1_3.zip"
    powershell -Command "Expand-Archive ./jom.zip"
    del jom.zip
""", 'ThirdParty')

if not mac or 'build-stackwalk' in options:
    stage('gyp', """
win:
    git clone https://github.com/desktop-app/gyp.git
    cd gyp
    git checkout 5e2425c47b
mac:
    python3 -m pip install \\
        --ignore-installed \\
        --target=$THIRDPARTY_DIR/gyp \\
        git+https://chromium.googlesource.com/external/gyp@master six
""", 'ThirdParty')

rustToolchain = '1.96.1'
stage('rust', """
win:
    powershell -Command "iwr -OutFile ./rustup-init.exe https://static.rust-lang.org/rustup/dist/x86_64-pc-windows-msvc/rustup-init.exe"
    SET "RUSTUP_HOME=%THIRDPARTY_DIR%\\rust\\rustup"
    SET "CARGO_HOME=%THIRDPARTY_DIR%\\rust\\cargo"
    rustup-init.exe -y --no-modify-path --profile minimal ^
        --default-toolchain """ + rustToolchain + """ ^
        --component rust-src
    del rustup-init.exe
mac:
    wget -O rustup-init.sh https://sh.rustup.rs
    export RUSTUP_HOME=$THIRDPARTY_DIR/rust/rustup
    export CARGO_HOME=$THIRDPARTY_DIR/rust/cargo
    sh rustup-init.sh -y --no-modify-path --profile minimal \\
        --default-toolchain """ + rustToolchain + """ \\
        --target aarch64-apple-darwin \\
        --target x86_64-apple-darwin
    rm rustup-init.sh
""", 'ThirdParty')

stage('lzma', """
win:
    git clone https://github.com/desktop-app/lzma.git
    cd lzma\\C\\Util\\LzmaLib
    SET "ToolsetProp="
winarm:
    SET "ToolsetProp=/property:PlatformToolset=v145"
win:
    msbuild -m LzmaLib.sln /property:Configuration=Debug /property:Platform="$X8664" %ToolsetProp%
release:
    msbuild -m LzmaLib.sln /property:Configuration=Release /property:Platform="$X8664" %ToolsetProp%
""")

stage('xz', """
!win:
    git clone -b v5.4 https://github.com/tukaani-project/xz.git
    cd xz
    git checkout 05af863c3166cddeb4ab935829b14e995c8346b4
depends:patches/xz-5.4.patch
    git apply ../patches/xz-5.4.patch
    sed -i '' '\\@check_symbol_exists(futimens "sys/types.h;sys/stat.h" HAVE_FUTIMENS)@d' CMakeLists.txt
    CFLAGS="$UNGUARDED" CPPFLAGS="$UNGUARDED" cmake -B build . \\
        -D CMAKE_OSX_ARCHITECTURES="x86_64;arm64" \\
        -D CMAKE_INSTALL_PREFIX:STRING=$USED_PREFIX
    cmake --build build
    cmake --install build
""")

stage('zlib', """
    git clone https://github.com/madler/zlib.git
    cd zlib
    git checkout e3dc0a85b7032e98380dec011bc8f2c2ee0d8fca
depends:patches/minizip/*.patch
    git apply ../patches/minizip/0001-bound-zip64-extra-fields.patch
    git apply ../patches/minizip/0002-require-adjacent-zip64-locator.patch
win:
    cmake . ^
        -DCMAKE_MSVC_RUNTIME_LIBRARY="MultiThreaded$<$<CONFIG:Debug>:Debug>" ^
        -DCMAKE_C_FLAGS="/DZLIB_WINAPI" ^
        -DZLIB_BUILD_SHARED=OFF ^
        -DZLIB_BUILD_TESTING=OFF ^
        -DZLIB_BUILD_MINIZIP=ON ^
        -DZLIB_MINIZIP_BUILD_SHARED=OFF ^
        -DZLIB_MINIZIP_BUILD_TESTING=OFF
    cmake --build . --config Debug
release:
    cmake --build . --config Release
mac:
    CFLAGS="$MIN_VER $UNGUARDED" LDFLAGS="$MIN_VER" ./configure \\
        --static \\
        --prefix=$USED_PREFIX \\
        --archs="-arch x86_64 -arch arm64"
    make $MAKE_THREADS_CNT
    make install
    cd contrib/minizip
    autoreconf -fi
    CFLAGS="$MIN_VER $UNGUARDED -arch arm64" CPPFLAGS="$MIN_VER $UNGUARDED -arch arm64" LDFLAGS="$MIN_VER" ./configure --enable-static --disable-shared --host=arm --prefix=$USED_PREFIX
    make $MAKE_THREADS_CNT
    mkdir out.arm64
    mv .libs/libminizip.a out.arm64
    make clean
    CFLAGS="$MIN_VER $UNGUARDED -arch x86_64" CPPFLAGS="$MIN_VER $UNGUARDED -arch x86_64" LDFLAGS="$MIN_VER" ./configure --enable-static --disable-shared --host=x86_64 --prefix=$USED_PREFIX
    make $MAKE_THREADS_CNT
    mkdir out.x86_64
    mv .libs/libminizip.a out.x86_64
    lipo -create out.arm64/libminizip.a out.x86_64/libminizip.a -output .libs/libminizip.a
    make install
""")

stage('mozjpeg', """
    git clone -b v4.1.5 https://github.com/mozilla/mozjpeg.git
    cd mozjpeg
win:
    cmake . ^
        -DCMAKE_POLICY_VERSION_MINIMUM=3.5 ^
        -DWITH_JPEG8=ON ^
        -DPNG_SUPPORTED=OFF
    cmake --build . --config Debug
release:
    cmake --build . --config Release
mac:
    CFLAGS="-arch arm64" cmake -B build.arm64 . \\
        -D CMAKE_POLICY_VERSION_MINIMUM=3.5 \\
        -D CMAKE_SYSTEM_NAME=Darwin \\
        -D CMAKE_SYSTEM_PROCESSOR=arm64 \\
        -D CMAKE_BUILD_TYPE=Release \\
        -D CMAKE_INSTALL_PREFIX=$USED_PREFIX \\
        -D WITH_JPEG8=ON \\
        -D ENABLE_SHARED=OFF \\
        -D PNG_SUPPORTED=OFF
    cmake --build build.arm64
    CFLAGS="-arch x86_64" cmake -B build . \\
        -D CMAKE_POLICY_VERSION_MINIMUM=3.5 \\
        -D CMAKE_SYSTEM_NAME=Darwin \\
        -D CMAKE_SYSTEM_PROCESSOR=x86_64 \\
        -D CMAKE_BUILD_TYPE=Release \\
        -D CMAKE_INSTALL_PREFIX=$USED_PREFIX \\
        -D WITH_JPEG8=ON \\
        -D ENABLE_SHARED=OFF \\
        -D PNG_SUPPORTED=OFF
    cmake --build build
    lipo -create build.arm64/libjpeg.a build/libjpeg.a -output build/libjpeg.a
    lipo -create build.arm64/libturbojpeg.a build/libturbojpeg.a -output build/libturbojpeg.a
    cmake --install build
""")

stage('openssl3', """
    git clone -b openssl-3.5.10 https://github.com/openssl/openssl openssl3
    cd openssl3
win32:
    perl Configure no-shared no-tests debug-VC-WIN32 /FS
win64:
    perl Configure no-shared no-tests debug-VC-WIN64A /FS
winarm:
    perl Configure no-shared no-tests debug-VC-WIN64-ARM /FS
win:
    jom -j%NUMBER_OF_PROCESSORS% build_libs
    mkdir out.dbg
    move libcrypto.lib out.dbg
    move libssl.lib out.dbg
    move ossl_static.pdb out.dbg
release:
    move out.dbg\\ossl_static.pdb out.dbg\\ossl_static
    jom clean
    move out.dbg\\ossl_static out.dbg\\ossl_static.pdb
win32_release:
    perl Configure no-shared no-tests VC-WIN32 /FS
win64_release:
    perl Configure no-shared no-tests VC-WIN64A /FS
winarm_release:
    perl Configure no-shared no-tests VC-WIN64-ARM /FS /Gs4096
win_release:
    jom -j%NUMBER_OF_PROCESSORS% build_libs
    mkdir out
    move libcrypto.lib out
    move libssl.lib out
    move ossl_static.pdb out
mac:
    ./Configure --prefix=$USED_PREFIX no-shared no-tests darwin64-arm64-cc $MIN_VER
    make build_libs $MAKE_THREADS_CNT
    mkdir out.arm64
    mv libssl.a out.arm64
    mv libcrypto.a out.arm64
    make clean
    ./Configure --prefix=$USED_PREFIX no-shared no-tests darwin64-x86_64-cc $MIN_VER
    make build_libs $MAKE_THREADS_CNT
    mkdir out.x86_64
    mv libssl.a out.x86_64
    mv libcrypto.a out.x86_64
    lipo -create out.arm64/libcrypto.a out.x86_64/libcrypto.a -output libcrypto.a
    lipo -create out.arm64/libssl.a out.x86_64/libssl.a -output libssl.a
""")

stage('opus', """
    mkdir opus
    cd opus
    curl -fL -o opus.tar.gz https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz
win:
    powershell -Command "if ((Get-FileHash opus.tar.gz -Algorithm SHA256).Hash -ne '6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1') { exit 1 }"
mac:
    echo "6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1  opus.tar.gz" | shasum -a 256 -c -
common:
    tar -xzf opus.tar.gz --strip-components=1
    cmake -E rm opus.tar.gz
depends:patches/opus/*.patch
win:
    SET "GIT_CEILING_DIRECTORIES=%LIBS_DIR%"
    for /f "delims=" %%i in ('dir /b /a-d /on ..\\patches\\opus\\*.patch') do (git apply "..\\patches\\opus\\%%i" || exit /b 1)
mac:
    find ../patches/opus -type f -name '*.patch' -print0 | sort -z | GIT_CEILING_DIRECTORIES="$(dirname "$PWD")" xargs -0 git apply
win32_win64:
    SET "CFLAGS=/DUSE_WEIGHTS_FILE"
winarm:
    # MSVC doesn't define __ARM_NEON, but the Opus DNN code requires it.
    SET "CFLAGS=/DUSE_WEIGHTS_FILE /D__ARM_NEON"
win:
    cmake -B out . ^
        -DCMAKE_INSTALL_PREFIX=%LIBS_DIR%/local ^
        -DOPUS_STATIC_RUNTIME=ON ^
winarm:
        -DOPUS_PRESUME_NEON=ON ^
win:
        -DOPUS_DRED=ON
    cmake --build out --config Debug
    cmake --build out --config Release
    cmake --install out --config Release
mac:
    CFLAGS="$UNGUARDED -DUSE_WEIGHTS_FILE" CPPFLAGS="$UNGUARDED" cmake -B build . \\
        -D CMAKE_OSX_ARCHITECTURES="x86_64;arm64" \\
        -D CMAKE_BUILD_TYPE=Release \\
        -D CMAKE_INSTALL_PREFIX:STRING=$USED_PREFIX \\
        -D OPUS_DRED=ON
    cmake --build build
    cmake --install build
""")

stage('rnnoise', """
    git clone https://github.com/desktop-app/rnnoise.git
    cd rnnoise
    git checkout d8ea2b0
    mkdir out
    cd out
win:
    cmake .. -DCMAKE_MSVC_RUNTIME_LIBRARY="MultiThreaded$<$<CONFIG:Debug>:Debug>"
    cmake --build . --config Debug
release:
    cmake --build . --config Release
!win:
    mkdir Debug
    cd Debug
    cmake ../.. \\
        -D CMAKE_BUILD_TYPE=Debug \\
        -D CMAKE_OSX_ARCHITECTURES="x86_64;arm64"
    cmake --build .
release:
    cd ..
    mkdir Release
    cd Release
    cmake ../.. \\
        -D CMAKE_BUILD_TYPE=Release \\
        -D CMAKE_OSX_ARCHITECTURES="x86_64;arm64"
    cmake --build .
""")

stage('libiconv', """
mac:
    VERSION=1.18
    rm -f libiconv.tar.gz
    wget --timeout=30 --tries=2 -O libiconv.tar.gz ftp://ftp.gnu.org/gnu/libiconv/libiconv-$VERSION.tar.gz || wget -O libiconv.tar.gz https://ftp.gnu.org/pub/gnu/libiconv/libiconv-$VERSION.tar.gz
    rm -rf libiconv-$VERSION
    tar -xvzf libiconv.tar.gz
    rm libiconv.tar.gz
    mv libiconv-$VERSION libiconv
    cd libiconv
    CFLAGS="$MIN_VER $UNGUARDED -arch arm64" CPPFLAGS="$MIN_VER $UNGUARDED -arch arm64" LDFLAGS="$MIN_VER" ./configure --enable-static --host=arm --prefix=$USED_PREFIX
    make $MAKE_THREADS_CNT
    mkdir out.arm64
    mv lib/.libs/libiconv.a out.arm64
    make clean
    CFLAGS="$MIN_VER $UNGUARDED -arch x86_64" CPPFLAGS="$MIN_VER $UNGUARDED -arch x86_64" LDFLAGS="$MIN_VER" ./configure --enable-static --host=x86_64 --prefix=$USED_PREFIX
    make $MAKE_THREADS_CNT
    mkdir out.x86_64
    mv lib/.libs/libiconv.a out.x86_64
    lipo -create out.arm64/libiconv.a out.x86_64/libiconv.a -output lib/.libs/libiconv.a
    make install
""")

stage('gas-preprocessor', """
win:
    git clone https://github.com/FFmpeg/gas-preprocessor
    cd gas-preprocessor
    echo @echo off > cpp.bat
    echo cl %%%%%%** >> cpp.bat
""")

# Somehow in x86 Debug build dav1d crashes on AV1 10bpc videos.
stage('dav1d', """
    git clone -b 1.5.5 https://code.videolan.org/videolan/dav1d.git
    cd dav1d
win32:
    SET "TARGET=x86"
    SET "DAV1D_ASM_DISABLE=-Denable_asm=false"
win64:
    SET "TARGET=x86_64"
    SET "DAV1D_ASM_DISABLE="
winarm:
    SET "TARGET=aarch64"
    SET "DAV1D_ASM_DISABLE="
    SET "PATH=%LIBS_DIR%\\gas-preprocessor;%PATH%"
    echo armasm64 fails with 'syntax error in expression: tbnz x14, #4, 8f' as if this instruction is unknown/unsupported.
    git revert --no-edit d503bb0ccaf104b2f13da0f092e09cc9411b3297
win:
    set FILE=cross-file.txt
    echo [binaries] > %FILE%
    echo c = 'cl' >> %FILE%
    echo cpp = 'cl' >> %FILE%
    echo ar = 'lib' >> %FILE%
    echo windres = 'rc' >> %FILE%
    echo [host_machine] >> %FILE%
    echo system = 'windows' >> %FILE%
    echo cpu_family = '%TARGET%' >> %FILE%
    echo cpu = '%TARGET%' >> %FILE%
    echo endian = 'little' >> %FILE%

depends:python/Scripts/activate.bat
    %THIRDPARTY_DIR%\\python\\Scripts\\activate.bat
    meson setup --cross-file %FILE% --prefix %LIBS_DIR%/local --default-library=static --buildtype=debug -Denable_tools=false -Denable_tests=false %DAV1D_ASM_DISABLE% -Db_vscrt=mtd builddir-debug
    meson compile -C builddir-debug
    meson install -C builddir-debug
release:
    meson setup --cross-file %FILE% --prefix %LIBS_DIR%/local --default-library=static --buildtype=release -Denable_tools=false -Denable_tests=false -Db_vscrt=mt builddir-release
    meson compile -C builddir-release
    meson install -C builddir-release
win:
    copy %LIBS_DIR%\\local\\lib\\libdav1d.a %LIBS_DIR%\\local\\lib\\dav1d.lib
    deactivate
mac:
    buildOneArch() {
        arch=$1
        folder=`pwd`/$2

        meson setup \\
            --cross-file ../patches/macos_meson_${arch}.txt \\
            --prefix ${USED_PREFIX} \\
            --default-library=static \\
            --buildtype=minsize \\
            -Denable_tools=false \\
            -Denable_tests=false \\
            ${folder}
        meson compile -C ${folder}
        meson install -C ${folder}

        mv ${USED_PREFIX}/lib/libdav1d.a ${folder}/libdav1d.a
    }

    buildOneArch arm64 build.arm64
    buildOneArch x86_64 build

    lipo -create build.arm64/libdav1d.a build/libdav1d.a -output ${USED_PREFIX}/lib/libdav1d.a
""")

stage('openh264', """
    git clone -b v2.7.0 https://github.com/cisco/openh264.git
    cd openh264
win32:
    SET "TARGET=x86"
win64:
    SET "TARGET=x86_64"
winarm:
    SET "TARGET=aarch64"
    SET "PATH=%LIBS_DIR%\\gas-preprocessor;%PATH%"
win:
    set FILE=cross-file.txt
    echo [binaries] > %FILE%
    echo c = 'cl' >> %FILE%
    echo cpp = 'cl' >> %FILE%
    echo ar = 'lib' >> %FILE%
    echo windres = 'rc' >> %FILE%
    echo [host_machine] >> %FILE%
    echo system = 'windows' >> %FILE%
    echo cpu_family = '%TARGET%' >> %FILE%
    echo cpu = '%TARGET%' >> %FILE%
    echo endian = 'little' >> %FILE%

depends:python/Scripts/activate.bat
    %THIRDPARTY_DIR%\\python\\Scripts\\activate.bat
    meson setup --cross-file %FILE% --prefix %LIBS_DIR%/local --default-library=static --buildtype=debug -Db_vscrt=mtd builddir-debug
    meson compile -C builddir-debug
    meson install -C builddir-debug
release:
    meson setup --cross-file %FILE% --prefix %LIBS_DIR%/local --default-library=static --buildtype=release -Db_vscrt=mt builddir-release
    meson compile -C builddir-release
    meson install -C builddir-release
win:
    copy %LIBS_DIR%\\local\\lib\\libopenh264.a %LIBS_DIR%\\local\\lib\\openh264.lib
    deactivate
mac:
    buildOneArch() {
        arch=$1
        folder=`pwd`/$2

        meson setup \
            --cross-file ../patches/macos_meson_${arch}.txt \
            --prefix ${USED_PREFIX} \
            --default-library=static \
            --buildtype=minsize \
            ${folder}
        meson compile -C ${folder}
        meson install -C ${folder}

        mv ${USED_PREFIX}/lib/libopenh264.a ${folder}/libopenh264.a
    }

    buildOneArch aarch64 build.aarch64
    buildOneArch x86_64 build.x86_64

    lipo -create build.aarch64/libopenh264.a build.x86_64/libopenh264.a -output ${USED_PREFIX}/lib/libopenh264.a
""")

stage('libavif', """
    git clone -b v1.4.2 https://github.com/AOMediaCodec/libavif.git
    cd libavif
win:
    cmake . ^
        -DCMAKE_INSTALL_PREFIX=%LIBS_DIR%/local ^
        -DCMAKE_MSVC_RUNTIME_LIBRARY="MultiThreaded$<$<CONFIG:Debug>:Debug>" ^
        -DCMAKE_POLICY_DEFAULT_CMP0091=NEW ^
        -DBUILD_SHARED_LIBS=OFF ^
        -DAVIF_ENABLE_WERROR=OFF ^
        -DAVIF_CODEC_DAV1D=SYSTEM ^
        -DAVIF_LIBYUV=OFF
    cmake --build . --config Debug
    cmake --install . --config Debug
release:
    cmake --build . --config Release
    cmake --install . --config Release
mac:
    cmake . \\
        -D CMAKE_OSX_ARCHITECTURES="x86_64;arm64" \\
        -D CMAKE_INSTALL_PREFIX:STRING=$USED_PREFIX \\
        -D BUILD_SHARED_LIBS=OFF \\
        -D AVIF_ENABLE_WERROR=OFF \\
        -D AVIF_CODEC_DAV1D=SYSTEM \\
        -D AVIF_LIBYUV=OFF
    cmake --build . --config MinSizeRel
    cmake --install . --config MinSizeRel
""")

stage('libwebp', """
depends:patches/libwebp.patch
    git clone -b v1.6.0 https://github.com/webmproject/libwebp.git
    cd libwebp
    git apply ../patches/libwebp.patch
win:
    nmake /f Makefile.vc CFG=debug-static OBJDIR=out RTLIBCFG=static all
    nmake /f Makefile.vc CFG=release-static OBJDIR=out RTLIBCFG=static all
    copy out\\release-static\\$X8664\\lib\\libwebp.lib out\\release-static\\$X8664\\lib\\webp.lib
    copy out\\release-static\\$X8664\\lib\\libwebpdemux.lib out\\release-static\\$X8664\\lib\\webpdemux.lib
    copy out\\release-static\\$X8664\\lib\\libwebpmux.lib out\\release-static\\$X8664\\lib\\webpmux.lib
mac:
    buildOneArch() {
        arch=$1
        folder=$2

        CFLAGS=$UNGUARDED cmake -B $folder . \\
            -D CMAKE_BUILD_TYPE=Release \\
            -D CMAKE_INSTALL_PREFIX=$USED_PREFIX \\
            -D CMAKE_OSX_ARCHITECTURES=$arch \\
            -D WEBP_BUILD_ANIM_UTILS=OFF \\
            -D WEBP_BUILD_CWEBP=OFF \\
            -D WEBP_BUILD_DWEBP=OFF \\
            -D WEBP_BUILD_GIF2WEBP=OFF \\
            -D WEBP_BUILD_IMG2WEBP=OFF \\
            -D WEBP_BUILD_VWEBP=OFF \\
            -D WEBP_BUILD_WEBPMUX=OFF \\
            -D WEBP_BUILD_WEBPINFO=OFF \\
            -D WEBP_BUILD_EXTRAS=OFF
        cmake --build $folder
    }
    buildOneArch arm64 build.arm64
    buildOneArch x86_64 build

    lipo -create build.arm64/libsharpyuv.a build/libsharpyuv.a -output build/libsharpyuv.a
    lipo -create build.arm64/libwebp.a build/libwebp.a -output build/libwebp.a
    lipo -create build.arm64/libwebpdemux.a build/libwebpdemux.a -output build/libwebpdemux.a
    lipo -create build.arm64/libwebpmux.a build/libwebpmux.a -output build/libwebpmux.a
    cmake --install build
""")

stage('libjxl', """
depends:patches/libjxl.patch
    git clone -b v0.13.0 --recursive https://github.com/libjxl/libjxl.git
    cd libjxl
    git apply ../patches/libjxl.patch
    cd third_party
    cd brotli
    git checkout v1.2.1
    cd ..
    cd ..
""" + setVar("cmake_defines", """
    -DBUILD_SHARED_LIBS=OFF
    -DBUILD_TESTING=OFF
    -DJPEGXL_ENABLE_FUZZERS=OFF
    -DJPEGXL_ENABLE_DEVTOOLS=OFF
    -DJPEGXL_ENABLE_TOOLS=OFF
    -DJPEGXL_ENABLE_DOXYGEN=OFF
    -DJPEGXL_ENABLE_MANPAGES=OFF
    -DJPEGXL_ENABLE_EXAMPLES=OFF
    -DJPEGXL_ENABLE_JNI=OFF
    -DJPEGXL_ENABLE_SJPEG=OFF
    -DJPEGXL_ENABLE_OPENEXR=OFF
    -DJPEGXL_ENABLE_SKCMS=ON
    -DJPEGXL_ENABLE_VIEWERS=OFF
    -DJPEGXL_ENABLE_TCMALLOC=OFF
    -DJPEGXL_ENABLE_PLUGINS=OFF
    -DJPEGXL_ENABLE_COVERAGE=OFF
    -DJPEGXL_WARNINGS_AS_ERRORS=OFF
""") + """
win:
    cmake . ^
        -DCMAKE_INSTALL_PREFIX=%LIBS_DIR%/local ^
        -DCMAKE_MSVC_RUNTIME_LIBRARY="MultiThreaded$<$<CONFIG:Debug>:Debug>" ^
        -DCMAKE_C_FLAGS="/DJXL_STATIC_DEFINE /DJXL_THREADS_STATIC_DEFINE /DJXL_CMS_STATIC_DEFINE" ^
        -DCMAKE_CXX_FLAGS="/DJXL_STATIC_DEFINE /DJXL_THREADS_STATIC_DEFINE /DJXL_CMS_STATIC_DEFINE" ^
        %cmake_defines%
    cmake --build . --config Debug
    cmake --install . --config Debug
release:
    cmake --build . --config Release
    cmake --install . --config Release
mac:
    cmake . \\
        -D CMAKE_OSX_ARCHITECTURES="x86_64;arm64" \\
        -D CMAKE_INSTALL_PREFIX:STRING=$USED_PREFIX \\
        ${cmake_defines}
    cmake --build . --config MinSizeRel
    cmake --install . --config MinSizeRel
""")

stage('libvpx', """
    git clone https://github.com/webmproject/libvpx.git
depends:patches/libvpx/*.patch
    cd libvpx
    git checkout v1.14.1
win:
    for /f "delims=" %%i in ('dir /b /a-d /on ..\\patches\\libvpx\\*.patch') do (git apply "..\\patches\\libvpx\\%%i" || exit /b 1)

    SET PATH=%THIRDPARTY_DIR%\\msys64\\usr\\bin;%PATH%
    SET CHERE_INVOKING=enabled_from_arguments
    SET MSYS2_PATH_TYPE=inherit

win32:
    SET "TOOLCHAIN=x86-win32-vs17"
win64:
    SET "TOOLCHAIN=x86_64-win64-vs17"
winarm:
    SET "TOOLCHAIN=arm64-win64-vs17-v145"
win:
depends:patches/build_libvpx_win.sh
    bash --login ../patches/build_libvpx_win.sh
mac:
    find ../patches/libvpx -type f -print0 | sort -z | xargs -0 git apply

    ./configure --prefix=$USED_PREFIX \
    --target=arm64-darwin20-gcc \
    --disable-examples \
    --disable-unit-tests \
    --disable-tools \
    --disable-docs \
    --enable-vp8 \
    --enable-vp9 \
    --enable-webm-io \
    --size-limit=4096x4096

    make $MAKE_THREADS_CNT

    mkdir out.arm64
    mv libvpx.a out.arm64

    make clean

    ./configure --prefix=$USED_PREFIX \
    --target=x86_64-darwin20-gcc \
    --disable-examples \
    --disable-unit-tests \
    --disable-tools \
    --disable-docs \
    --enable-vp8 \
    --enable-vp9 \
    --enable-webm-io \
    --size-limit=4096x4096

    make $MAKE_THREADS_CNT

    mkdir out.x86_64
    mv libvpx.a out.x86_64

    lipo -create out.arm64/libvpx.a out.x86_64/libvpx.a -output libvpx.a

    make install
""")

stage('liblcms2', """
    git clone -b lcms2.20 https://github.com/mm2/Little-CMS.git liblcms2
    cd liblcms2
win:
depends:python/Scripts/activate.bat
    %THIRDPARTY_DIR%\\python\\Scripts\\activate.bat
    meson setup --default-library=static --buildtype=debug -Db_vscrt=mtd out/Debug
    meson compile -C out/Debug
    meson setup --default-library=static --buildtype=release -Db_vscrt=mt out/Release
    meson compile -C out/Release
    deactivate
mac:
    buildOneArch() {
        arch=$1
        folder=`pwd`/$2

        meson setup \\
            --cross-file ../patches/macos_meson_${arch}.txt \\
            --prefix ${USED_PREFIX} \\
            --default-library=static \\
            --buildtype=minsize \\
            ${folder}
        meson compile -C ${folder}
        meson install -C ${folder}

        mv ${USED_PREFIX}/lib/liblcms2.a ${folder}/liblcms2.a
    }

    buildOneArch arm64 build.arm64
    buildOneArch x86_64 build

    lipo -create build.arm64/liblcms2.a build/liblcms2.a -output ${USED_PREFIX}/lib/liblcms2.a
""")

stage('nv-codec-headers', """
win:
    git clone -b n12.1.14.0 https://github.com/FFmpeg/nv-codec-headers.git
""")

stage('ffmpeg', """
    git clone -b release/8.1 https://github.com/FFmpeg/FFmpeg.git ffmpeg
    cd ffmpeg
    git checkout ffe6cbcbb34c2e352d18ca16b998e4887354a418
depends:cache_keys/opus
depends:patches/ffmpeg/*.patch
win:
    for /f "delims=" %%i in ('dir /b /a-d /on ..\\patches\\ffmpeg\\*.patch') do (git apply "..\\patches\\ffmpeg\\%%i" || exit /b 1)
mac:
    find ../patches/ffmpeg -type f -name '*.patch' -print0 | sort -z | xargs -0 git apply
win:
depends:patches/ffmpeg.patch
    git apply ../patches/ffmpeg.patch

    SET PATH=%THIRDPARTY_DIR%\\msys64\\usr\\bin;%PATH%
    SET CHERE_INVOKING=enabled_from_arguments
    SET MSYS2_PATH_TYPE=inherit

    SET "ARCH_PARAM="
winarm:
    SET "ARCH_PARAM=--arch=aarch64"
win:
depends:patches/build_ffmpeg_win.sh
    bash --login ../patches/build_ffmpeg_win.sh
mac:
    export PKG_CONFIG_PATH=$USED_PREFIX/lib/pkgconfig

    configureFFmpeg() {
        arch=$1

        ./configure --prefix=$USED_PREFIX \
        --enable-cross-compile \
        --target-os=darwin \
        --arch="$arch" \
        --extra-cflags="$MIN_VER -arch $arch $UNGUARDED -I$USED_PREFIX/include" \
        --extra-cxxflags="$MIN_VER -arch $arch $UNGUARDED -I$USED_PREFIX/include" \
        --extra-ldflags="$MIN_VER -arch $arch $USED_PREFIX/lib/libopus.a -lc++" \
        --disable-programs \
        --disable-doc \
        --disable-network \
        --disable-autodetect \
        --disable-everything \
        --disable-iamf \
        --enable-protocol=file \
        --enable-libdav1d \
        --enable-libopenh264 \
        --enable-libopus \
        --enable-libvpx \
        --enable-videotoolbox \
        --enable-hwaccel=av1_videotoolbox \
        --enable-hwaccel=h264_videotoolbox \
        --enable-hwaccel=hevc_videotoolbox \
        --enable-hwaccel=mpeg1_videotoolbox \
        --enable-hwaccel=mpeg2_videotoolbox \
        --enable-hwaccel=mpeg4_videotoolbox \
        --enable-decoder=aac \
        --enable-decoder=aac_fixed \
        --enable-decoder=aac_latm \
        --enable-decoder=aasc \
        --enable-decoder=ac3 \
        --enable-decoder=alac \
        --enable-decoder=av1 \
        --enable-decoder=eac3 \
        --enable-decoder=flac \
        --enable-decoder=gif \
        --enable-decoder=h264 \
        --enable-decoder=hevc \
        --enable-decoder=libdav1d \
        --enable-decoder=libvpx_vp8 \
        --enable-decoder=libvpx_vp9 \
        --enable-decoder=mp1 \
        --enable-decoder=mp1float \
        --enable-decoder=mp2 \
        --enable-decoder=mp2float \
        --enable-decoder=mp3 \
        --enable-decoder=mp3float \
        --enable-decoder=mp3on4 \
        --enable-decoder=mp3on4float \
        --enable-decoder=mpeg1video \
        --enable-decoder=mpeg2video \
        --enable-decoder=mpeg4 \
        --enable-decoder=msmpeg4v2 \
        --enable-decoder=msmpeg4v3 \
        --enable-decoder=opus \
        --enable-decoder=pcm_alaw \
        --enable-decoder=pcm_f32be \
        --enable-decoder=pcm_f32le \
        --enable-decoder=pcm_f64be \
        --enable-decoder=pcm_f64le \
        --enable-decoder=pcm_mulaw \
        --enable-decoder=pcm_s16be \
        --enable-decoder=pcm_s16le \
        --enable-decoder=pcm_s24be \
        --enable-decoder=pcm_s24le \
        --enable-decoder=pcm_s32be \
        --enable-decoder=pcm_s32le \
        --enable-decoder=pcm_s64be \
        --enable-decoder=pcm_s64le \
        --enable-decoder=pcm_s8 \
        --enable-decoder=pcm_u16be \
        --enable-decoder=pcm_u16le \
        --enable-decoder=pcm_u24be \
        --enable-decoder=pcm_u24le \
        --enable-decoder=pcm_u32be \
        --enable-decoder=pcm_u32le \
        --enable-decoder=pcm_u8 \
        --enable-decoder=vorbis \
        --enable-decoder=vp8 \
        --enable-decoder=wavpack \
        --enable-decoder=wmalossless \
        --enable-decoder=wmapro \
        --enable-decoder=wmav1 \
        --enable-decoder=wmav2 \
        --enable-decoder=wmavoice \
        --enable-encoder=aac \
        --enable-encoder=libopus \
        --enable-encoder=libopenh264 \
        --enable-encoder=libvpx_vp9 \
        --enable-encoder=pcm_s16le \
        --enable-filter=atempo \
        --enable-parser=aac \
        --enable-parser=aac_latm \
        --enable-parser=ac3 \
        --enable-parser=flac \
        --enable-parser=gif \
        --enable-parser=h264 \
        --enable-parser=hevc \
        --enable-parser=mpeg4video \
        --enable-parser=mpegaudio \
        --enable-parser=mpegvideo \
        --enable-parser=opus \
        --enable-parser=vorbis \
        --enable-demuxer=aac \
        --enable-demuxer=flac \
        --enable-demuxer=gif \
        --enable-demuxer=matroska \
        --enable-demuxer=mov \
        --enable-demuxer=mp3 \
        --enable-demuxer=ogg \
        --enable-demuxer=wav \
        --enable-muxer=mp4 \
        --enable-muxer=opus \
        --enable-muxer=wav \
        --enable-muxer=webm
    }

    configureFFmpeg arm64
    make $MAKE_THREADS_CNT

    mkdir out.arm64
    mv libavfilter/libavfilter.a out.arm64
    mv libavformat/libavformat.a out.arm64
    mv libavcodec/libavcodec.a out.arm64
    mv libswresample/libswresample.a out.arm64
    mv libswscale/libswscale.a out.arm64
    mv libavutil/libavutil.a out.arm64

    make clean

    configureFFmpeg x86_64
    make $MAKE_THREADS_CNT

    mkdir out.x86_64
    mv libavfilter/libavfilter.a out.x86_64
    mv libavformat/libavformat.a out.x86_64
    mv libavcodec/libavcodec.a out.x86_64
    mv libswresample/libswresample.a out.x86_64
    mv libswscale/libswscale.a out.x86_64
    mv libavutil/libavutil.a out.x86_64

    lipo -create out.arm64/libavfilter.a out.x86_64/libavfilter.a -output libavfilter/libavfilter.a
    lipo -create out.arm64/libavformat.a out.x86_64/libavformat.a -output libavformat/libavformat.a
    lipo -create out.arm64/libavcodec.a out.x86_64/libavcodec.a -output libavcodec/libavcodec.a
    lipo -create out.arm64/libswresample.a out.x86_64/libswresample.a -output libswresample/libswresample.a
    lipo -create out.arm64/libswscale.a out.x86_64/libswscale.a -output libswscale/libswscale.a
    lipo -create out.arm64/libavutil.a out.x86_64/libavutil.a -output libavutil/libavutil.a

    make install
""")

stage('libheif', """
depends:patches/libheif.patch
    git clone -b v1.23.7 https://github.com/strukturag/libheif.git
    cd libheif
    git apply ../patches/libheif.patch
win:
    %THIRDPARTY_DIR%\\msys64\\usr\\bin\\sed.exe -i 's/HAVE_VISIBILITY/LIBHEIF_STATIC_BUILD/g' libheif/CMakeLists.txt
    %THIRDPARTY_DIR%\\msys64\\usr\\bin\\sed.exe -i 's/HAVE_VISIBILITY/LIBHEIF_STATIC_BUILD/g' heifio/CMakeLists.txt
    cmake . ^
        -DCMAKE_INSTALL_PREFIX=%LIBS_DIR%/local ^
        -DCMAKE_MSVC_RUNTIME_LIBRARY="MultiThreaded$<$<CONFIG:Debug>:Debug>" ^
        -DBUILD_SHARED_LIBS=OFF ^
        -DBUILD_DOCUMENTATION=OFF ^
        -DBUILD_TESTING=OFF ^
        -DENABLE_PLUGIN_LOADING=OFF ^
        -DWITH_LIBDE265=OFF ^
        -DWITH_FFMPEG_DECODER=ON ^
        -DFFMPEG_ROOT=%LIBS_DIR%/local ^
        -DWITH_X264=OFF ^
        -DWITH_OpenH264_DECODER=OFF ^
        -DWITH_SvtEnc=OFF ^
        -DWITH_SvtEnc_PLUGIN=OFF ^
        -DWITH_RAV1E=OFF ^
        -DWITH_RAV1E_PLUGIN=OFF ^
        -DWITH_LIBSHARPYUV=OFF ^
        -DCMAKE_DISABLE_FIND_PACKAGE_TIFF=TRUE ^
        -DCMAKE_DISABLE_FIND_PACKAGE_JPEG=TRUE ^
        -DCMAKE_DISABLE_FIND_PACKAGE_PNG=TRUE ^
        -DWITH_EXAMPLES=OFF
    cmake --build . --config Debug
    cmake --install . --config Debug
release:
    cmake --build . --config Release
    cmake --install . --config Release
mac:
    cmake . \\
        -D CMAKE_OSX_ARCHITECTURES="x86_64;arm64" \\
        -D CMAKE_INSTALL_PREFIX:STRING=$USED_PREFIX \\
        -D BUILD_SHARED_LIBS=OFF \\
        -D BUILD_DOCUMENTATION=OFF \\
        -D BUILD_TESTING=OFF \\
        -D ENABLE_PLUGIN_LOADING=OFF \\
        -D WITH_GDK_PIXBUF=OFF \\
        -D WITH_AOM_ENCODER=OFF \\
        -D WITH_AOM_DECODER=OFF \\
        -D WITH_X265=OFF \\
        -D WITH_X264=OFF \\
        -D WITH_OpenH264_DECODER=OFF \\
        -D WITH_SvtEnc=OFF \\
        -D WITH_RAV1E=OFF \\
        -D WITH_DAV1D=OFF \\
        -D WITH_LIBDE265=OFF \\
        -D WITH_FFMPEG_DECODER=ON \\
        -D FFMPEG_ROOT=$USED_PREFIX \\
        -D WITH_LIBSHARPYUV=OFF \\
        -D CMAKE_DISABLE_FIND_PACKAGE_TIFF=TRUE \\
        -D CMAKE_DISABLE_FIND_PACKAGE_JPEG=TRUE \\
        -D CMAKE_DISABLE_FIND_PACKAGE_PNG=TRUE \\
        -D WITH_EXAMPLES=OFF
    cmake --build . --config MinSizeRel
    cmake --install . --config MinSizeRel
""")

stage('openal-soft', """
    git clone https://github.com/telegramdesktop/openal-soft.git
    cd openal-soft
win:
    git checkout 40c0c98fe8
    cmake -B build . ^
        -D LIBTYPE:STRING=STATIC ^
        -D FORCE_STATIC_VCRT=ON ^
        -D ALSOFT_UTILS=OFF ^
        -D ALSOFT_EXAMPLES=OFF ^
        -D ALSOFT_TESTS=OFF
    cmake --build build --config Debug
release:
    cmake --build build --config RelWithDebInfo
mac:
    git checkout 650b967eb5
    CFLAGS=$UNGUARDED CPPFLAGS=$UNGUARDED CXXFLAGS=$UNGUARDED cmake -B build . \\
        -D CMAKE_BUILD_TYPE=RelWithDebInfo \\
        -D CMAKE_INSTALL_PREFIX:PATH=$USED_PREFIX \\
        -D ALSOFT_EXAMPLES=OFF \\
        -D ALSOFT_UTILS=OFF \\
        -D ALSOFT_TESTS=OFF \\
        -D LIBTYPE:STRING=STATIC \\
        -D CMAKE_OSX_ARCHITECTURES="x86_64;arm64"
    cmake --build build
    cmake --install build
""")

if 'build-stackwalk' in options:
    stage('stackwalk', """
mac:
    git clone https://chromium.googlesource.com/breakpad/breakpad stackwalk
    cd stackwalk
    git checkout dfcb7b6799
depends:patches/breakpad.diff
    git apply ../patches/breakpad.diff
    git clone -b release-1.11.0 https://github.com/google/googletest src/testing
    git clone https://chromium.googlesource.com/linux-syscall-support src/third_party/lss
    cd src/third_party/lss
    git checkout e1e7b0ad8e
    cd ../../build
    PYTHONPATH=$THIRDPARTY_DIR/gyp python3 gyp_breakpad
    cd ../processor
    xcodebuild -project processor.xcodeproj -target minidump_stackwalk -configuration Release MACOSX_DEPLOYMENT_TARGET=$MACOSX_DEPLOYMENT_TARGET build
""")

macBreakpadBuild = """
mac:
    cd src/client/mac
    xcodebuild -project Breakpad.xcodeproj -target Breakpad -configuration Debug MACOSX_DEPLOYMENT_TARGET=$MACOSX_DEPLOYMENT_TARGET build
release:
    xcodebuild -project Breakpad.xcodeproj -target Breakpad -configuration Release MACOSX_DEPLOYMENT_TARGET=$MACOSX_DEPLOYMENT_TARGET build
    cd ../../tools/mac/dump_syms
    xcodebuild -project dump_syms.xcodeproj -target dump_syms -configuration Release MACOSX_DEPLOYMENT_TARGET=$MACOSX_DEPLOYMENT_TARGET build
"""
if mac and macRelease:
    macBreakpadBuild = """
version: """ + computeFileHash(os.path.join(scriptPath, 'breakpad/CMakeLists.txt')) + """
mac:
    cmake -S "$PREPARE_DIR/breakpad" -B out -G "Ninja Multi-Config" \\
        -DBREAKPAD_SOURCE_DIR="$PWD" \\
        -DCMAKE_INSTALL_PREFIX="$PWD" \\
        -DCMAKE_OSX_ARCHITECTURES="x86_64;arm64"
    cmake --build out --config Debug --parallel
    cmake --install out --config Debug
release:
    cmake --build out --config Release --parallel
    cmake --install out --config Release
"""

stage('breakpad', """
    git clone https://chromium.googlesource.com/breakpad/breakpad
    cd breakpad
    git checkout dfcb7b6799
depends:patches/breakpad.diff
    git apply ../patches/breakpad.diff
    git clone -b release-1.11.0 https://github.com/google/googletest src/testing
win:
    SET "PYTHONUTF8=1"
    SET "FolderPostfix="
    SET "ToolsetProp="
win64:
    SET "FolderPostfix=_x64"
winarm:
    SET "FolderPostfix=_ARM64"
    SET "ToolsetProp=/property:PlatformToolset=v145"
win:
depends:python/Scripts/activate.bat
    %THIRDPARTY_DIR%\\python\\Scripts\\activate.bat
    cd src\\client\\windows
    gyp --no-circular-check breakpad_client.gyp --format=ninja
    cd ..\\..
    ninja -C out/Debug%FolderPostfix% common crash_generation_client exception_handler
release:
    ninja -C out/Release%FolderPostfix% common crash_generation_client exception_handler
    cd tools\\windows\\dump_syms
    gyp dump_syms.gyp --format=msvs
    # dump_syms requires ATL; not used by Telegram.
    if not "%SKIP_DUMPSYMS%"=="1" msbuild -m dump_syms.vcxproj /property:Configuration=Release /property:Platform="x64" %ToolsetProp%
win:
    deactivate
mac:
    git clone https://chromium.googlesource.com/linux-syscall-support src/third_party/lss
    cd src/third_party/lss
    git checkout e1e7b0ad8e
    cd ../../..
""" + macBreakpadBuild)

stage('crashpad', """
mac:
    git clone https://github.com/desktop-app/crashpad.git
    cd crashpad
    git checkout 3279fae3f0
    git submodule init
    git submodule update third_party/mini_chromium
    ZLIB_PATH=$USED_PREFIX/include
    ZLIB_LIB=$USED_PREFIX/lib/libz.a
    mkdir out
    cd out
    mkdir Debug.x86_64
    cd Debug.x86_64
    cmake \
        -DCMAKE_BUILD_TYPE=Debug \
        -DCMAKE_OSX_ARCHITECTURES=x86_64 \
        -DCRASHPAD_SPECIAL_TARGET=$SPECIAL_TARGET \
        -DCRASHPAD_ZLIB_INCLUDE_PATH=$ZLIB_PATH \
        -DCRASHPAD_ZLIB_LIB_PATH=$ZLIB_LIB ../..
    cmake --build .
    cd ..
    mkdir Debug.arm64
    cd Debug.arm64
    cmake \
        -DCMAKE_BUILD_TYPE=Debug \
        -DCMAKE_OSX_ARCHITECTURES=arm64 \
        -DCRASHPAD_SPECIAL_TARGET=$SPECIAL_TARGET \
        -DCRASHPAD_ZLIB_INCLUDE_PATH=$ZLIB_PATH \
        -DCRASHPAD_ZLIB_LIB_PATH=$ZLIB_LIB ../..
    cmake --build .
    cd ..
    mkdir Debug
    lipo -create Debug.arm64/crashpad_handler Debug.x86_64/crashpad_handler -output Debug/crashpad_handler
    lipo -create Debug.arm64/libcrashpad_client.a Debug.x86_64/libcrashpad_client.a -output Debug/libcrashpad_client.a
release:
    mkdir Release.x86_64
    cd Release.x86_64
    cmake \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_OSX_ARCHITECTURES=x86_64 \
        -DCRASHPAD_SPECIAL_TARGET=$SPECIAL_TARGET \
        -DCRASHPAD_ZLIB_INCLUDE_PATH=$ZLIB_PATH \
        -DCRASHPAD_ZLIB_LIB_PATH=$ZLIB_LIB ../..
    cmake --build .
    cd ..
    mkdir Release.arm64
    cd Release.arm64
    cmake \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_OSX_ARCHITECTURES=arm64 \
        -DCRASHPAD_SPECIAL_TARGET=$SPECIAL_TARGET \
        -DCRASHPAD_ZLIB_INCLUDE_PATH=$ZLIB_PATH \
        -DCRASHPAD_ZLIB_LIB_PATH=$ZLIB_LIB ../..
    cmake --build .
    cd ..
    mkdir Release
    lipo -create Release.arm64/crashpad_handler Release.x86_64/crashpad_handler -output Release/crashpad_handler
    lipo -create Release.arm64/libcrashpad_client.a Release.x86_64/libcrashpad_client.a -output Release/libcrashpad_client.a
""")

if win:
    # Windows 7 and 8 support for qtbase, and the ANGLE backend Qt 6 dropped.
    stage('qt6_windows7', """
win32_win64:
    git clone https://github.com/desktop-app/qt6_windows7_patches.git qt6_windows7
    cd qt6_windows7
    git checkout 1cfa76d15e6c5851b8caab8b643e73a9b21beac6
""")

if win:
    stage('tg_angle', """
win32_win64:
    git clone https://github.com/desktop-app/tg_angle.git
    cd tg_angle
    git checkout efb528a712b4e0575f43c7cc5cdb21643b6da10b
    cmake -B out ^
        -DTG_ANGLE_SPECIAL_TARGET=%SPECIAL_TARGET% ^
        -DTG_ANGLE_ZLIB_INCLUDE_PATH=%LIBS_DIR%/zlib
    cmake --build out --config Debug
release:
    cmake --build out --config Release
""")

qtAngleCmake = os.path.realpath(os.path.join(
    scriptPath, '../../../cmake/external/angle/qt.cmake')).replace('\\', '/')
# checkouts share Libraries, so the cache key gets the content, not the path
modifiedEnv['QT_ANGLE_CMAKE'] = qtAngleCmake
branch = 'v$QT' + ('-lts-lgpl' if qt.startswith('6.2.') else '')
stage('qt_' + qt, """
    git clone -b """ + branch + """ https://github.com/qt/qt5.git qt_$QT
    cd qt_$QT
    git submodule update --init --recursive --progress qtbase qtimageformats qtshadertools qtsvg
depends:patches/qtbase_""" + qt + """/*.patch
depends:patches/qtsvg_""" + qt + """/*.patch
win32_win64:
depends:qt6_windows7/*.patch
mac:
depends:patches/qt6_highsierra/*.patch
version:""" + computeFileHash(qtAngleCmake) + """
mac:
    if [ -d "../patches/qt6_highsierra" ]; then
        find "$PWD/../patches/qt6_highsierra" -maxdepth 1 -name "*.patch" -print0 | sort -z | xargs -0 git -C qtbase apply -v
    fi
    find $PWD/../patches/qtbase_$QT -type f -print0 | sort -z | xargs -0 git -C qtbase apply -v
    find $PWD/../patches/qtsvg_$QT -type f -print0 | sort -z | xargs -0 git -C qtsvg apply -v
    sed -i.bak 's/tqtc-//' {qtimageformats,qtsvg}/dependencies.yaml

    CONFIGURATIONS=-debug
    ASSERTS=
release:
    CONFIGURATIONS=-debug-and-release
mac_asserts:
    ASSERTS=-force-asserts
mac:
    ./configure -prefix "$USED_PREFIX/Qt-$QT" \
        $CONFIGURATIONS \
        $ASSERTS \
        -force-debug-info \
        -opensource \
        -confirm-license \
        -static \
        -no-framework \
        -opengl desktop \
        -no-openssl \
        -securetransport \
        -system-webp \
        -I "$USED_PREFIX/include" \
        -no-feature-futimens \
        -no-feature-brotli \
        -no-feature-cxx17_filesystem \
        -platform macx-clang -- \
        -DCMAKE_OSX_ARCHITECTURES="x86_64;arm64" \
        -DCMAKE_OSX_SYSROOT="$SDKROOT" \
        -DCMAKE_OSX_DEPLOYMENT_TARGET="$MACOSX_DEPLOYMENT_TARGET" \
        -DCMAKE_PREFIX_PATH="$USED_PREFIX" \
        -DQT_NO_HANDLE_APPLE_SINGLE_ARCH_CROSS_COMPILING=ON \
        -DQT_SYNC_HEADERS_AT_CONFIGURE_TIME=ON

    cmake --build .
    cmake --install .
win:
    cd qtbase
    setlocal enabledelayedexpansion
win32_win64:
    for /f "delims=" %%i in ('dir /b /a-d /on ..\\..\\qt6_windows7\\*.patch') do (
        git apply "..\\..\\qt6_windows7\\%%i" --ignore-whitespace -v
        if errorlevel 1 (
            echo ERROR: Applying patch %%~nxi failed!
            exit /b 1
        )
    )
win:
    for /f "delims=" %%i in ('dir /b /a-d /on ..\\..\\patches\\qtbase_%QT%\\*.patch') do (
        git apply "..\\..\\patches\\qtbase_%QT%\\%%i" --ignore-whitespace -v
        if errorlevel 1 (
            echo ERROR: Applying patch %%~nxi failed!
            exit /b 1
        )
    )
    cd ..\\qtsvg
    for /f "delims=" %%i in ('dir /b /a-d /on ..\\..\\patches\\qtsvg_%QT%\\*.patch') do (
        git apply "..\\..\\patches\\qtsvg_%QT%\\%%i" --ignore-whitespace -v
        if errorlevel 1 (
            echo ERROR: Applying patch %%~nxi failed!
            exit /b 1
        )
    )
    cd ..

    SET CONFIGURATIONS=-debug
    SET ASSERTS=
release:
    SET CONFIGURATIONS=-debug-and-release
win_asserts:
    SET ASSERTS=-force-asserts
win:
    """ + removeDir('"%LIBS_DIR%\\Qt' + qt + '"') + """
    SET MOZJPEG_DIR=%LIBS_DIR%\\mozjpeg
    SET ZLIB_LIBS_DIR=%LIBS_DIR%\\zlib
    SET WEBP_DIR=%LIBS_DIR%\\libwebp
    SET LCMS2_DIR=%LIBS_DIR%\\liblcms2
    configure -prefix "%LIBS_DIR%\\Qt-%QT%" ^
        %CONFIGURATIONS% ^
        %ASSERTS% ^
        -force-debug-info ^
        -opensource ^
        -confirm-license ^
        -static ^
        -static-runtime ^
        -feature-c++20 ^
        -no-openssl ^
        -system-webp ^
        -system-zlib ^
        -system-libjpeg ^
win32_win64:
    # ANGLE is restored by qt6_windows7 series, tracing pulls Windows 10 ETW.
        -trace no ^
        -feature-egl ^
win32:
    # qioring_win.cpp static_asserts on 64-bit pointers, so no IoRing on x86.
        -no-feature-windows-ioring ^
win:
        -platform win32-msvc ^
        -D ZLIB_WINAPI ^
        -- ^
win32_win64:
        -D CMAKE_PROJECT_QtBase_INCLUDE:FILEPATH="%QT_ANGLE_CMAKE%" ^
        -D DESKTOP_APP_ANGLE_DIR:PATH="%LIBS_DIR%\\tg_angle" ^
win:
        -D JPEG_FOUND=1 ^
        -D JPEG_INCLUDE_DIR="%MOZJPEG_DIR%" ^
        -D JPEG_LIBRARY_DEBUG="%MOZJPEG_DIR%\\Debug\\jpeg-static.lib" ^
        -D JPEG_LIBRARY_RELEASE="%MOZJPEG_DIR%\\Release\\jpeg-static.lib" ^
        -D ZLIB_FOUND=1 ^
        -D ZLIB_INCLUDE_DIR="%ZLIB_LIBS_DIR%" ^
        -D ZLIB_LIBRARY_DEBUG="%ZLIB_LIBS_DIR%\\Debug\\libzsd.lib" ^
        -D ZLIB_LIBRARY_RELEASE="%ZLIB_LIBS_DIR%\\Release\\libzs.lib" ^
        -D WebP_INCLUDE_DIR="%WEBP_DIR%\\src" ^
        -D WebP_demux_INCLUDE_DIR="%WEBP_DIR%\\src" ^
        -D WebP_mux_INCLUDE_DIR="%WEBP_DIR%\\src" ^
        -D WebP_LIBRARY="%WEBP_DIR%\\out\\release-static\\$X8664\\lib\\webp.lib" ^
        -D WebP_demux_LIBRARY="%WEBP_DIR%\\out\\release-static\\$X8664\\lib\\webpdemux.lib" ^
        -D WebP_mux_LIBRARY="%WEBP_DIR%\\out\\release-static\\$X8664\\lib\\webpmux.lib" ^
        -D LCMS2_FOUND=1 ^
        -D LCMS2_INCLUDE_DIR="%LCMS2_DIR%\\include" ^
        -D LCMS2_LIBRARIES="%LCMS2_DIR%\\out\\Release\\src\\liblcms2.a"

    cmake --build . --config Debug
    cmake --install . --config Debug
    cmake --build .
    cmake --install .
""")

stage('tg_owt', """
    git clone https://github.com/desktop-app/tg_owt.git
    cd tg_owt
    git checkout b0f60203a4348eb4062346a18276170a499f9234
    git submodule update --init --recursive
depends:cache_keys/opus
win:
    SET MOZJPEG_PATH=$LIBS_DIR/mozjpeg
    SET OPUS_PATH=$USED_PREFIX/include/opus
    SET OPENSSL_PATH=$LIBS_DIR/openssl3/include
    SET LIBVPX_PATH=$USED_PREFIX/include
    SET OPENH264_PATH=$USED_PREFIX/include
    SET FFMPEG_PATH=$LIBS_DIR/ffmpeg
    SET DAV1D_PATH=$USED_PREFIX/include
    cmake -B out \
        -DCMAKE_MSVC_RUNTIME_LIBRARY="MultiThreaded$<$<CONFIG:Debug>:Debug>" \
        -DTG_OWT_BUILD_AUDIO_BACKENDS=OFF \
        -DTG_OWT_SPECIAL_TARGET=$SPECIAL_TARGET \
        -DTG_OWT_LIBJPEG_INCLUDE_PATH=$MOZJPEG_PATH \
        -DTG_OWT_OPENSSL_INCLUDE_PATH=$OPENSSL_PATH \
        -DTG_OWT_OPUS_INCLUDE_PATH=$OPUS_PATH \
        -DTG_OWT_LIBVPX_INCLUDE_PATH=$LIBVPX_PATH \
        -DTG_OWT_OPENH264_INCLUDE_PATH=$OPENH264_PATH \
        -DTG_OWT_FFMPEG_INCLUDE_PATH=$FFMPEG_PATH \
        -DTG_OWT_DAV1D_INCLUDE_PATH=$DAV1D_PATH
    cmake --build out --config Debug
release:
    cmake --build out --config Release
mac:
    MOZJPEG_PATH=$USED_PREFIX/include
    OPUS_PATH=$USED_PREFIX/include/opus
    LIBVPX_PATH=$USED_PREFIX/include
    OPENH264_PATH=$USED_PREFIX/include
    FFMPEG_PATH=$USED_PREFIX/include
    DAV1D_PATH=$USED_PREFIX/include
    mkdir out
    cd out
    mkdir Debug.x86_64
    cd Debug.x86_64
    cmake \
        -DCMAKE_BUILD_TYPE=Debug \
        -DCMAKE_OSX_ARCHITECTURES=x86_64 \
        -DTG_OWT_BUILD_AUDIO_BACKENDS=OFF \
        -DTG_OWT_SPECIAL_TARGET=$SPECIAL_TARGET \
        -DTG_OWT_LIBJPEG_INCLUDE_PATH=$MOZJPEG_PATH \
        -DTG_OWT_OPENSSL_INCLUDE_PATH=$LIBS_DIR/openssl3/include \
        -DTG_OWT_OPUS_INCLUDE_PATH=$OPUS_PATH \
        -DTG_OWT_LIBVPX_INCLUDE_PATH=$LIBVPX_PATH \
        -DTG_OWT_OPENH264_INCLUDE_PATH=$OPENH264_PATH \
        -DTG_OWT_FFMPEG_INCLUDE_PATH=$FFMPEG_PATH \
        -DTG_OWT_DAV1D_INCLUDE_PATH=$DAV1D_PATH ../..
    cmake --build .
    cd ..
    mkdir Debug.arm64
    cd Debug.arm64
    cmake \
        -DCMAKE_BUILD_TYPE=Debug \
        -DCMAKE_OSX_ARCHITECTURES=arm64 \
        -DTG_OWT_BUILD_AUDIO_BACKENDS=OFF \
        -DTG_OWT_SPECIAL_TARGET=$SPECIAL_TARGET \
        -DTG_OWT_LIBJPEG_INCLUDE_PATH=$MOZJPEG_PATH \
        -DTG_OWT_OPENSSL_INCLUDE_PATH=$LIBS_DIR/openssl3/include \
        -DTG_OWT_OPUS_INCLUDE_PATH=$OPUS_PATH \
        -DTG_OWT_LIBVPX_INCLUDE_PATH=$LIBVPX_PATH \
        -DTG_OWT_OPENH264_INCLUDE_PATH=$OPENH264_PATH \
        -DTG_OWT_FFMPEG_INCLUDE_PATH=$FFMPEG_PATH \
        -DTG_OWT_DAV1D_INCLUDE_PATH=$DAV1D_PATH ../..
    cmake --build .
    cd ..
    mkdir Debug
    lipo -create Debug.arm64/libtg_owt.a Debug.x86_64/libtg_owt.a -output Debug/libtg_owt.a
release:
    mkdir Release.x86_64
    cd Release.x86_64
    cmake \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_OSX_ARCHITECTURES=x86_64 \
        -DTG_OWT_SPECIAL_TARGET=$SPECIAL_TARGET \
        -DTG_OWT_LIBJPEG_INCLUDE_PATH=$MOZJPEG_PATH \
        -DTG_OWT_OPENSSL_INCLUDE_PATH=$LIBS_DIR/openssl3/include \
        -DTG_OWT_OPUS_INCLUDE_PATH=$OPUS_PATH \
        -DTG_OWT_LIBVPX_INCLUDE_PATH=$LIBVPX_PATH \
        -DTG_OWT_OPENH264_INCLUDE_PATH=$OPENH264_PATH \
        -DTG_OWT_FFMPEG_INCLUDE_PATH=$FFMPEG_PATH \
        -DTG_OWT_DAV1D_INCLUDE_PATH=$DAV1D_PATH ../..
    cmake --build .
    cd ..
    mkdir Release.arm64
    cd Release.arm64
    cmake \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_OSX_ARCHITECTURES=arm64 \
        -DTG_OWT_SPECIAL_TARGET=$SPECIAL_TARGET \
        -DTG_OWT_LIBJPEG_INCLUDE_PATH=$MOZJPEG_PATH \
        -DTG_OWT_OPENSSL_INCLUDE_PATH=$LIBS_DIR/openssl3/include \
        -DTG_OWT_OPUS_INCLUDE_PATH=$OPUS_PATH \
        -DTG_OWT_LIBVPX_INCLUDE_PATH=$LIBVPX_PATH \
        -DTG_OWT_OPENH264_INCLUDE_PATH=$OPENH264_PATH \
        -DTG_OWT_FFMPEG_INCLUDE_PATH=$FFMPEG_PATH \
        -DTG_OWT_DAV1D_INCLUDE_PATH=$DAV1D_PATH ../..
    cmake --build .
    cd ..
    mkdir Release
    lipo -create Release.arm64/libtg_owt.a Release.x86_64/libtg_owt.a -output Release/libtg_owt.a
""")

stage('tde2e', """
    git clone https://github.com/tdlib/td.git tde2e
    cd tde2e
    git checkout 51743df
win:
    SET OPENSSL_DIR=%LIBS_DIR%\\openssl3
    SET OPENSSL_LIBS_DIR=%OPENSSL_DIR%\\out
    SET ZLIB_LIBS_DIR=%LIBS_DIR%\\zlib
    %THIRDPARTY_DIR%\\msys64\\usr\\bin\\sed -i "s/STREQUAL/MATCHES/" td/generate/CMakeLists.txt
    mkdir out
    cd out
    mkdir Debug
    cd Debug
    cmake ^
        -DOPENSSL_FOUND=1 ^
        -DOPENSSL_INCLUDE_DIR=%OPENSSL_DIR%\\include ^
        -DOPENSSL_CRYPTO_LIBRARY="%OPENSSL_LIBS_DIR%.dbg\\libcrypto.lib" ^
        -DZLIB_FOUND=1 ^
        -DZLIB_INCLUDE_DIR=%ZLIB_LIBS_DIR% ^
        -DZLIB_LIBRARIES="%ZLIB_LIBS_DIR%\\Debug\\libzsd.lib" ^
        -DCMAKE_CONFIGURATION_TYPES=Debug ^
        -DCMAKE_MSVC_RUNTIME_LIBRARY="MultiThreaded$<$<CONFIG:Debug>:Debug>" ^
        -DCMAKE_POLICY_DEFAULT_CMP0091=NEW ^
        -DCMAKE_C_FLAGS="/DZLIB_WINAPI" ^
        -DCMAKE_CXX_FLAGS="/DZLIB_WINAPI" ^
        -DCMAKE_EXE_LINKER_FLAGS="/SAFESEH:NO Ws2_32.lib Gdi32.lib Advapi32.lib Crypt32.lib User32.lib %OPENSSL_LIBS_DIR%.dbg\\libssl.lib" ^
        -DCMAKE_SHARED_LINKER_FLAGS="/SAFESEH:NO Ws2_32.lib Gdi32.lib Advapi32.lib Crypt32.lib User32.lib %OPENSSL_LIBS_DIR%.dbg\\libssl.lib" ^
        -DTD_ENABLE_MULTI_PROCESSOR_COMPILATION=ON ^
        -DTD_E2E_ONLY=ON ^
        ../..
    cmake --build . --config Debug
release:
    cd ..
    mkdir Release
    cd Release
    cmake ^
        -DOPENSSL_FOUND=1 ^
        -DOPENSSL_INCLUDE_DIR=%OPENSSL_DIR%\\include ^
        -DOPENSSL_CRYPTO_LIBRARY="%OPENSSL_LIBS_DIR%\\libcrypto.lib" ^
        -DZLIB_FOUND=1 ^
        -DZLIB_INCLUDE_DIR=%ZLIB_LIBS_DIR% ^
        -DZLIB_LIBRARIES="%ZLIB_LIBS_DIR%\\Release\\libzs.lib" ^
        -DCMAKE_CONFIGURATION_TYPES=Release ^
        -DCMAKE_MSVC_RUNTIME_LIBRARY="MultiThreaded$<$<CONFIG:Debug>:Debug>" ^
        -DCMAKE_POLICY_DEFAULT_CMP0091=NEW ^
        -DCMAKE_C_FLAGS="/DZLIB_WINAPI" ^
        -DCMAKE_CXX_FLAGS="/DZLIB_WINAPI" ^
        -DCMAKE_EXE_LINKER_FLAGS="/SAFESEH:NO Ws2_32.lib Gdi32.lib Advapi32.lib Crypt32.lib User32.lib %OPENSSL_LIBS_DIR%\\libssl.lib" ^
        -DCMAKE_SHARED_LINKER_FLAGS="/SAFESEH:NO Ws2_32.lib Gdi32.lib Advapi32.lib Crypt32.lib User32.lib %OPENSSL_LIBS_DIR%\\libssl.lib" ^
        -DTD_ENABLE_MULTI_PROCESSOR_COMPILATION=ON ^
        -DTD_E2E_ONLY=ON ^
        ../..
    cmake --build . --config Release
mac:
    buildTd() {
        BUILD_CONFIG=$1
        mkdir -p out/$BUILD_CONFIG
        cd out/$BUILD_CONFIG
        cmake \
            -DCMAKE_BUILD_TYPE=$BUILD_CONFIG \
            -DCMAKE_OSX_ARCHITECTURES="x86_64;arm64" \
            -DOPENSSL_FOUND=1 \
            -DOPENSSL_INCLUDE_DIR=$LIBS_DIR/openssl3/include \
            -DOPENSSL_SSL_LIBRARY=$LIBS_DIR/openssl3/libssl.a \
            -DOPENSSL_CRYPTO_LIBRARY=$LIBS_DIR/openssl3/libcrypto.a \
            -DZLIB_FOUND=1 \
            -DZLIB_LIBRARIES=$USED_PREFIX/lib/libz.a \
            -DTD_E2E_ONLY=ON \
            ../..
        cmake --build .
        cd ../..
    }

    buildTd Debug
release:
    buildTd Release
""")

# Neither this stage nor wallet-engine below builds anything any more: they
# are the sources tdesktop_rust compiles. The CI prune used to strip both
# down to their headers while their stage keys stayed valid, leaving a cache
# that skips them and cannot rebuild tdesktop_rust. The version re-clones
# them once over such a cache. The revisions are named here because the
# umbrella stage has to see them, see there.
# Both fetch the pin into an empty tree: the Windows batch finds git in the
# current directory first, so no git may run inside an unpinned checkout.
tlottieRevision = '92df98dc209bc39b1e567ec74a8c86a0af5239de'
walletEngineRevision = 'e59e0d89d7ee90c388bf36e3334c5b276f396697'
stage('tlottie', """
version: 4
    git init tlottie
    cd tlottie
    git remote add origin https://github.com/dkaraush/tlottie.git
    git fetch --depth=1 origin """ + tlottieRevision + """
    git checkout FETCH_HEAD
""")

stage('wallet-engine', """
version: 4
depends:patches/wallet-engine.patch
win:
    SET "GIT_LFS_SKIP_SMUDGE=1"
mac:
    export GIT_LFS_SKIP_SMUDGE=1
win_mac:
    git init wallet-engine
    cd wallet-engine
    git remote add origin https://github.com/i582/wallet-engine.git
    git fetch --depth=1 origin """ + walletEngineRevision + """
    git checkout FETCH_HEAD
    git apply ../patches/wallet-engine.patch
""")

# Re-fetch both crates once because the old CI prune stripped their sources.
tinyasrRevision = 'bd8e59900de75a18ce1dc0041d6afb703a53c117'
tinylidRevision = 'dc720ee2289ff0cbf5959a888294be1b928ac072'
stage('tinyasr', """
version: 2
    git init tinyasr
    cd tinyasr
    git remote add origin https://github.com/dkaraush/tinyasr.git
    git sparse-checkout set --cone include src
    git fetch --depth=1 --filter=blob:none origin """ + tinyasrRevision + """
    git checkout FETCH_HEAD
""")

stage('tinylid', """
version: 2
    git init tinylid
    cd tinylid
    git remote add origin https://github.com/dkaraush/tinylid.git
    git fetch --depth=1 origin """ + tinylidRevision + """
    git checkout FETCH_HEAD
""")

tmathRevision = '07d318749f99f6fb876d94191fb816595eb32eb3'
stage('tmath', """
    git init tmath
    cd tmath
    git remote add origin https://github.com/desktop-app/tmath.git
    git fetch --depth=1 origin """ + tmathRevision + """
    git checkout FETCH_HEAD
""")

tmarkdownRevision = 'dd7cf4866be733acc1e22becc257143f4720c198'
stage('tmarkdown', """
    git init tmarkdown
    cd tmarkdown
    git remote add origin https://github.com/desktop-app/tmarkdown.git
    git fetch --depth=1 origin """ + tmarkdownRevision + """
    git checkout FETCH_HEAD
""")

# Every Rust library is built into one archive. A Rust staticlib carries its
# own copy of the standard library, so building them separately defines the
# runtime symbols that must stay global twice, which the linker refuses, and
# duplicates the rest of std in the binary. The umbrella crate is generated
# here rather than kept in a repository of its own: it is a dependency line
# and a re-export per library, and the pinned revisions stay visible in the
# stages above. The profile lives on the command line because a dependency's
# own [profile] is ignored by cargo; lto and panic cannot be set per package,
# so they are stated once, while opt-level keeps the level each library asked
# for. On macOS the proc macros stay unstripped: rustc's strip can misalign
# their string table, which macOS 27 refuses to load when built with SDK 27 or
# newer. The commands below never name the pinned revisions, they only point
# cargo at the checkouts, so nothing in this stage's key would change when one
# of them is repinned and a warm cache would keep the previous binding. The
# revisions ride in the version for that, and the counter in front of them
# flushes a cache whose generated source the CI prune had already deleted.
# The wallet-engine patch rewrites those sources, so it is a dependency here.
stage('tdesktop_rust', """
version: 3.""" + tlottieRevision + '.' + walletEngineRevision + '.' + tinyasrRevision + '.' + tinylidRevision + '.' + tmathRevision + '.' + tmarkdownRevision + """
depends:patches/wallet-engine.patch
depends:patches/tdesktop_rust/Cargo.toml
depends:patches/tdesktop_rust/Cargo.lock
win:
    SET "RUSTUP_HOME=%THIRDPARTY_DIR%\\rust\\rustup"
    SET "CARGO_HOME=%THIRDPARTY_DIR%\\rust\\cargo"
    SET RUSTUP_TOOLCHAIN=""" + rustToolchain + """
    SET "PATH=%CARGO_HOME%\\bin;%PATH%"
win32:
    SET "RUST_TARGET=i686-win7-windows-msvc"
    SET "RUST_BUILD_STD=-Z build-std=std,panic_abort"
    SET "RUSTC_BOOTSTRAP=1"
win64:
    SET "RUST_TARGET=x86_64-win7-windows-msvc"
    SET "RUST_BUILD_STD=-Z build-std=std,panic_abort"
    SET "RUSTC_BOOTSTRAP=1"
winarm:
    SET "RUST_TARGET=aarch64-pc-windows-msvc"
    SET "RUST_BUILD_STD="
win:
    cargo new --lib --vcs none tdesktop_rust
    cd tdesktop_rust
    echo pub use ::tlottie;> src\\lib.rs
    echo pub use ::wallet_engine;>> src\\lib.rs
    echo pub use ::tinyasr;>> src\\lib.rs
    echo pub use ::tinylid;>> src\\lib.rs
    echo pub use ::tmath_c;>> src\\lib.rs
    echo pub use ::tmarkdown_c;>> src\\lib.rs
    copy /Y ..\\patches\\tdesktop_rust\\Cargo.toml .
    copy /Y ..\\patches\\tdesktop_rust\\Cargo.lock .
    cargo rustc --locked --lib --release ^
        --crate-type staticlib --crate-type cdylib ^
        %RUST_BUILD_STD% ^
        --target %RUST_TARGET% ^
        --config "profile.release.opt-level='z'" ^
        --config "profile.release.lto='thin'" ^
        --config "profile.release.codegen-units=1" ^
        --config "profile.release.panic='unwind'" ^
        --config "profile.release.package.tlottie.opt-level=3" ^
        --config "profile.release.package.tinyasr.opt-level=3" ^
        --config "profile.release.package.tinylid.opt-level=3" ^
        --config "profile.release.package.tmath.opt-level=3" ^
        --config "profile.release.package.tmarkdown.opt-level=3" ^
        --config "target.%RUST_TARGET%.rustflags=['-C','target-feature=+crt-static']" ^
        -- --print native-static-libs
    mkdir out\\lib out\\include out\\include\\tlottie out\\include\\wallet_engine out\\include\\tinyasr out\\include\\tinylid out\\include\\tmath out\\include\\tmarkdown out\\src out\\src\\wallet_engine
    copy target\\%RUST_TARGET%\\release\\tdesktop_rust.lib out\\lib\\tdesktop_rust.lib
    copy ..\\tlottie\\include\\tlottie.h out\\include\\tlottie\\tlottie.h
    copy ..\\tinyasr\\include\\tinyasr.h out\\include\\tinyasr\\tinyasr.h
    copy ..\\tinylid\\include\\tinylid.h out\\include\\tinylid\\tinylid.h
    copy ..\\tmath\\include\\tmath.h out\\include\\tmath\\tmath.h
    xcopy /E /I /Y /Q ..\\tmath\\replay out\\include\\tmath
    copy ..\\tmarkdown\\include\\tmarkdown.h out\\include\\tmarkdown\\tmarkdown.h
    cargo run --manifest-path ..\\wallet-engine\\bindgen\\cpp\\bindgen\\Cargo.toml --locked -- ^
        --library --out-dir out\\include\\wallet_engine ^
        target\\%RUST_TARGET%\\release\\tdesktop_rust.dll
    move out\\include\\wallet_engine\\wallet_engine.cpp out\\src\\wallet_engine\\wallet_engine.cpp
mac:
    export RUSTUP_HOME=$THIRDPARTY_DIR/rust/rustup
    export CARGO_HOME=$THIRDPARTY_DIR/rust/cargo
    export RUSTUP_TOOLCHAIN=""" + rustToolchain + """
    export PATH=$CARGO_HOME/bin:$PATH
    cargo new --lib --vcs none tdesktop_rust
    cd tdesktop_rust
    printf 'pub use ::tlottie;\\npub use ::wallet_engine;\\npub use ::tinyasr;\\npub use ::tinylid;\\npub use ::tmath_c;\\npub use ::tmarkdown_c;\\n' > src/lib.rs
    cp ../patches/tdesktop_rust/Cargo.toml ../patches/tdesktop_rust/Cargo.lock .
    buildOneArch() {
        cargo rustc --locked --lib --release \\
            --crate-type staticlib --crate-type cdylib \\
            --target $1 \\
            --config "profile.release.opt-level='z'" \\
            --config "profile.release.lto='thin'" \\
            --config "profile.release.codegen-units=1" \\
            --config "profile.release.panic='unwind'" \\
            --config "profile.release.package.tlottie.opt-level=3" \\
            --config "profile.release.package.tinyasr.opt-level=3" \\
            --config "profile.release.package.tinylid.opt-level=3" \\
            --config "profile.release.package.tmath.opt-level=3" \\
            --config "profile.release.package.tmarkdown.opt-level=3" \\
            --config "profile.release.build-override.strip=false" \\
            -- --print native-static-libs
    }
    buildOneArch aarch64-apple-darwin
    buildOneArch x86_64-apple-darwin
    mkdir -p $USED_PREFIX/lib $USED_PREFIX/include/tlottie $USED_PREFIX/include/wallet_engine $USED_PREFIX/include/tinyasr $USED_PREFIX/include/tinylid $USED_PREFIX/include/tmath $USED_PREFIX/include/tmarkdown $USED_PREFIX/src/wallet_engine
    lipo -create target/aarch64-apple-darwin/release/libtdesktop_rust.a target/x86_64-apple-darwin/release/libtdesktop_rust.a -output $USED_PREFIX/lib/libtdesktop_rust.a
    cp ../tlottie/include/tlottie.h $USED_PREFIX/include/tlottie/tlottie.h
    cp ../tinyasr/include/tinyasr.h $USED_PREFIX/include/tinyasr/tinyasr.h
    cp ../tinylid/include/tinylid.h $USED_PREFIX/include/tinylid/tinylid.h
    cp ../tmath/include/tmath.h $USED_PREFIX/include/tmath/
    cp -R ../tmath/replay/. $USED_PREFIX/include/tmath/
    cp ../tmarkdown/include/tmarkdown.h $USED_PREFIX/include/tmarkdown/
    cargo run --manifest-path ../wallet-engine/bindgen/cpp/bindgen/Cargo.toml --locked -- \\
        --library --out-dir $USED_PREFIX/include/wallet_engine \\
        target/aarch64-apple-darwin/release/libtdesktop_rust.dylib
    mv $USED_PREFIX/include/wallet_engine/wallet_engine.cpp $USED_PREFIX/src/wallet_engine/wallet_engine.cpp
""")

if win:
    currentCodePage = subprocess.run('chcp', capture_output=True, shell=True, text=True, env=modifiedEnv).stdout.strip().split()[-1]
    subprocess.run('chcp 65001 > nul', shell=True, env=modifiedEnv)
    runStages()
    subprocess.run('chcp ' + currentCodePage + ' > nul', shell=True, env=modifiedEnv)
else:
    runStages()
