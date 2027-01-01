#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# End-to-end test of work/release: ./test.sh <GOG installer .exe>. Uses a throwaway home folder, opens windows briefly.
set -u
caffeinate -u -t 5 & caffeinate -d -w $$ &              # windows that nobody can see are not drawn
setup="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"; cd "$(dirname "$0")/.."
mkdir -p work/modules; T=$(cd "$(mktemp -d "$PWD/work/test.XXXXXX")" && pwd); mkdir "$T/home" "$T/volume" "$T/bad"
fail=0; check() { if eval "$2"; then echo "PASS: $1"; else echo "FAIL: $1"; fail=1; fi; }
swiftc -module-cache-path work/modules tests/window.swift -o "$T/window"
cp work/release/Civ-IV-Mac.dmg "$T/d.dmg"
hdiutil attach -quiet -nobrowse -readonly -mountpoint "$T/volume" "$T/d.dmg" || { echo 'cannot mount'; exit 1; }
A="$T/volume/Civ IV for Mac.app"; R="$A/Contents/Resources"; L="$A/Contents/MacOS/CivIV"
home="$T/home/Library/Application Support/Civ IV for Mac"; mkdir -p "$T/home/Library/Application Support"
run() { env HOME="$T/home" CFFIXED_USER_HOME="$T/home" CIV_TRACE_LAUNCHER=1 "$@" 2>>"$T/trace" & pid=$!; }
until_in() { for ((i = 0; i < $3 * 4; i++)); do grep -q "$2" "$1" 2>/dev/null && return 0; sleep .25; done; return 1; }
gone() { for ((i = 0; i < $2 * 4; i++)); do kill -0 "$1" 2>/dev/null || return 0; sleep .25; done; return 1; }
game_pid() { pgrep -f "$home/Games/.*/MacOS/$1"; }
builder() { /usr/bin/python3 -I -B "$R/build_game.py" "$R" "$T/bad/$1.exe" "$T/bad/$1" >"$T/bad/$1.log" 2>&1; }

# Bad installers first: they must be refused quickly and in words.
echo x >"$T/bad/lone.exe"; echo x >"$T/bad/noise.exe"; head -c 3000000 /dev/urandom >"$T/bad/noise-1.bin"
echo x >"$T/bad/short.exe"; head -c 90000000 "${setup%.exe}-1.bin" >"$T/bad/short-1.bin"
for b in lone noise short; do builder $b; done
check 'a missing second file is explained' 'grep -q "^E The installer has a second file" "$T/bad/lone.log"'
check 'another file is refused' 'grep -q "^E This isn" "$T/bad/noise.log"'
check 'a cut-off download is refused' 'grep -q "^E The installer’s second file is damaged" "$T/bad/short.log"'

: >"$T/trace"; SECONDS=0; run "$L" --build "$setup"
until_in "$T/trace" 'launcher\] ready' 400; took=$SECONDS
check "the four games are built from the installer in ${took}s" '[ $(ls -d "$home"/Games/*.app | wc -l) = 4 ] && for g in "$home"/Games/*.app; do codesign --verify "$g" || exit 1; done'
kill $pid; wait $pid 2>/dev/null
check 'everything is for Apple silicon' '! for f in "$home"/Games/*.app/Contents/MacOS/*; do lipo -archs "$f"; done | grep -v "^arm64$"'
check 'the games have their own icons' '! for g in "$home"/Games/*.app; do cmp -s "$g/Contents/Resources/AppIcon.icns" "$R/AppIcon.icns" && echo same; done | grep -q same'
check 'the build folder is gone' '[ ! -e "$home/Build" ]'

# As for a player, in full screen and with sound. Each game starts, the launcher closes, and frames appear.
for g in civ4 warlords bts colonization; do
  : >"$T/trace"; run env CIV_NOASK=1 CIV_STATS=1 "$L" --play $g
  until_in "$T/trace" 'launcher\] closed' 20; gone $pid 5; p=$(game_pid $g); log=$(ls "$home"/Saves/*/game.log | while read -r l; do lsof -p "$p" 2>/dev/null | grep -qF "$l" && echo "$l"; done)
  sleep 14; check "$g runs on after the launcher has closed" '[ -n "$p" ] && kill -0 $p && grep -q "^\[frames\]" "$log" && ! grep -q "^\[fatal\]" "$log"'
  check "$g shows its window" '"$T/window" $p shown'
  if [ $g != bts ]; then "$T/window" $p quit; gone $p 5; check "$g quits when asked" '! kill -0 $p 2>/dev/null && ! grep -q fatal "$home"/Saves/*/game.log'; fi
done

# A crash after the launcher has closed: the game turns into the launcher, whose trace is then in the game's log.
b=$(game_pid bts); log="$home/Saves/Civilization IV Beyond the Sword/game.log"
kill -SEGV $b; until_in "$log" 'launcher\] problem' 20
check 'a crash reopens the launcher' 'pgrep -f "$A/Contents/MacOS/.*--crashed" >/dev/null && [ -s "${log%/*}/last-crash.log" ]'
kill $(pgrep -f "$A/Contents/MacOS/.*--crashed")

# A scenario that is a mod, from the game's own menu: the game finds it and starts itself again with it.
printf '%s\n' 'wait 14000' 'key 27' 'wait 1500' 'key 27' 'wait 1500' 'key 27' 'wait 5000' 'key 27' 'wait 3000' 'click 640 398' 'wait 1500' 'click 640 490' 'wait 3000' 'click 259 263' 'wait 1000' 'click 1212 778' >"$T/drive"
run env CIV_WINDOW=1 CIV_SIZE=1280x800 CIV_DRIVE="$T/drive" "$home/Games/Civilization IV Beyond the Sword.app/Contents/MacOS/bts"   # not through the launcher, which has its own window size
for ((i = 0; i < 240; i++)); do pgrep -f "$home/Games/.*/MacOS/bts.*Charlemagne" >/dev/null && break; sleep .25; done; sleep 8
check "a scenario starts from the game's menu" '[ -n "$(pgrep -f "$home/Games/.*/MacOS/bts.*Charlemagne")" ] && ! grep -q "^\[fatal\]" "$log"'
kill $(game_pid bts); sleep 1

# Mods, through the launcher: a zip that names its game, one for Colonization (which has no Mods folder of its own), and one whose library is broken.
add() { : >"$T/trace"; run "$L" -game "$1" --add "$2"; until_in "$T/trace" "$3" 200; sleep 1; kill $pid; wait $pid 2>/dev/null; }
M="$home/Files/Civ4/Beyond the Sword/Mods"; Z="$T/zips"; mkdir -p "$Z/Beyond the Sword/Mods" "$Z/Broken/Assets" "$Z/New World/Assets/XML" "$Z/none"
cp -R "$M/The Road to War" "$Z/Beyond the Sword/Mods/My Mod"; echo nonsense >"$Z/Broken/Assets/CvGameCoreDLL.dll"; echo hello >"$Z/New World/Assets/XML/a.xml"; echo x >"$Z/none/readme.txt"
# With the first goes a graphics add-on, made for this, that also brings a program and a file in place of the game's; with the broken mod goes a broken add-on for Warlords.
B="$home/Files/Civ4/Beyond the Sword"; own=CvGameCoreDLL/CvCityAI.h; addon="$home/Games/Civilization IV Beyond the Sword.app/Contents/Resources/addon.txt"; cp "$B/$own" "$T/own"; exe=$(shasum "$B/Civ4BeyondSword.exe")
mkdir -p "$Z/Beyond the Sword/Look/Assets" "$Z/Beyond the Sword/$(dirname "$own")" "$Z/Broken things/Warlords" "$Z/wide"; echo look >"$Z/Beyond the Sword/Look/Assets/a.txt"; echo other >"$Z/Beyond the Sword/$own"; echo no >"$Z/Beyond the Sword/Civ4BeyondSword.exe"
maker() { /usr/bin/python3 -I tests/addon.py "$@"; }; maker "$Z/Beyond the Sword/d3d9.dll"; maker "$Z/Broken things/Warlords/d3d9.dll" junk; maker "$Z/wide/d3d9.dll" 64; mv "$Z/Broken" "$Z/Broken things/"
(cd "$Z" && for z in 'Beyond the Sword' 'Broken things' 'New World' none wide; do zip -qr "$z.zip" "$z"; done)
add civ4 "$Z/none.zip" 'mods\] problem'; check 'an archive without a mod is explained' 'grep -q "holds no mod" "$T/trace"'
add civ4 "$Z/wide.zip" 'mods\] problem'; check 'an add-on for 64-bit programs is refused' 'grep -q "holds no d3d9.dll for 32-bit" "$T/trace" && [ ! -e "$home/Files/Civ4/d3d9.dll" ]'
add civ4 "$setup" 'mods\] problem'; check 'a Windows installer is explained' 'grep -q "is a Windows installer" "$T/trace"'
add colonization "$Z/New World.zip" 'mods\] added'; check 'a mod for Colonization goes to Colonization' '[ -f "$home/Files/Civ4Colonization/Mods/New World/Assets/XML/a.xml" ] && ! grep -q building "$T/trace"'
SECONDS=0; add civ4 "$Z/Beyond the Sword.zip" 'launcher\] ready'; marks="$home/Games/Civilization IV Beyond the Sword.app/Contents/Resources/mods.txt"
check "a mod with its own library goes to its game and is built in, in ${SECONDS}s" '[ -d "$M/My Mod/Assets" ] && grep -q "yes.My Mod$" "$marks"'
check 'a graphics add-on is built in with it, and its program is left out' 'grep -q "yes$" "$addon" && [ -f "$B/Look/Assets/a.txt" ] && [ ! -e "$M/Look" ] && [ "$(shasum "$B/Civ4BeyondSword.exe")" = "$exe" ] && grep -q "problem: .*Left out.*Civ4BeyondSword.exe" "$T/trace"'
add bts "$Z/Broken things.zip" 'launcher\] ready'; check 'a broken mod is named and left out' 'grep -q "problem: The mod library of “Broken”" "$T/trace" && grep -q "no.Broken$" "$marks" && grep -q "yes.My Mod$" "$marks"'
check 'a broken add-on is left out' 'grep -q "problem: .*The graphics add-on for Civilization IV Warlords can’t be translated" "$T/trace" && grep -q "no$" "$home/Games/Civilization IV Warlords.app/Contents/Resources/addon.txt" && grep -q "yes$" "$addon"'
check 'nothing is left of the unpacking' '[ ! -e "$home/Unpacking" ]'
: >"$T/trace"; run env CIV_NOASK=1 CIV_STATS=1 "$L" --play bts --mod 'My Mod'; until_in "$T/trace" 'launcher\] closed' 20; gone $pid 5; p=$(game_pid bts); log="$home/Saves/Civilization IV Beyond the Sword/game.log"; until_in "$log" '^\[frames\]' 60; sleep 5
check 'the game starts with the mod' 'kill -0 $p && ps -o command= -p $p | grep -qF "mod=\\My Mod" && lsof -p $p | grep -qF "/Mods/My Mod/" && ! grep -q "^\[fatal\]" "$log"'
check 'the add-on is on' 'grep -q "\[addon\] on" "$log"'
# A crash with the add-on on says so. Turned off, or changed since the build, it stays out and the game runs.
kill -SEGV $p; until_in "$log" 'launcher\] problem' 20; check 'a crash with an add-on suggests to try without' 'grep -q "problem: .*graphics add-on was on" "$log"'; kill $(pgrep -f "$A/Contents/MacOS/.*--crashed")
plain() { run env CIV_WINDOW=1 CIV_STATS=1 "$home/Games/$2.app/Contents/MacOS/$1"; sleep 1; log="$home/Saves/$2/game.log"; until_in "$log" '^\[frames\]' 40; grep -q "$3" "$log" && ! grep -q "^\[fatal\]" "$log" && kill -0 $pid; ok=$?; kill $pid; wait $pid 2>/dev/null; return $ok; }
touch "$B/.addon/off"; check 'turned off, it stays out' 'plain bts "Civilization IV Beyond the Sword" "\[addon\] off"'; rm "$B/.addon/off"
cp "$B/d3d9.dll" "$T/d3d9.dll"; echo more >>"$B/d3d9.dll"; check 'a changed add-on stays out until the next build' 'plain bts "Civilization IV Beyond the Sword" "\[addon\] the file has changed"'; cp "$T/d3d9.dll" "$B/d3d9.dll"
check 'Warlords runs without the broken one' 'plain warlords "Civilization IV Warlords" "^\[frames\]"'

# Cancelling keeps the working games.
before=$(stat -f %i "$home"/Games/*.app); : >"$T/trace"; run "$L" --build "$setup"; until_in "$T/trace" building 20; sleep 5; kill $pid; wait $pid 2>/dev/null; sleep 2
check 'an interrupted build keeps the games' '[ "$(stat -f %i "$home"/Games/*.app)" = "$before" ] && [ -d "$M/My Mod" ] && ! pgrep -f "$T/home" >/dev/null'
# The updater: an older copy of the launcher finds this version at a server of our own and puts it in its place. A wrong fingerprint changes nothing.
old="$T/apps/Civ IV for Mac.app"; plist="$old/Contents/Info.plist"; version=$(plutil -extract CFBundleShortVersionString raw "$A/Contents/Info.plist"); mkdir "$T/apps" "$T/web"
ditto "$A" "$old"; plutil -replace CFBundleShortVersionString -string 0.0.1 "$plist"; plutil -replace NSAppTransportSecurity -json '{"NSAllowsLocalNetworking":true}' "$plist"; codesign --force --sign - "$old" 2>/dev/null
/usr/bin/python3 -I -u -m http.server 0 --bind 127.0.0.1 --directory "$T/web" >"$T/web.log" 2>&1 & web=$!; until_in "$T/web.log" 'port' 10; port=$(sed -n 's/.*port \([0-9]*\).*/\1/p' "$T/web.log" | head -1)
cp "$T/d.dmg" "$T/web/Civ-IV-Mac.dmg"
feed() { printf '{"tag_name":"v%s","html_url":"http://localhost:%s/","assets":[{"name":"Civ-IV-Mac.dmg","digest":"sha256:%s","browser_download_url":"http://localhost:%s/Civ-IV-Mac.dmg"}]}' "$version" $port "$1" $port >"$T/web/latest"; }
update() { : >"$T/trace"; run env CIV_TEST_FEED="http://localhost:$port/latest" "$old/Contents/MacOS/CivIV" --update; until_in "$T/trace" 'updater\] \(installed\|problem\)' 40; gone $pid 3 || kill $pid; wait $pid 2>/dev/null; }
feed 00; update; check 'a download with another fingerprint is refused' 'grep -q "fingerprint" "$T/trace" && [ "$(plutil -extract CFBundleShortVersionString raw "$plist")" = 0.0.1 ]'
feed "$(shasum -a 256 "$T/d.dmg" | cut -c1-64)"; update; check 'the launcher updates itself' '[ "$(plutil -extract CFBundleShortVersionString raw "$plist")" = "$version" ] && codesign --verify --strict "$old" && [ "$(ls -A "$T/apps" | wc -l)" -eq 1 ]'
kill $web
# Its first start afterwards builds the games again, as they were made by an older version; mods stay in them. A second start has nothing to do.
for g in "$home"/Games/*.app; do echo old >"$g/Contents/Resources/build.txt"; done
: >"$T/trace"; SECONDS=0; run "$L" --updated; until_in "$T/trace" 'launcher\] ready' 300; sleep 1; kill $pid; wait $pid 2>/dev/null
check "after an update the games are built again by themselves, in ${SECONDS}s, mods and all" 'for g in "$home"/Games/*.app; do cmp -s "$g/Contents/Resources/build.txt" "$R/build.txt" || exit 1; done; grep -q "yes.My Mod$" "$marks" && grep -q "yes$" "$addon"'
: >"$T/trace"; run "$L" --updated; sleep 4; kill $pid; wait $pid 2>/dev/null; check 'games that are up to date are left alone' '! grep -q building "$T/trace"'
# Unpacking the installer again keeps the add-on; taking it out brings back what it replaced.
mkdir -p "$T/new/Civ4/Beyond the Sword/CvGameCoreDLL" "$T/old"; cp "$T/own" "$T/new/Civ4/Beyond the Sword/$own"; (cd "$B" && mkdir -p "$T/old/Civ4/Beyond the Sword/CvGameCoreDLL" && cp -R .addon d3d9.dll Look "$T/old/Civ4/Beyond the Sword/" && cp "$own" "$T/old/Civ4/Beyond the Sword/$own")
/usr/bin/python3 -B -c 'import sys; sys.path.insert(0, "Launcher"); import build_game as b; from pathlib import Path; b.keep_additions(Path(sys.argv[1]), Path(sys.argv[2]))' "$T/old" "$T/new"; N="$T/new/Civ4/Beyond the Sword"
check 'a new unpacking keeps the add-on' '[ -f "$N/d3d9.dll" ] && [ -f "$N/Look/Assets/a.txt" ] && grep -q other "$N/$own" && cmp -s "$N/.addon/originals/$own" "$T/own" && cmp -s "$N/.addon/files.txt" "$B/.addon/files.txt"'
: >"$T/trace"; run "$L" -game bts --remove-addon; until_in "$T/trace" 'mods\] \(add-on removed\|problem\)' 20; kill $pid; wait $pid 2>/dev/null
check 'an add-on can be taken out again' '[ ! -e "$B/d3d9.dll" ] && [ ! -e "$B/Look" ] && [ ! -e "$B/.addon" ] && cmp -s "$B/$own" "$T/own"'
hdiutil detach -quiet "$T/volume" || hdiutil detach -quiet -force "$T/volume"
echo "files kept in $T"; exit $fail
