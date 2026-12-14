#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Builds iOSoSD's public release APK: build/apk/iOSD-<iDroid version>-<chip>-<CPU|GPU><build>.apk.
#
#   RELEASE_KEYSTORE=~/iososd-release.keystore RELEASE_KS_PASS=... \
#     scripts/build-release.sh 0.7.1 SD680 GPU 23
#
# Unlike a local build, its ikernel is built from the committed tree alone (git archive
# HEAD), so the site tables and loop stand-ins made from Apple's shared cache, kept on disk
# but not in git, are not in it; and the app gets iOSoSD's own package name, so it installs
# beside a local build instead of over it. The GPU stack (build/gpu) and the guest programs
# must have been built first, as for scripts/build-apk.sh.
set -e
cd "$(dirname "$0")/.."
[ $# -eq 4 ] || { echo "usage: $0 IDROID_VERSION CHIP CPU|GPU BUILD   (e.g. 0.7.1 SD680 GPU 23)" >&2; exit 2; }
[ -n "$RELEASE_KEYSTORE" ] && [ -n "$RELEASE_KS_PASS" ] || {
  echo "build-release.sh: set RELEASE_KEYSTORE and RELEASE_KS_PASS (a release is not signed with the debug key)" >&2
  exit 1
}
git diff --quiet HEAD || { echo "build-release.sh: commit first: a release is built from HEAD" >&2; exit 1; }
VERSION="$1-$2-$3$4"
NDK="${ANDROID_NDK:-$HOME/dev/env/android-sdk/ndk/29.0.14206865}"

SRC=build/release/src
rm -rf build/release && mkdir -p "$SRC"
git archive HEAD | tar -x -C "$SRC"
for f in kernel/lse_hot_sites.inc kernel/fp16_hot_sites.inc kernel/qc_fp16_loop.S; do
  [ ! -e "$SRC/$f" ] || { echo "build-release.sh: $f is in git: it must not be released" >&2; exit 1; }
done
cmake -S "$SRC" -B build/release/android -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-33 >/dev/null
cmake --build build/release/android

# build-apk.sh packs build/android/ikernel: the local one is put back however this ends.
mkdir -p build/android
[ ! -f build/android/ikernel ] || cp build/android/ikernel build/release/ikernel.local
trap '[ ! -f build/release/ikernel.local ] || cp build/release/ikernel.local build/android/ikernel' EXIT
cp build/release/android/ikernel build/android/ikernel

APP_ID=io.github.fujiwarasoratha.iososd VERSION_NAME="$VERSION" VERSION_CODE="${VERSION_CODE:-$4}" \
  APK_NAME="iOSD-$VERSION.apk" sh scripts/build-apk.sh
