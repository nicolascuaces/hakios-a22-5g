# HakiOS · Samsung Galaxy A22 5G (MediaTek Dimensity 700)

**Apple's open-source Darwin kernel (XNU `xnu-8796.121.2`, the iOS 16.5 kernel) running an unmodified iOS 16.5 user
space on a Samsung Galaxy A22 5G (SM-A226BR, MediaTek MT6833, Mali-G57 MC2).** The chain is launchd → backboardd →
SpringBoard → apps, with drivers of our own for the phone's hardware.

This is a fork of [oosexgang/hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel) (branch `mtk`, made for
the Infinix Hot 20). The branch **`a22-5g`** adds the A22 5G port. It is a research bench, not a ROM, and not a daily phone.

**Android is kept.** `mtkloader` sits in the boot partition in front of the Android kernel. iOS lives in its own
partition (`xnusys`) and is read from eMMC on demand. Nothing in the phone's protected partitions is touched.

---

## Status

| Area | State | Notes |
|---|---|---|
| Boot | ✅ | To the home screen. Without a PC: **hold Vol− at power-on** for iOS; **Vol+ and Vol− for 3 s** go back to Android |
| CPU | ✅ | 7 cores; the two Cortex-A76 at **2203 MHz** (Android's own top step), the A55s at 1811 MHz |
| Memory | ✅ | **~3500 MB** for iOS (was 992 MB): one span from `0x4a000000` with the firmware, modem and Wi-Fi holes left out; ~2.7 GB free after boot |
| Storage | ✅ | eMMC by DMA (~83 MB/s). `/private/var` can be kept across boots in the tail of `xnusys` (`var_store=1`) |
| Display | ✅ | 1080×2400 at 3× scale, 60 Hz. **Power key turns the backlight off and on** (`a22bl=1`) |
| Touch & buttons | ✅ | Himax HX83112F multitouch; power and volume keys |
| GPU | ✅ | Mali-G57 at 955 MHz with Mesa panfrost (Valhall v9), OpenGL ES: **60 fps** in normal use |
| Wi-Fi | ✅ | 2.4 GHz, WPA2, up to 8 saved networks or choose in Settings. 5 GHz does not join yet |
| Audio | ✅ | Loudspeaker, volume from the keys and Control Center. No microphone or headset yet |
| Charging & battery | ✅ | MT6360 charger at 2 A; battery percentage in iOS matches Android's |
| Sensors | ✅ / 🟡 | Accelerometer → **auto-rotation**. Light and proximity are read but not handed to iOS by default |
| Third-party apps | 🟡 | Decrypted IPAs baked into the system image (`tools/a22-app.py`); OpenGL ES games through `appgl` |
| Metal | 🧪 | Experimental: CoreAnimation over Metal draws correctly at 18–28 fps; OpenGL ES stays the default |
| Bluetooth, camera, cellular, video decoding, 90 Hz, deep sleep | ⬜ | Not done |

Apple's online services (activation, Apple ID, iCloud, App Store) are **not supported and not a goal**: this hardware has no
Secure Enclave, and nothing Apple's servers verify is forged.

## How it runs

Two ways to start iOS, both written into `boot` from Android with root and checked by SHA-256 before any reboot:

- **Test cycle**: `tools/xnu-cycle-a22.sh` boots XNU once, for `XNU_SECS` seconds, then returns to Android and pulls
  the kernel log out of ramoops into `logs/`. This is how every driver was brought up.
- **Installed**: `tools/hakios-install-a22.sh` (needs `tools/autoboot/a22-autoboot.py` applied) leaves a loader that waits
  2.5 s at power-on: hold Vol− for iOS, let go for Android. No PC and no time limit (`XNU_LIMIT` sets one).

Standard boot arguments:

```
cpus=7 touchscreen=3 buttons=3 mali=2 mali_start=1 mali_fastmap=2 mali_mhz=955 fb_threads=6 fb_filter=0
a22aud_step=5 a22chg_step=5 a22sens=6
```

Add `a22bl=1` for the power key's screen off, `var_store=1` to keep `/private/var`.

User space, the standard recipe (without `GL=1` and panfrost the UI falls back to the CPU and is slow):

```
DROP_JOBS="com.apple.chronod" WIFID=1 DRIVERS=softpipe,panfrost GL=1 RC_JOBS=rc.jobs.unlock ./userland/build.sh
```

The loader is built with `-DA22_BIG_MHZ=2203 -fno-stack-protector` (arguments after `tools/xnu-cycle-a22.sh` or
`tools/hakios-install-a22.sh`). Less memory for iOS, to back out: `-DA22_DRAM4_ONLY` (2370 MB), `-DA22_DRAM3_ONLY`
(1910 MB), `-DA22_DRAM2_ONLY` (1504 MB) or `-DA22_ONE_BANK` (992 MB).

## Building

Everything is built on a computer and written to the phone over `adb`. The kernel, the loader and user space build on
**Linux (Arch)** as well as on **macOS**. Building Mesa for Darwin from Linux has not been verified; a Mesa built on a Mac
can be reused. Compile with few jobs (`-j2` for the kernel, `ninja -j4` for Mesa): more can freeze a laptop.

1. Start from the `mtk` branch of the upstream project and its [docs/from-a-clone.md](docs/from-a-clone.md).
2. Apply the A22 changes: the scripts in `tools/` (`a22-*.py`) run in review mode first and change nothing until you add
   `apply`; the kernel drivers are `tools/redwood_*.c`.
3. Build the kernel (`./xnu-build.sh -j2 -k`), user space (recipe above) and the payload (`./xl_x6826b build`).
4. Run a test cycle, then install.

Step by step: **[docs/a22-5g/README.md](docs/a22-5g/README.md)**. The general method: [docs/mtk-porting.md](docs/mtk-porting.md).

## Tools for the A22

| Area | Files |
|---|---|
| Loader, clocks, autoboot | `mtkloader/mtka22clk.h`, `tools/a22-bigclk.py`, `tools/autoboot/`, `tools/hakios-install-a22.sh` |
| Memory | `tools/a22-dram2.py`, `a22-dram3.py`, `a22-dram4.py`, `a22-dram-map.sh` |
| Storage | `tools/redwood_emmc.c`, `a22-emmcdma.py`, `a22-emmcwrite.py`, `a22-varstore.py` |
| Display and input | `tools/redwood_himax.c`, `redwood_a22keys.c`, `redwood_a22bl.c`, `a22-backlight.py`, `a22-scale.py` |
| GPU | `tools/redwood_mali_a22.h`, `a22-gpu.py`, `a22-mesa-v9.py`, `a22-lazymmu.py` |
| Wi-Fi | `tools/redwood_a22connsys.c`, `redwood_a22wifi.c`, `a22-connsys.py`, `a22-wifi.py`, `a22-connfw.py`, `a22-networks.py` |
| Audio, charging, sensors | `tools/redwood_a22audio.c`, `redwood_a22charge.c`, `redwood_a22sensors.c` and their `a22-*.py` |
| Apps | `tools/a22-app.py` (add, list, remove, check), `tools/ipa-untweak.py`, `userland/src/inject_appgl.c` (`APPGL="Name"`) |
| Diagnostics | `tools/a22-ksample.py` and `ksamp-*sym*.py` (CPU sampling), `a22-emmcbench.py`, `a22-emmcstat.py`, `a22-iokitstat*.py`, boot-arg `bbd_stack=1` (backboardd profiler), `userland/src/tolog.c` (crash reports into the log) |

## What you bring, and what is never here

Nothing of Apple's, nothing of Samsung's and no vendor firmware is in this repository. You fetch these yourself, from
official sources:

- the iOS 16.5 files, from an IPSW you download (`ios165/fetch.sh`);
- Samsung's open-source kernel for the SM-A226BR, from <https://opensource.samsung.com>;
- the touch and Wi-Fi/connectivity firmware, from your own phone;
- any application: decrypted by yourself, and one you have the right to use (`userland/extra-apps/` is git-ignored).

No iOS file, no phone firmware, no serial number (only ever in the `HAKIOS_SERIAL` environment variable) and no Wi-Fi name
or password is checked in.

## Safety

The port never needs to modify `preloader`, `lk`, `seccfg`, `efs`, `sec_efs`, `nvdata` or the eMMC `PARTITION_CONFIG`; do
not touch them. Back up the phone, `boot` included, before the first cycle. You are responsible for your own device.

## Credits

- [oosexgang/hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel), branch `mtk` (Infinix Hot 20): the base of this work.
- [a22x-mainline](https://gitlab.com/pessdres/a22x-mainline): mainline Linux on this same phone; reference for clocks and
  voltages, the PMIC, eMMC DMA, keys, GPU and connectivity.
- [RichkovGit/hakios-lancelot](https://github.com/RichkovGit/hakios-lancelot): reference for handing the accelerometer to iOS.
- Mesa / panfrost for the GPU driver.

> **Language.** The A22 work was done in Spanish and translated to English. Command-line options still accept the
> original Spanish spellings (`apply`/`aplicar`, `list`/`lista`), and some older commit messages are in Spanish.

## License and legal

The XNU patch and the files derived from it are under the Apple Public Source License 2.0; everything else is under MIT, as
the file headers say. None of this is legal advice.

HakiOS is an independent research project. It is **not affiliated with or endorsed by Apple, Samsung or MediaTek**;
"Darwin", "iPhone", "XNU", "iOS", "Apple", "Samsung", "Galaxy" and "MediaTek" are named only to describe what the code works
with. If you believe a file here infringes anyone's rights, open an issue and it will be removed.
