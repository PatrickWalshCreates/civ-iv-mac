# SPDX-License-Identifier: GPL-3.0-or-later
"""Builds the games on the player's Mac from their own GOG installer.

  build_game.py <resources> <installer .exe or .bin, or - to use the files already unpacked> <support folder>

<resources> holds bin/x86a64 (the translator), lib/libruntime.a (the Windows parts written for the Mac) and build.txt.
<support folder> gets Files/ (what the installer holds), Games/ (one app for each game) and, while it runs, Build/.
Progress goes to stdout as lines "P <percent> <text>", a failure as "E <text>" and "T <id>" once a game is ready.
Finished things replace older ones only at the very end, so a failed build never harms a working one.
"""
import hashlib, os, plistlib, re, shutil, struct, subprocess, sys, threading, time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

GAMES = [  # id, title, folder in Files, the program and its folder in that, D3DX
    ('civ4', 'Civilization IV', 'Civ4', '', 'Civilization4.exe', 'd3dx9_32.dll'),
    ('warlords', 'Civilization IV Warlords', 'Civ4', 'Warlords/', 'Civ4Warlords.exe', 'd3dx9_32.dll'),
    ('bts', 'Civilization IV Beyond the Sword', 'Civ4', 'Beyond the Sword/', 'Civ4BeyondSword.exe', 'd3dx9_33.dll'),
    ('colonization', 'Civilization IV Colonization', 'Civ4Colonization', '', 'Colonization.exe', 'd3dx9_33.dll'),
]
CORE = 0x10000000
LIBRARIES = [('binkw32.dll', 0x18000000), ('boost_python-vc71-mt-1_32.dll', 0x1a000000), ('zlib1.dll', 0x1b000000),
             ('python24.dll', 0x1e000000), ('msvcr71.dll', 0x7c340000), ('msvcp71.dll', 0x7c3a0000)]
CABS = {'d3dx9_31.dll': 'OCT2006_d3dx9_31_x86.cab', 'd3dx9_32.dll': 'DEC2006_d3dx9_32_x86.cab', 'd3dx9_33.dll': 'APR2007_d3dx9_33_x86.cab'}
UNPACKED = 4_700_000_000
FRAMEWORKS = ['AppKit', 'CoreText', 'CoreGraphics', 'QuartzCore', 'Metal', 'AudioToolbox', 'AVFoundation']


class Problem(Exception):
    """Something the player can act on; shown as it is."""


def say(percent, text):
    print('P', int(percent), text, flush=True)


running, stopping = set(), threading.Event()


def run(args, what, **options):
    if stopping.is_set():
        raise Problem(what)
    p = subprocess.Popen([str(a) for a in args], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, **options)
    running.add(p)
    text = p.communicate()[0].decode(errors='replace')
    running.discard(p)
    if p.returncode:
        print(text[-4000:], flush=True)
        raise Problem(what)
    return text


# ---------------------------------------------------------------- the installer
def find_archive(path):
    """The player may pick either of the installer's two files."""
    if not path.exists():
        raise Problem('That file can’t be found any more.')
    data = path if path.suffix.lower() == '.bin' else path.with_name(path.stem + '-1.bin')
    if not data.exists():
        raise Problem('The installer has a second file, “%s”. Put it in the same folder and try again.' % data.name)
    with data.open('rb') as f:
        if f.read(4) != b'Rar!':
            raise Problem('This isn’t GOG’s offline installer of Civilization IV: The Complete Edition, or the download is damaged.')
    return data


def unpack(data, files, base, span):
    """Everything the games need, into `files`."""
    if shutil.disk_usage(files.parent).free < UNPACKED + 3_000_000_000:
        raise Problem('Unpacking and building needs 8 GB of free disk space.')
    say(base, 'Unpacking the installer')
    skip = ['*/goggame*', '*.pdf', '*PitBoss.exe', '*/wx/*.dll', '*/wx/*.pyd', '*/CvGameCoreDLL/Boost*', '*/CvGameCoreDLL/Python24*', '*/dbghelp.dll']
    args = ['/usr/bin/bsdtar', '-xf', str(data), '-C', str(files), '--no-same-owner', '--no-same-permissions'] + [a for s in skip for a in ('--exclude', s)] + ['game', 'DirectXpackage']
    p = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    running.add(p)
    log = []
    reader = threading.Thread(target=lambda: log.extend(p.stdout))
    reader.start()
    free = shutil.disk_usage(files).free
    while p.poll() is None:
        time.sleep(0.5)
        say(base + span * min(0.99, max(0, free - shutil.disk_usage(files).free) / UNPACKED), 'Unpacking the installer')
    reader.join()
    running.discard(p)
    if p.returncode:
        print(b''.join(log[-20:]).decode(errors='replace'), flush=True)
        raise Problem('The installer’s second file is damaged or incomplete. Download it again from GOG.')
    game = files / 'game'
    for folder in ('Civ4', 'Civ4Colonization'):
        if not (game / folder).is_dir():
            raise Problem('This isn’t GOG’s offline installer of Civilization IV: The Complete Edition.')
    # Direct3D's helper libraries, from the DirectX package that comes with the games
    redist = next((files / 'DirectXpackage').glob('*redist.exe'), None)
    (game / 'DirectX').mkdir()
    for dll, cab in CABS.items():
        if not redist:
            raise Problem('The installer’s DirectX package is missing. Download the installer again from GOG.')
        run(['/usr/bin/bsdtar', '-xf', redist, '-C', files, cab], 'Reading the DirectX package failed.')
        run(['/usr/bin/bsdtar', '-xf', files / cab, '-C', game / 'DirectX', dll], 'Reading the DirectX package failed.')
    subprocess.run(['/bin/chmod', '-R', 'u+rwX', str(game)])
    return game


# ---------------------------------------------------------------- what makes up a game
ADDON = 0x19000000          # where a graphics add-on goes
left_out = set()            # mods' libraries and add-ons that can't be translated


def addon_of(folder):
    """A graphics add-on: a d3d9.dll next to the program, as Windows would find it. It works between the game and our Direct3D."""
    return next(iter(sorted(folder.glob('[Dd]3[Dd]9.[Dd][Ll][Ll]'))), None)


def addon_fits(path):
    d = path.read_bytes()
    at = int.from_bytes(d[60:64], 'little')
    if d[:2] != b'MZ' or d[at:at + 6] != b'PE\0\0\x4c\x01' or int.from_bytes(d[at + 80:at + 84], 'little') > 0x1000000:       # 32-bit, and room up to the next library
        raise Problem('“%s” is not a library for these games.' % path.name)


def modules_of(files, game):
    """[(name in imports, file relative to the game's folder, base)], the program first."""
    _, _, root, sub, exe, d3dx = game
    here = files / root
    found = [(exe, sub + exe, 0x400000), ('CvGameCoreDLL.dll', sub + 'Assets/CvGameCoreDLL.dll', CORE)]
    for dll in sorted((here / sub / 'Mods').glob('*/[Aa]ssets/[Cc][Vv][Gg][Aa][Mm][Ee][Cc][Oo][Rr][Ee][Dd][Ll][Ll].[Dd][Ll][Ll]')):
        if dll in left_out:
            continue
        found.append(('CvGameCoreDLL.dll', str(dll.relative_to(here)), CORE))
    found += [(n, sub + n, b) for n, b in LIBRARIES]
    found += [(d3dx, '../DirectX/' + d3dx, 0x1c000000), ('d3dx9_31.dll', '../DirectX/d3dx9_31.dll', 0x1c800000)]
    # Windows brings msxml3; Beyond the Sword comes with a copy, and so does Colonization, but one that needs far more of Windows
    found.append(('msxml3.dll', '../Civ4/Beyond the Sword/msxml3.dll' if root == 'Civ4Colonization' else 'Beyond the Sword/msxml3.dll', 0x1d000000))
    # what the games' Python loads when a mod's scripts ask for it; Beyond the Sword uses those of Warlords
    system = ('Warlords/' if sub else '') + 'Assets/Python/System/'
    found += [('_socket.pyd', system + '_socket.pyd', 0x1f000000), ('unicodedata.pyd', system + 'unicodedata.pyd', 0x1f100000)]
    addon = addon_of(here / sub)
    if addon and addon not in left_out:
        found.append(('d3d9.dll', sub + addon.name, ADDON))
    for _, file, _ in found:
        if not (here / file).is_file():
            raise Problem('“%s” is missing from the unpacked installer. Build again from the installer.' % Path(file).name)
    return found


def mod_marks(files, game):
    """What the launcher's Mods page compares with the Mods folder: each mod's own library, and whether it is in the game."""
    here = files / game[2]
    rows = [(here / f, True) for n, f, _ in modules_of(files, game) if n == 'CvGameCoreDLL.dll'][1:] + [(p, False) for p in left_out if (here / game[3] / 'Mods') in p.parents]
    return ''.join('%s\t%s\t%s\n' % (hashlib.sha256(p.read_bytes()).hexdigest(), 'yes' if fine else 'no', p.parent.parent.name) for p, fine in sorted(rows))


def addon_mark(files, game):
    """The same for the add-on: its fingerprint and whether it is in the game. The runtime loads only the file that was translated."""
    path = addon_of(files / game[2] / game[3])
    return '%s\t%s\n' % (hashlib.sha256(path.read_bytes()).hexdigest(), 'no' if path in left_out else 'yes') if path else ''


def table_source(files, game, names, header):
    root = files / game[2]
    rows = modules_of(files, game)
    seen = []
    for _, file, base in rows:
        if names[root / file, base] not in seen:
            seen.append(names[root / file, base])
    text = '#include "%s"\n' % header + ''.join('extern const u64 %s_table[];\n' % n for n in seen) + 'Module modules[] = {\n'
    quote = lambda s: s.replace('\\', '\\\\').replace('"', '\\"')
    text = 'const char game_folder[] = "%s", addon_hash[] = "%s";\n' % (game[2], addon_mark(files, game).split('\t')[0]) + text
    return text + ''.join('    {"%s", "%s", 0x%x, %s_table},\n' % (quote(n.lower()), quote(f), b, names[root / f, b]) for n, f, b in rows) + '    {0}\n};\n'


def translate_all(files, games, translator, out, jobs, progress):
    """Translates and assembles every module the games use, each file once. -> {(path, base): name}, {name: [objects]}"""
    names, by_content, work = {}, {}, []
    for game in games:
        for n, file, base in modules_of(files, game):
            path = files / game[2] / file
            if (path, base) in names:
                continue
            digest = hashlib.sha256(path.read_bytes()).hexdigest()
            name = by_content.get((digest, base))
            if not name:
                stem = re.sub(r'\W', '', Path(n).stem.split('-')[0].lower())
                name = by_content[digest, base] = 'm%s_%s' % (digest[:6], stem)
                work.append((path.stat().st_size, path, name, base))
            names[path, base] = name
    work.sort(reverse=True)
    total, done, lock, objects = sum(w[0] for w in work) * 2, [0], threading.Lock(), {}

    def step(n):
        with lock:
            done[0] += n
            progress(done[0] / total)

    def leave_out(name):
        left_out.update(p for (p, b), n in names.items() if n == name)     # the games themselves still work

    def assemble(source, size):
        run(['xcrun', 'clang', '-arch', 'arm64', '-mmacosx-version-min=15.0', '-c', source, '-o', str(source) + '.o'], 'Building the game failed.')
        source.unlink()
        step(size)
        return Path(str(source) + '.o')

    def translate(size, path, name, base):
        parts = min(16, max(1, size // 900_000))
        try:
            if base == ADDON:
                addon_fits(path)
            print(run([translator, path, name, hex(base), out / name, parts], 'Translating “%s” failed.' % path.name).strip(), flush=True)
        except Problem:
            if stopping.is_set() or 'Mods' not in path.parts and base != ADDON:
                raise
            leave_out(name)
            step(2 * size)
            return name, []
        step(size)
        made = sorted(out.glob(name + '_*.s'))
        return name, [assembling.submit(assemble, s, size / len(made)) for s in made]

    with ThreadPoolExecutor(jobs) as assembling, ThreadPoolExecutor(max(2, jobs // 2)) as translating:
        try:
            for task in [translating.submit(translate, *w) for w in work]:
                name, parts = task.result()
                objects[name] = parts
            extra = {names[p, b] for p, b in names if b == ADDON}
            for name, parts in objects.items():
                try:
                    objects[name] = [p.result() for p in parts]
                except Problem:
                    if name not in extra:
                        raise
                    leave_out(name)
        except BaseException:
            stopping.set()
            raise
    return names, objects


def link(files, game, names, objects, runtime, header, out, target):
    source = out / (game[0] + '_modules.c')
    source.write_text(table_source(files, game, names, header))
    mine = {names[files / game[2] / f, b] for _, f, b in modules_of(files, game)}
    clang = ['xcrun', 'clang', '-arch', 'arm64', '-mmacosx-version-min=15.0', '-O2']
    run(clang + [source, *(o for n in sorted(mine) for o in objects[n]), '-Wl,-force_load,' + str(runtime), '-lc++', *(a for f in FRAMEWORKS for a in ('-framework', f)),
                 '-Wl,-no_deduplicate', '-Wl,-x', '-o', target], 'Linking the game failed.')


# ---------------------------------------------------------------- apps
def make_icon(resources, build, id_, files):
    folder, large = build / (id_ + '.iconset'), build / (id_ + '.png')
    try:
        folder.mkdir()
        run([resources.parent / 'MacOS/CivIV', '--game-icon', id_, files, large], 'No icon.')
        for n in (16, 32, 128, 256, 512):
            run(['sips', '-z', n, n, large, '--out', folder / f'icon_{n}x{n}.png'], 'No icon.')
            run(['sips', '-z', 2 * n, 2 * n, large, '--out', folder / f'icon_{n}x{n}@2x.png'], 'No icon.')
        run(['iconutil', '-c', 'icns', folder, '-o', build / (id_ + '.icns')], 'No icon.')
        return build / (id_ + '.icns')
    except (Problem, OSError) as error:
        print('icon:', error, flush=True)
        return resources / 'AppIcon.icns'


def make_app(resources, build, files, game, names, objects):
    id_, title = game[:2]
    new = build / (id_ + '.app')
    contents = new / 'Contents'
    (contents / 'MacOS').mkdir(parents=True)
    (contents / 'Resources').mkdir()
    link(files, game, names, objects, resources / 'lib/libruntime.a', resources / 'lib/rt.h', build, contents / 'MacOS' / id_)
    (contents / 'Info.plist').write_bytes(plistlib.dumps({
        'CFBundleExecutable': id_, 'CFBundleName': title, 'CFBundleIdentifier': 'civ4mac.' + id_, 'CFBundlePackageType': 'APPL',
        'CFBundleShortVersionString': '1.0', 'CFBundleVersion': '1', 'CFBundleIconFile': 'AppIcon', 'LSMinimumSystemVersion': '15.0',
        'NSHighResolutionCapable': True, 'LSApplicationCategoryType': 'public.app-category.strategy-games', 'GameFolder': game[2],
        'NSLocalNetworkUsageDescription': 'To find and join games on your network.'}))
    shutil.copy(make_icon(resources, build, id_, files), contents / 'Resources/AppIcon.icns')
    shutil.copy(resources / 'build.txt', contents / 'Resources/build.txt')
    (contents / 'Resources/mods.txt').write_text(mod_marks(files, game), encoding='utf-8')
    (contents / 'Resources/addon.txt').write_text(addon_mark(files, game), encoding='utf-8')
    for f in ('LICENSE.txt', 'NOTICE.txt'):
        shutil.copy(resources / f, contents / 'Resources')
    run(['codesign', '--force', '--sign', '-', new], 'Signing the app failed.')
    return new


def replace(new, target, old):
    if target.exists():
        target.rename(old)
    try:
        new.rename(target)
    except OSError:
        if old.exists():
            old.rename(target)
        raise


def main(resources, installer, support):
    support.mkdir(parents=True, exist_ok=True)
    build, files, apps = support / 'Build', support / 'Files', support / 'Games'
    if build.exists():
        shutil.rmtree(build)
    build.mkdir()
    try:
        apps.mkdir(exist_ok=True)
        run(['xcrun', '-f', 'clang'], 'Apple’s Command Line Tools are not working.')
        start = 2
        if installer:
            data = find_archive(installer)
            (build / 'unpack').mkdir()
            source, start = unpack(data, build / 'unpack', 1, 54), 56
        else:
            source = files
            if not (files / 'DirectX').is_dir():
                raise Problem('The unpacked installer is missing. Choose the installer again.')
            for game in GAMES:              # mods that the player added stay where they are
                (files / game[2]).stat()
        say(start, 'Translating the games for Apple silicon')
        jobs = max(2, int(subprocess.run(['sysctl', '-n', 'hw.perflevel0.physicalcpu'], capture_output=True).stdout or 4))
        (build / 'gen').mkdir()
        names, objects = translate_all(source, GAMES, resources / 'bin/x86a64', build / 'gen', jobs,
                                       lambda part: say(start + (90 - start) * part, 'Translating the games for Apple silicon'))
        say(90, 'Putting the games together')
        with ThreadPoolExecutor(2) as pool:
            made = list(pool.map(lambda g: make_app(resources, build, source, g, names, objects), GAMES))
        bad = sorted({'“%s”' % p.parent.parent.name for p in left_out if 'Mods' in p.parts})
        notes = ['The mod library of %s can’t be translated, so it won’t load.' % ', '.join(bad)] if bad else []
        for game in GAMES:
            if addon_of(source / game[2] / game[3]) in left_out:
                notes.append('The graphics add-on for %s can’t be translated, so the game starts without it.' % game[1])
        if notes:
            print('N', *notes, 'Everything else is ready.', flush=True)
        say(97, 'Finishing')
        if installer:
            keep_additions(files, source)
            replace(source, files, build / 'OldFiles')
        for game, app in zip(GAMES, made):
            replace(app, apps / (game[1] + '.app'), build / (game[0] + '.old'))
            print('T', game[0], flush=True)
    finally:
        stopping.set()
        for p in list(running):
            p.kill()
        shutil.rmtree(build, ignore_errors=True)
    say(100, 'Ready to play')


def keep_additions(old, new):
    """Mods and maps the player put next to the games' own survive a new unpacking."""
    for _, _, root, sub, _, _ in GAMES:
        for kind in ('Mods', 'PublicMaps'):
            for item in (old / root / sub / kind).glob('*'):
                target = new / root / sub / kind / item.name
                if not target.exists():
                    target.parent.mkdir(parents=True, exist_ok=True)
                    item.rename(target)
        keep_addon(old / root / sub, new / root / sub)


def keep_addon(old, new):
    """The graphics add-on, with the list the launcher keeps of it (Launcher/Addon.swift). Without a list: everything the installer doesn't bring."""
    if not addon_of(old):
        return
    listed = old / '.addon/files.txt'
    if not listed.is_file():
        for item in old.iterdir():
            if not (new / item.name).exists() and item.name != '.DS_Store':
                item.rename(new / item.name)
        return
    (new / '.addon').mkdir(exist_ok=True)
    for name in ('files.txt', 'off'):
        if (old / '.addon' / name).is_file():
            (old / '.addon' / name).rename(new / '.addon' / name)
    for line in (new / '.addon/files.txt').read_text(encoding='utf-8').splitlines()[1:]:
        source, target = old / line, new / line
        if '..' in Path(line).parts or not source.is_file():
            continue
        if target.exists():
            kept = new / '.addon/originals' / line
            kept.parent.mkdir(parents=True, exist_ok=True)
            target.rename(kept)
        target.parent.mkdir(parents=True, exist_ok=True)
        source.rename(target)


if __name__ == '__main__':
    try:
        import signal
        signal.signal(signal.SIGTERM, lambda *_: sys.exit(1))
        main(Path(sys.argv[1]).resolve(), None if sys.argv[2] == '-' else Path(sys.argv[2]).resolve(), Path(sys.argv[3]).resolve())
    except Problem as problem:
        print('E', problem, flush=True)
        sys.exit(1)
    except Exception as error:
        import traceback
        traceback.print_exc(file=sys.stdout)
        print('E The build stopped unexpectedly:', error, flush=True)
        sys.exit(1)
