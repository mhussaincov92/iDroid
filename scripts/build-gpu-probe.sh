#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
cd "$(dirname "$0")/.."

SDK="$(printenv ANDROID_HOME || true)"
if [ -z "$SDK" ]; then SDK="$(printenv ANDROID_SDK_ROOT || true)"; fi
if [ -z "$SDK" ]; then SDK="$HOME/Android/Sdk"; fi
NDK="$(printenv ANDROID_NDK || true)"
if [ -z "$NDK" ]; then NDK="$SDK/ndk/29.0.14206865"; fi
PLATFORM="$SDK/platforms/android-35/android.jar"
[ -f "$PLATFORM" ] || { echo "Install Android SDK Platform 35 first." >&2; exit 1; }
[ -d "$NDK/toolchains/llvm/prebuilt" ] || { echo "Android NDK 29.0.14206865 missing: $NDK" >&2; exit 1; }
command -v glslangValidator >/dev/null || { echo "Install glslang-tools." >&2; exit 1; }
command -v zip >/dev/null || { echo "Install zip." >&2; exit 1; }

BT_VERSION="$(find "$SDK/build-tools" -mindepth 1 -maxdepth 1 -type d -printf '%f\n' | sort -V | tail -1)"
[ -n "$BT_VERSION" ] || { echo "Android Build-Tools missing." >&2; exit 1; }
BT="$SDK/build-tools/$BT_VERSION"
tool() {
    for candidate in "$BT/$1" "$BT/$1.exe"; do
        if [ -f "$candidate" ]; then printf '%s\n' "$candidate"; return 0; fi
    done
    echo "Missing Android build tool: $1" >&2
    return 1
}
AAPT2="$(tool aapt2)"
D8="$(tool d8)"
ZIPALIGN="$(tool zipalign)"
APKSIGNER="$(tool apksigner)"
PREBUILT="$(find "$NDK/toolchains/llvm/prebuilt" -mindepth 1 -maxdepth 1 -type d | head -1)"
OUT="build/gpu-probe"
rm -rf "$OUT"
mkdir -p "$OUT/classes" "$OUT/dex" "$OUT/assets" "$OUT/lib/arm64-v8a" "$OUT/lib/x86_64"

glslangValidator -V --target-env vulkan1.0 -o "$OUT/assets/probe.vert.spv" tools/gpu-probe/probe.vert
glslangValidator -V --target-env vulkan1.0 -o "$OUT/assets/probe.frag.spv" tools/gpu-probe/probe.frag

for abi in arm64-v8a x86_64; do
    case "$abi" in
        arm64-v8a) compiler="$PREBUILT/bin/aarch64-linux-android29-clang++" ;;
        x86_64) compiler="$PREBUILT/bin/x86_64-linux-android29-clang++" ;;
    esac
    [ -x "$compiler" ] || { echo "Missing NDK compiler: $compiler" >&2; exit 1; }
    "$compiler" -std=c++17 -O2 -Wall -Wextra -fPIC -shared \
        -o "$OUT/lib/$abi/libidroidgpuprobe.so" tools/gpu-probe/gpu_probe.cpp \
        -lvulkan -landroid -llog
done

"$AAPT2" link --debug-mode -o "$OUT/base.apk" -I "$PLATFORM" \
    --manifest tools/gpu-probe/AndroidManifest.xml --version-code 1 --version-name 0.1
javac --release 8 -Xlint:all -Xlint:-options -cp "$PLATFORM" \
    -d "$OUT/classes" tools/gpu-probe/GpuProbeActivity.java
find "$OUT/classes" -name '*.class' -print > "$OUT/d8-args.txt"
"$D8" --lib "$PLATFORM" --min-api 29 --output "$OUT/dex" @"$OUT/d8-args.txt"
(cd "$OUT/dex" && zip -q -j ../base.apk classes.dex)
(cd "$OUT" && zip -q -r base.apk lib assets)

keytool -genkeypair -noprompt -keystore "$OUT/probe-debug.keystore" \
    -storepass android -keypass android -alias androiddebugkey \
    -dname "CN=Android Debug,O=Android,C=US" -keyalg RSA -keysize 2048 -validity 10000
"$ZIPALIGN" -f 4 "$OUT/base.apk" "$OUT/aligned.apk"
"$APKSIGNER" sign --ks "$OUT/probe-debug.keystore" --ks-pass pass:android \
    --key-pass pass:android --out "$OUT/idroid-gpu-probe.apk" "$OUT/aligned.apk"
"$APKSIGNER" verify --verbose "$OUT/idroid-gpu-probe.apk"
echo "Built: $OUT/idroid-gpu-probe.apk"
