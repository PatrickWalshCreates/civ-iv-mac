#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds the launcher app and its disk image into work/release. Nothing from the games goes in.
set -euo pipefail
cd "$(dirname "$0")/.."
out=work/release; name='Civ IV for Mac'; L=Launcher
mkdir -p "$out" work/modules
stage=$(mktemp -d "$out/stage.XXXXXX"); app="$stage/$name.app"; res="$app/Contents/Resources"
mkdir -p "$app/Contents/MacOS" "$res"/{bin,lib,recomp} "$stage/o"
target=arm64-apple-macos15
swiftc -O -swift-version 5 -target $target -module-cache-path "$PWD/work/modules" $L/{main,Library,Mods,Addon,Updater,Art}.swift -o "$app/Contents/MacOS/CivIV" &
clang++ -std=c++20 -O2 -target $target -o "$res/bin/x86a64" recomp/x86a64.cpp &
for f in runtime/*.{c,m,mm,cpp,S}; do
  x=(); case $f in *.m|*.mm) x+=(-fobjc-arc);; esac; case $f in *.mm|*.cpp) x+=(-std=c++20);; esac
  clang -c -O2 -w -target $target ${x[@]+"${x[@]}"} "$f" -o "$stage/o/$(basename "$f").o" &
done
for job in $(jobs -p); do wait "$job"; done
ar -rcs "$res/lib/libruntime.a" "$stage"/o/*.o
cp runtime/rt.h "$res/lib/"; cp recomp/ctx.h "$res/recomp/"
cp $L/Info.plist "$app/Contents/"; cp $L/build_game.py "$res/"; cp LICENSE "$res/LICENSE.txt"; cp NOTICE "$res/NOTICE.txt"
strip -x "$res/bin/x86a64"
# A launcher whose build inputs differ from those of the installed games offers to update them.
cat recomp/* runtime/* $L/build_game.py | shasum -a 256 | cut -c1-12 > "$res/build.txt"
icons="$stage/AppIcon.iconset"; mkdir "$icons"
"$app/Contents/MacOS/CivIV" --icon "$stage/icon.png"
for n in 16 32 128 256 512; do
  sips -z $n $n "$stage/icon.png" --out "$icons/icon_${n}x$n.png" >/dev/null
  sips -z $((n*2)) $((n*2)) "$stage/icon.png" --out "$icons/icon_${n}x$n@2x.png" >/dev/null
done
iconutil -c icns "$icons" -o "$res/AppIcon.icns"
xattr -cr "$app"
# SIGN may name a Developer ID; without one the app is signed ad hoc and macOS asks before opening it.
codesign --force --options runtime --sign "${SIGN:--}" "$res/bin/x86a64"
codesign --force --options runtime --sign "${SIGN:--}" "$app"
codesign --verify --strict "$app"
# Fail if anything that looks like game data, or that is not for Apple silicon, got in.
if find "$app" -type f | grep -ivE '/(CivIV|x86a64|libruntime\.a|rt\.h|ctx\.h|Info\.plist|build_game\.py|build\.txt|LICENSE\.txt|NOTICE\.txt|AppIcon\.icns|CodeResources)$'; then
  echo 'Unexpected files in the package'; exit 1
fi
for f in "$app/Contents/MacOS/CivIV" "$res/bin/x86a64"; do [ "$(lipo -archs "$f")" = arm64 ] || { echo "$f is not for arm64 alone"; exit 1; }; done
if strings -a "$app/Contents/MacOS/CivIV" "$res/bin/x86a64" "$res/lib/libruntime.a" | grep -F "$HOME"; then echo 'A private path in the package'; exit 1; fi
mkdir "$stage/disk"; ditto "$app" "$stage/disk/$name.app"; ln -s /Applications "$stage/disk/Applications"
hdiutil create -quiet -ov -volname "$name" -srcfolder "$stage/disk" -format UDZO "$out/Civ-IV-Mac.dmg"
rm -rf "${out:?}/${name:?}.app"; mv "$app" "$out/"; rm -rf "${stage:?}"
(cd "$out" && shasum -a 256 Civ-IV-Mac.dmg | tee Civ-IV-Mac.dmg.sha256; du -h Civ-IV-Mac.dmg)
