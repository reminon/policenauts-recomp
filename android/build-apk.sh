#!/usr/bin/env bash
# Build Policenauts.apk from your own copy of the game.
#
# usage: android/build-apk.sh GAME_DIR
#
# GAME_DIR holds the floppy image (*.fdi) and the PC-98 character ROM (font.rom).
# With NEC's MS-DOS 6.2 update (updos62.exe) there too, its PC-9801-86 sound
# driver replaces the one on the floppy.
# The floppy is unpacked, the game and its sound driver are translated to C,
# compiled for arm64 and packaged as out/Policenauts.apk. The APK contains your
# game files: do not share it. The CD image is not packaged; copy it to
# /sdcard/Policenauts/ on the phone.
#
# Needs an Android SDK with build-tools, platforms;android-33 and an NDK
# (ANDROID_HOME, ANDROID_SDK_ROOT, /opt/android-sdk or /usr/lib/android-sdk), a
# JDK, and python3 with capstone.
set -euo pipefail

[ $# -eq 1 ] || { echo "usage: $0 GAME_DIR" >&2; exit 2; }
repo="$(cd "$(dirname "$0")/.." && pwd)"
game="$(cd "$1" && pwd)"
work="$repo/out/android"
apk="$repo/out/Policenauts.apk"

fdi="$(find "$game" -maxdepth 1 -iname '*.fdi' | sort)"
[ -n "$fdi" ] && [ "$(printf '%s\n' "$fdi" | wc -l)" = 1 ] || { echo "expected one *.fdi in $game" >&2; exit 1; }
[ -f "$game/font.rom" ] || { echo "$game/font.rom not found" >&2; exit 1; }
python3 -c 'import capstone' || { echo "python3 capstone is missing (Arch: python-capstone)" >&2; exit 1; }

sdk=""
for d in "${ANDROID_HOME:-}" "${ANDROID_SDK_ROOT:-}" /opt/android-sdk /usr/lib/android-sdk; do
    if [ -n "$d" ] && [ -d "$d/build-tools" ]; then sdk="$d"; break; fi
done
[ -n "$sdk" ] || { echo "no Android SDK with build-tools found" >&2; exit 1; }
bt="$sdk/build-tools/$(ls "$sdk/build-tools" | sort -V | tail -n 1)"
jar="$sdk/platforms/android-33/android.jar"
[ -f "$jar" ] || { echo "$jar not found: install platforms;android-33" >&2; exit 1; }
cc="$(ls "$sdk"/ndk/*/toolchains/llvm/prebuilt/*/bin/aarch64-linux-android33-clang 2>/dev/null | sort -V | tail -n 1)"
[ -n "$cc" ] || { echo "no NDK found under $sdk/ndk" >&2; exit 1; }
echo "SDK $sdk, compiler $cc"

rm -rf "$work"
mkdir -p "$work/assets" "$work/gen" "$work/obj" "$work/classes" "$work/dex" "$work/lib/arm64-v8a"

# ---- game files and translation
python3 "$repo/tools/fdi.py" "$fdi" "$work/assets/floppy"
cp "$game/font.rom" "$work/assets/font.rom"
floppy="$work/assets/floppy"
driver_seeds="$repo/tools/avsdrv.seeds"
if [ -f "$game/updos62.exe" ]; then
    python3 "$repo/tools/necdrv.py" "$game/updos62.exe" "$floppy/AVSDRV.SYS"
    driver_seeds="$repo/tools/necdrv.seeds"
    echo "sound driver: NEC AVSDRV (PC-9801-86), from updos62.exe"
else
    echo "sound driver: the one on the floppy"
fi
PYTHONPATH="$repo/tools" python3 -m pndis.gen "$floppy/ITP.EXE" "$floppy/AVSDRV.SYS" "$work/gen" \
    "$driver_seeds" "$repo/tools/itp.seeds" "$repo/tools/itp.patches" "$repo/tools/itp.hooks"

# ---- native library (machine.c's main becomes pn_main, run on a thread)
echo "compiling"
runtime="$repo/runtime"
ls "$work"/gen/*.c "$runtime"/{machine,dos,video,bios,ems,cdrom,kcg,keyboard,mouse,mix,pcm86,pointer,smooth}.c "$repo/android/host.c" |
    xargs -P "$(nproc)" -I{} sh -c '
        "$1" -O2 -fPIC -fsigned-char -Dmain=pn_main -I "$2" -c "$3" -o "$4/$(basename "$3" .c).o"' \
        _ "$cc" "$runtime" {} "$work/obj"
"$cc" -shared -o "$work/lib/arm64-v8a/libpolicenauts.so" "$work"/obj/*.o \
    -Wl,--no-undefined -Wl,-z,max-page-size=16384 -s -landroid -laaudio

# ---- Java
javac -source 17 -target 17 -cp "$jar" -d "$work/classes" "$repo"/android/java/org/policenauts/pc98/*.java
"$bt/d8" --release --min-api 33 --lib "$jar" --output "$work/dex" $(find "$work/classes" -name '*.class')

# ---- package and sign
"$bt/aapt2" link -o "$work/base.apk" -I "$jar" --manifest "$repo/android/AndroidManifest.xml" -A "$work/assets"
python3 -I - "$work" <<'PY'
import sys, zipfile
work = sys.argv[1]
with zipfile.ZipFile(work + "/base.apk") as src, zipfile.ZipFile(work + "/unaligned.apk", "w") as out:
    for item in src.infolist():
        out.writestr(item, src.read(item.filename))
    out.write(work + "/dex/classes.dex", "classes.dex", compress_type=zipfile.ZIP_DEFLATED)
    out.write(work + "/lib/arm64-v8a/libpolicenauts.so", "lib/arm64-v8a/libpolicenauts.so",
              compress_type=zipfile.ZIP_STORED)
PY
"$bt/zipalign" -f -P 16 4 "$work/unaligned.apk" "$work/aligned.apk"
ks="$HOME/.android/policenauts.keystore"
if [ ! -f "$ks" ]; then
    mkdir -p "$HOME/.android"
    keytool -genkeypair -keystore "$ks" -storepass android -keypass android -alias policenauts \
        -keyalg RSA -keysize 2048 -validity 36500 -dname "CN=Policenauts"
fi
"$bt/apksigner" sign --ks "$ks" --ks-pass pass:android --key-pass pass:android --ks-key-alias policenauts \
    --out "$apk" "$work/aligned.apk"
"$bt/apksigner" verify "$apk"
ls -l "$apk"
