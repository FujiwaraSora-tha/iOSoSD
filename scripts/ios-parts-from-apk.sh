#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Takes the parts only a Mac's Xcode builds (the camera provider, the speaker's drivers, the controllers' feedback plug-in, the IPA
# installer, the DNS bridge, the location daemon and the Metal bundles) out of a built APK, laid
# out as scripts/build-apk.sh reads them under build/, and packs them as the APK workflow's `ios`
# job does (build/ios/ios.tar). For when no Mac is to be had: the APK must be built from the same
# sources of those parts, which the caller checks.
#
#   scripts/ios-parts-from-apk.sh iDroid-v0.9.apk
set -e
cd "$(dirname "$0")/.."
[ $# -eq 1 ] && [ -f "$1" ] || { echo "usage: $0 APK" >&2; exit 2; }
APK=$(realpath "$1")
T=build/ios-from-apk
rm -rf "$T" && mkdir -p "$T"
(cd "$T" && unzip -q "$APK" 'assets/*')
A=$T/assets

need() { [ -e "$1" ] || { echo "ios-parts-from-apk.sh: no $1 in the APK" >&2; exit 1; }; }
for p in camera/ISP.mediacapture audio/iDroidAudio.driver audio-mac/iDroidAudio.driver \
         daemons/idroid-installd daemons/idroid-pkgclient daemons/idroid-map-snapshot.dylib daemons/idroid-sensors.dylib \
         daemons/idroid-dns daemons/idroid-location daemons-mac/idroid-dns daemons-mac/idroid-mac-input share/Payload \
         gamepad/GamepadOutput.plugin \
         gpu/reims-graphics.bundle gpu-watch/reims-graphics.bundle gpu-mac/reims-graphics.bundle; do
  need "$A/$p"
done

rm -rf build/camera build/guest-audio build/guest-audio-mac build/guest-gamepad build/guest-installer build/guest-dns \
  build/guest-location build/gpu/bundle build/gpu/bundle-watch build/gpu/bundle-mac
mkdir -p build/camera build/guest-audio build/guest-audio-mac build/guest-gamepad build/guest-installer/share \
  build/guest-dns build/guest-location build/gpu/bundle build/gpu/bundle-watch build/gpu/bundle-mac
cp "$A/camera/ISP.mediacapture" build/camera/
cp -R "$A/audio/iDroidAudio.driver" build/guest-audio/
cp -R "$A/audio-mac/iDroidAudio.driver" build/guest-audio-mac/
cp -R "$A/gamepad/GamepadOutput.plugin" build/guest-gamepad/
cp "$A/daemons/idroid-installd" "$A/daemons/idroid-pkgclient" "$A/daemons/idroid-map-snapshot.dylib" "$A/daemons/idroid-sensors.dylib" \
  build/guest-installer/
cp -R "$A/share/Payload" build/guest-installer/share/
cp "$A/daemons-mac/idroid-mac-input" build/guest-installer/
cp "$A/daemons/idroid-dns" build/guest-dns/
cp "$A/daemons-mac/idroid-dns" build/guest-dns/idroid-dns-mac
cp "$A/daemons/idroid-location" build/guest-location/
cp -R "$A/gpu/reims-graphics.bundle" build/gpu/bundle/
cp -R "$A/gpu-watch/reims-graphics.bundle" build/gpu/bundle-watch/
cp -R "$A/gpu-mac/reims-graphics.bundle" build/gpu/bundle-mac/
# Programs keep the mode a build gives them, whatever the APK's zip kept.
chmod 755 build/camera/ISP.mediacapture build/guest-installer/idroid-* build/guest-dns/idroid-dns* \
  build/guest-location/idroid-location build/guest-audio/iDroidAudio.driver/iDroidAudio \
  build/guest-gamepad/GamepadOutput.plugin/GamepadOutput \
  build/guest-audio-mac/iDroidAudio.driver/Contents/MacOS/iDroidAudio
rm -rf "$T"

mkdir -p build/ios
tar -cf build/ios/ios.tar -C build camera guest-audio guest-audio-mac guest-gamepad guest-installer guest-dns \
  guest-location \
  gpu/bundle/reims-graphics.bundle gpu/bundle-watch/reims-graphics.bundle \
  gpu/bundle-mac/reims-graphics.bundle
ls -l build/ios
