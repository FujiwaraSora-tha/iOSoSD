<h1 align="center">iOSoSD</h1>

<p align="center">
  iOS 27 on ARMv8.0 Android devices, inside an Android app. Tested on a Galaxy A05s.<br>
  An unofficial port, based on <a href="https://github.com/tiann/iDroid">iDroid</a>.
</p>

> [!IMPORTANT]
> **Notice:** Development on this repository will be temporarily paused starting at the end of December (potentially for 6 months or longer).
>
> iOSoSD is an experimental project, not a finished product. It is a fork of iDroid and
> is not made, endorsed or supported by the iDroid authors: please do not report its problems
> to them. "iDroid" and its picture belong to that project ([TRADEMARKS.md](TRADEMARKS.md)).

## What it is

[iDroid](https://github.com/tiann/iDroid) runs an unmodified iOS on Android phones, natively on
the phone's arm64 CPU: a program, `ikernel`, stands in for Apple's kernel. Normally, it needs a
recent CPU with LSE atomics (ARMv8.1), and iOS's code also uses RCpc, FP16 and pointer
authentication instructions.

Older or mid-range chips like the Snapdragon 680 (Cortex-A53 and A73 cores) lack these features.
iOSoSD is designed for ARMv8.0 devices like these, and is tested on a Galaxy A05s: `ikernel` catches each missing instruction and carries it out itself,
sending the busiest ones to small stand-in routines so they stop being caught.

## Status

Designed for ARMv8.0 devices; tested on one device only, so others may not work. Tested device: **Samsung Galaxy A05s** (SM-A057F, Snapdragon 680, Adreno 610, Android 15, 6 GB RAM), with iOS 27.2.1 (24B156) for iPhone 14.

| | |
| --- | --- |
| **Compatibility** | Designed for ARMv8.0 devices, tested on a Galaxy A05s. Other devices are untested. |
| **Boots** | To the Home Screen, with the GPU. On Snapdragon 680, the first boot takes about 5 minutes. |
| **Works** | Home Screen, Settings, Safari (web pages, including Google sign-in), and games (if supported/playable). |
| **Speed** | Varies by SoC. On Snapdragon 680: 3-14 frames a second reach the screen (faster on newer chips). |
| **Memory** | Tight on 6 GB RAM. iOS runs 110-160 processes; close other Android apps first to prevent out-of-memory kills. |
| **Games** | Playable, depending on the game's compatibility and device hardware limits. |
| **Known problems** | The wallpaper flickers (its extension crashes and restarts). iOS stalls for a while when memory runs out. |

## Requirements

| | |
| --- | --- |
| **Processor** | Any arm64 SoC (ARMv8.0 is enough: LSE, RCpc, FP16 and pointer authentication are emulated if missing). |
| **Memory** | 6 GB RAM minimum recommended (more RAM provides better stability). |
| **Storage** | About 50 GB free for the firmware and iOS (iDroid's figure). |
| **GPU** | Vulkan-capable GPU (tested on Adreno 610 with Mesa's Turnip Vulkan driver, Android 15). |
| **Firmware** | iOS 27.2.1 for iPhone 14, downloaded from Apple during setup. It is Apple's software under Apple's license. |

## Building

There is no ready-made APK: build it from source. The steps, tools and environment variables are
iDroid's: see [docs/building.md](docs/building.md) and, for the GPU, [gpu/README.md](gpu/README.md).

In short, on a build machine with the Android SDK and NDK 29, Go, CMake and Ninja:

```sh
scripts/gpu-sources.sh   # fetch the GPU sources and apply gpu/patches (includes the Adreno 610 patch)
scripts/build-gpu.sh     # the GPU stack
scripts/build.sh         # ikernel
scripts/build-apk.sh     # the Android app -> build/apk/idroid.apk

```

Some parts iDroid builds need macOS and Xcode (the Metal bundle and the small programs that run
inside iOS). [docs/building.md](https://www.google.com/search?q=docs/building.md) says which.

### What is not in this repository

The tables of the busiest LSE and FP16 instruction sites, and the stand-ins for three QuartzCore
loops, are made from Apple's code, so they are not published here. Without them the build still
works and those instructions are emulated one by one instead: slower, same results.

## How it differs from iDroid

| Feature / Hardware Gap | What iOSoSD does |
| --- | --- |
| **LSE atomics** | Emulated when they trap (`kernel/isa_compat.cpp`), and the busiest sites sent to load/store-exclusive routines (`kernel/lse_tramp.cpp`). |
| **RCpc** | Emulated when they trap, then rewritten in place. |
| **FP16 arithmetic** | Emulated in single or double precision (`kernel/isa_fp16.inc`, `kernel/fp16_tramp.cpp`). |
| **Pointer authentication** | As in iDroid v0.7; besides, `fwprep` rewrites corecrypto and reseals its FIPS checksum, so its self-test passes. |
| **GPU features** (Adreno 610 & others) | a fallback for raster order groups (`gpu/patches/metal2vulkan/sd680-*`; 16-bit storage is optional upstream now); on the Adreno 610 only, the attachment feedback loop is hidden (`IDROID_VULKAN_HIDE_FEEDBACK_LOOP=1`, `app/src/dev/idroid/panel/Gpu.java`), so other GPUs keep it. |
| **Memory** (6 GB+) | The code pages `ikernel` patches are shared between all iOS processes from one file instead of copied into each (about 1 GB saved for 100 processes), and more background services are off. |

Also: files under `/proc` are read without stdio (`kernel/rawfile.h`), which stopped boots
hanging at the Apple logo.

### Limits

* The emulated LSE instructions are not an exact copy of the real ones: their guarantees of
progress and ordering differ, and some code may behave differently than on an iPhone.
* On older CPUs without native instruction support, emulation costs time: each instruction that
is not sent to a stand-in routine is a trap.

## ภาษาไทย

> [!IMPORTANT]
> **ประกาศสำคัญ:** ปลายธันวาคมนี้ repo นี้จะพักการพัฒนาชั่วคราว (อาจจะมากกว่า 6 เดือนขึ้นไป)

iOSoSD คือ iDroid ที่ดัดแปลงให้รัน iOS 27 ได้บน **อุปกรณ์ ARM64 ทุกเครื่อง (ไม่ใช่แค่ Snapdragon 680)** สำหรับชิปรุ่นเก่าหรือรุ่นกลางที่ไม่มีคำสั่ง LSE, RCpc, FP16 และ PAuth ตัว `ikernel` จะทำหน้าที่จำลองคำสั่งเหล่านั้นให้เอง ทำให้ใช้งานได้ครอบคลุมทั้งชิปรุ่นเก่าและรุ่นใหม่ (เครื่องหลักที่ใช้ทดสอบคือ Galaxy A05s / Snapdragon 680)

* **รองรับอุปกรณ์:** มือถือ Android ชิป ARM64 ทุกเครื่อง (ทั้ง ARMv8.0 รุ่นเก่า และ ARMv8.1+ รุ่นใหม่)
* **ทำได้:** บูตเข้า Home Screen ด้วย GPU, ใช้ Settings, เปิดเว็บใน Safari (รวมถึงล็อกอิน Google) และสามารถเล่นเกมได้ (หากเกมนั้นรองรับและเล่นได้)
* **ความเร็ว:** ขึ้นอยู่กับสเปกชิป (บน Snapdragon 680 ภาพขึ้นจอ 3-14 เฟรมต่อวินาที ชิปที่แรงกว่าจะลื่นขึ้น)
* **แรมตึง:** หากเครื่องมีแรม 6 GB ควรปิดแอปอื่นก่อนเปิด
* **ไม่มี APK สำเร็จรูป:** ต้อง build เอง

โปรเจกต์นี้ไม่ใช่ของทีม iDroid อย่าแจ้งปัญหาของ iOSoSD ไปที่ repo ต้นฉบับ

## Legal

iOSoSD is not affiliated with or endorsed by Apple, Google, Samsung, Qualcomm, or the iDroid
project. iOS and iPhone are trademarks of Apple Inc.; Android is a trademark of Google LLC.
This repository contains no firmware and no code of Apple's.

## License

Based on iDroid, Copyright (C) 2026 the iDroid authors. iOSoSD's changes are by their commits'
authors.

This is free software under the GNU General Public License, version 3 or later
([LICENSE](https://www.google.com/search?q=LICENSE)), with NO WARRANTY. Parts by others keep their own licenses: see the
"License" section of [iDroid's README](https://github.com/tiann/iDroid#license). Under GPL
section 7(e) the license gives no right to the name "iDroid" or its picture
([TRADEMARKS.md](TRADEMARKS.md)).

```

```
