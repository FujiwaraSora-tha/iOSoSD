<h1 align="center">iOSoSD</h1>

<p align="center">
  iOS 27 on a Snapdragon 680 phone, inside an Android app.<br>
  An unofficial port, based on <a href="https://github.com/tiann/iDroid">iDroid</a>.
</p>

> [!NOTE]
> iOSoSD is a fork of iDroid and is not made, endorsed or supported by the iDroid authors:
> please do not report its problems to them. "iDroid" and its picture belong to that project
> ([TRADEMARKS.md](TRADEMARKS.md)).

## What it is

[iDroid](https://github.com/tiann/iDroid) runs an unmodified iOS on Android phones, natively on
the phone's arm64 CPU: a program, `ikernel`, stands in for Apple's kernel. It needs a fairly
recent CPU: one with LSE atomics (ARMv8.1), and iOS's code also uses RCpc, FP16 and pointer
authentication instructions.

The Snapdragon 680 (Cortex-A53 and A73 cores) has none of these. iOSoSD makes iDroid run on it
anyway: `ikernel` catches each missing instruction and carries it out itself, and sends the
busiest ones to small stand-in routines so they stop being caught.

## Screenshots

<p align="center">
  <img width="180" alt="screenshot-161730" src="https://github.com/user-attachments/assets/d1145cf7-b3a6-4e23-bafa-540bc0c8d58c" />
  <img width="180" alt="ios27-a05s-20261213-160156" src="https://github.com/user-attachments/assets/685dc9e9-959b-4224-8559-77e1a2af250a" />
  <img width="180" alt="ios27-a05s-20261213-160259" src="https://github.com/user-attachments/assets/8cb90652-2017-4769-9d23-8d2d6fbb6a85" />
  <img width="180" alt="ios27-a05s-20261213-152910" src="https://github.com/user-attachments/assets/db6f90ba-a870-4f5d-9fec-62db35adf782" />
  <img width="180" alt="ios27-a05s-20261213-154252" src="https://github.com/user-attachments/assets/1bff1256-b356-43d3-853a-af9609900a17" />
  <img width="180" alt="ios27-a05s-20261213-151028" src="https://github.com/user-attachments/assets/98d1ba5a-a980-490d-9288-ca7244ba56ce" />
</p>

## Status (as of v0.8-SD680-GPU26)

Measured on one phone: **Samsung Galaxy A05s** (SM-A057F, Snapdragon 680, Adreno 610,
Android 15, 6 GB RAM), with iOS 27.2.1 (24B156) for iPhone 14.

| | |
| --- | --- |
| **Boots** | To the Home Screen, with the GPU. The first boot after setup or updating takes several minutes. |
| **Works** | Home Screen, Settings, Safari (web pages, including Google sign-in), sideloading `.IPA` files via share sheet, and synced haptics. |
| **Speed** | Home Screen runs at **18–21 fps** (~95 ms touch delay). App Library, Spotlight, and wallpaper picker run at 2–5 fps. |
| **Memory** | Tight (6 GB RAM minimum). Close other Android apps and turn up Android's RAM Plus (swap) before running. |
| **Games & Video** | Games are too slow to play. YouTube opens, but videos do not play. |
| **Known issues** | Opening App Library, Spotlight, or the wallpaper picker leaves Home Screen swiping slow until iOS restarts. |

Only this phone has been tried. Other Snapdragon 680 phones may behave differently.

## Requirements

| | |
| --- | --- |
| **Processor** | arm64 (ARMv8.0 is enough: LSE, RCpc, FP16 and pointer authentication are not needed). Tried only on the Snapdragon 680. |
| **Memory** | 6 GB RAM or more recommended, with Android's RAM Plus (swap) turned up. |
| **Storage** | About 50 GB free for the firmware and iOS (iDroid's figure). |
| **GPU** | Tried on the Adreno 610 with Mesa's Turnip Vulkan driver, Android 15. |
| **Firmware** | iOS 27.2.1 for iPhone 14, downloaded from Apple during setup. It is Apple's software under Apple's license. |

## Installation & Building

### Pre-built APK (Recommended)
Ready-to-install APKs are available on the **[Releases](../../releases)** page. Using the pre-built release is recommended, as it includes pre-computed fast-path tables that are omitted from this repository.

- **Updating from GPU25:** Install the GPU26 APK directly over it; your existing iOS system and data are kept.

### Building from source
If you want to build it yourself, the steps, tools and environment variables follow iDroid's: see [docs/building.md](docs/building.md) and, for the GPU, [gpu/README.md](gpu/README.md).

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
loops, are made from Apple's code, so they are not published here. Without them a self-built APK still
works and those instructions are emulated one by one instead: slower, same results.

## How it differs from iDroid

| Missing on the phone | What iOSoSD does |
| --- | --- |
| **LSE atomics** | Emulated when they trap (`kernel/isa_compat.cpp`), and the busiest sites sent to load/store-exclusive routines (`kernel/lse_tramp.cpp`). |
| **RCpc** | Emulated when they trap, then rewritten in place. |
| **FP16 arithmetic** | Emulated in single or double precision (`kernel/isa_fp16.inc`, `kernel/fp16_tramp.cpp`). |
| **Pointer authentication** | Rewritten to `AND` alongside iDroid v0.8's software fallback; `fwprep` rewrites corecrypto and reseals its FIPS checksum so its self-test passes. |
| **GPU features** (Adreno 610) | 16-bit storage optional, no attachment feedback loop, a fallback for raster order groups (`gpu/patches/metal2vulkan/0043-*`). |
| **Memory** (6 GB) | Code pages `ikernel` patches are shared between all iOS processes from one file without copying unused pages, and apps can query available memory. |

Also: files under `/proc` are read without stdio (`kernel/rawfile.h`), which stopped boots
hanging at the Apple logo.

### Limits

* The emulated LSE instructions are not an exact copy of the real ones: their guarantees of
progress and ordering differ, and some code may behave differently than on an iPhone.
* Emulation costs time: each instruction that is not sent to a stand-in routine is a trap.

## ภาษาไทย

iOSoSD คือ iDroid ที่ดัดแปลงให้รัน iOS 27 บนมือถือ Snapdragon 680 (ทดสอบกับ Galaxy A05s
เครื่องเดียว) CPU รุ่นนี้ไม่มีคำสั่ง LSE, RCpc, FP16 และ PAuth ที่ iOS ใช้ `ikernel` จึงทำหน้าที่
แทนคำสั่งเหล่านั้นเอง

* **ทำได้:** บูตเข้า Home Screen ด้วย GPU (18–21 fps ในรุ่น GPU26), ใช้ Settings, เปิดเว็บใน Safari (รวมถึงล็อกอิน Google), ติดตั้งไฟล์ `.IPA` ผ่านหน้าแชร์, ระบบสั่นตรงจังหวะเสียง
* **ยังไม่ได้ / ข้อจำกัด:** เล่นเกมไม่ไหว, เปิด YouTube ได้แต่เล่นวิดีโอไม่ได้, หน้า App Library / Spotlight / เปลี่ยนภาพพื้นหลังยังกระตุก (2–5 fps)
* **แรมตึง:** ควรปิดแอปอื่นก่อนเปิด และแนะนำให้เปิด RAM Plus (6 GB ขึ้นไป)
* **การติดตั้ง:** ดาวน์โหลดไฟล์ APK สำเร็จรูปได้จากหน้า **[suspicious link removed]** (หากอัปเดตจาก GPU25 สามารถติดตั้งทับได้เลย ข้อมูลไม่หาย)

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
