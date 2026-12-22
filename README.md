<p align="center">
<picture>
  <source media="(prefers-color-scheme: light)" srcset="docs/assets/logo-armiga-light.png">
  <img src="docs/assets/logo-armiga.png" alt="armiga" width="400">
</picture>
</p>

<p align="left">
  <a href="https://github.com/amigagamesplus/armiga/releases"><img alt="release" src="https://img.shields.io/github/v/release/amigagamesplus/armiga?color=B7DD5B&labelColor=0F1F18&cacheSeconds=3600"></a>
  <a href="https://github.com/amigagamesplus/armiga/releases"><img alt="downloads" src="https://img.shields.io/github/downloads/amigagamesplus/armiga/total?color=B7DD5B&labelColor=0F1F18&cacheSeconds=3600"></a>
  <a href="LICENSE"><img alt="license" src="https://img.shields.io/github/license/amigagamesplus/armiga?color=B7DD5B&labelColor=0F1F18&cacheSeconds=3600"></a>
  <img alt="last commit" src="https://img.shields.io/github/last-commit/amigagamesplus/armiga?color=B7DD5B&labelColor=0F1F18&cacheSeconds=3600">
</p>

ARMIGA is a minimal Linux distribution based on **Buildroot** for the **Anbernic RG40XX H** and **RG40XX V**, with experimental support for the **RG35XX H**, developed by retro-gaming enthusiasts. Our goal is to craft a highly focused operating system dedicated to Commodore Amiga emulation via **RetroArch** and the **PUAE core**, creating exactly the retro experience we want while having fun developing it.

<p align="center">
  <img src="docs/assets/screenshot-main-menu.png" width="49%">
  <img src="docs/assets/screenshot-screenshots.png" width="49%">
</p>

<p align="center">
  <img src="docs/assets/screenshot-running-script.png" width="49%">
  <img src="docs/assets/screenshot-diagnostics.png" width="49%">
</p>

## Hardware

| Component      | Detail                                          |
| --------------- | ----------------------------------------------- |
| Supported devices | RG40XX H, RG40XX V, RG35XX H (experimental)  |
| SoC             | Allwinner H700 (ARM64, Cortex-A53 x4 @ 1.42GHz, boost to 1.512GHz on Maximum Performance) |
| GPU             | Mali-G31 MP2 (Panfrost)                         |
| RAM             | 1 GB LPDDR4                                     |
| WiFi/BT         | RTL8821CS (SDIO)                                |
| Display         | 640×480, 50/60/100/120 Hz (RG40XX H)            |
| Storage         | MicroSD (mmcblk0)                               |

## Current status

### Working components

- ✅ Boot (U-Boot 2027.01-rc2 + kernel 7.4.0-armiga + DTB); with the console off, plugging in USB-C only charges the battery (AXP717 charge-only boot, the system does not start)
- ✅ **A/B** partition scheme with automatic rollback (see below)
- ✅ Rootfs on **SquashFS + zstd** (system/system_b, 300MB per slot, ro)
- ✅ RTL8821CS WiFi (`wpa_supplicant` + `udhcpc`, config generated in `/tmp` — `/etc` is ro)
- ✅ SSH (Dropbear, root, port 22) — enabled by default, toggleable from Settings
- ✅ Dynamic CPU governor: `performance` in normal use, `powersave` during screensaver
- ✅ GPU governor forced to `performance` (fixed 648MHz — `simple_ondemand` didn't scale well under real load)
- ✅ ZRAM swap (512MB, LZ4, `swappiness=100`)
- ✅ `amiga_data` partition (exFAT, auto-expands to 100% of the SD card on first boot)
- ✅ Graphics stack: SDL3 3.4.20 (kmsdrm) + Mesa 26.3.3 (GBM + Panfrost, stripped `.so` in overlay)
- ✅ Custom C/SDL3 launcher (`armiga-launcher`), bilingual **Spanish/English** interface (toggle `L1`, persistent)
- ✅ Own gamepad driver (`armiga-joypad`, out-of-tree kernel module): analog sticks read through the analog multiplexer, D-pad as hat, debounced buttons, rumble
- ✅ RetroArch 1.22.2-nightly (2242d04) + PUAE 2021 core (`puae2021_libretro.so`, 2.6.1 7cb57ad)
- ✅ OTA update system (GitHub Releases → download → SHA256 verification → flash inactive slot; the boot package that rides with the rootfs then aligns kernel, DTBs and U-Boot on first boot, all async without blocking the UI)
- ✅ Automatic A/B rollback on boot failure (attempt counter + slot reversion)
- ✅ Settings menu: wireless network, Bluetooth, refresh rate, backup (create/restore/delete), analog stick RGB LEDs, timezone, screensaver, screen calibration (brightness and gamma), performance profiles (maximum/balanced/power saving), SSH, factory reset
- ✅ Redesigned interface (rounded cards and capsules, monochrome Tabler Icons iconography, 12 selectable color themes that the launcher logo follows too)
- ✅ Developer mode (terminal, btop, CPU temperature graph + throttling detection) accessible with `SELECT+START+L1` combo
- ✅ ARexx scripts: kickstart checker (MD5 verification, color-coded pass/fail), disk/partition integrity check with verdict (OK/WARNING/CRITICAL); script output view supports line wrapping (no truncation) and continuous D-pad/stick hold-to-scroll
- ✅ Global brightness shortcut (`MODE+DPAD`), USB-C charging indicator, real-time telemetry dashboard (CPU temp/load, RAM), reactive RGB LEDs (screen dimming, low battery — blinks red at 25% LED intensity when battery reaches 15%), UI navigation click sound (toggleable)
- ✅ Last played game indicator on the main menu (reads RetroArch's history playlist): `[X]` resumes it directly without going through the RetroArch menu
- ✅ **Amiga Catalog** (native list of your WHDLoad `.lha` games): games are identified by CRC32 against a bundled index (`games.idx`), not by file name, so renaming a file doesn't matter; box art / screenshot downloaded on demand over WiFi and cached in `amiga_data`; per-game play time; jump by letter with D-pad left/right; release year, developer, genre and publisher metadata
- ✅ Optional Samba share of `amiga_data` (`\\armiga`) — see `USER-GUIDE.md`
- ✅ **Screenshots gallery** for RetroArch captures (taken in game with `MODE+L1`): browse, full screen view and delete
- ✅ **System Diagnostics** screen (hardware, emulation engine versions, connectivity) with a diagnostic report
- ✅ Optional haptic feedback (vibration when going back and on power off) and click sound, toggled with `MODE+A`
- ✅ Boot splash with progress bar; change the image by replacing `splash.png`
- ✅ **Screen Calibration** (Settings): brightness plus a panel gamma adjustment (RG40XX H only), with a built-in test chart
- ✅ **Refresh Rate** (Settings): 50, 60, 100 and 120 Hz on RG40XX H; choose 50 Hz for PAL games and 60 Hz for NTSC games (manual switch)
- ✅ Suspend and resume with the power button

### Partitions (MBR, never GPT) — A/B scheme

| # | Label       | FS       | Size            | Content                                            | Mount                           |
| --- | ----------- | -------- | --------------- | -------------------------------------------------- | -------------------------------- |
| 1 | boot        | FAT32    | 64 MB           | Kernel, dtb.img, extlinux.conf (armiga-a/b labels) | `/boot` (on demand)              |
| 2 | system      | squashfs | 300 MB          | Rootfs — slot A, followed by the boot package (kernel, DTBs, U-Boot)                                    | `/` (ro) if `DEFAULT=armiga-a`   |
| 3 | system\_b   | squashfs | 300 MB          | Rootfs — slot B (same squashfs as slot A; receives the boot package with the first update)    | `/` (ro) if `DEFAULT=armiga-b`   |
| 4 | amiga\_data | exFAT    | rest of the disk | Kickstarts, ROMs, configs, saves                   | `/media/amiga_data`              |

`amiga_data` **must always** be the last physical partition, so that auto-expansion to 100% of the disk works on SD cards of any size.

### Automatic A/B rollback

On boot, `S02bootcheck` compares the active slot (read from `/proc/cmdline`) against an attempt counter persisted on `p1`. If the launcher doesn't confirm a successful boot (first SDL frame rendered) within 3 consecutive attempts, the system automatically reverts `DEFAULT` in `extlinux.conf` to the last known-good slot and reboots — no user intervention required.

### Graphics stack

```
armiga-launcher / RetroArch (PUAE)
    └── SDL3 3.4.20 (backend: kmsdrm)
        ├── libgbm.so.1.0.0 (Mesa 26.3.3)
        │   └── dri_gbm.so → libgallium-26.3.3.so (Panfrost)
        ├── libEGL.so.1.0.0
        ├── libGLESv2.so.2.0.0
        └── libdrm
            └── DRM/KMS kernel (Panfrost, Mali-G31 @ fixed 648MHz)
```
> **Mesa 25+ note:** `panfrost_dri.so` no longer exists. The Panfrost driver lives in `libgallium-<version>.so`, loaded via `dri_gbm.so`. Don't look under `/usr/lib/dri/`.

## Repository structure

```
armiga/
├── .github/workflows/
│   ├── build.yml                      # Main CI — full Buildroot image (manual, points to tag for release)
│   ├── build-kernel.yml               # Kernel CI — Image, dtbs, modules, joypad driver (manual, kernel_version input)
│   ├── build-mesa.yml                 # Mesa CI (cross-compile GBM+Panfrost, committed .so files, manual)
│   ├── build-puae.yml                 # PUAE2021 core CI (manual, branch input)
│   ├── build-retroarch.yml            # Stable RetroArch CI (manual)
│   ├── build-retroarch-nightly.yml    # Nightly RetroArch CI (manual)
│   └── build-uboot.yml                # U-Boot CI — TF-A + mainline U-Boot for the H700 (manual, run from main)
├── board/armiga/
│   ├── bootloader/            # Prebuilt kernel, DTB and U-Boot (committed; U-Boot built by build-uboot.yml)
│   ├── uboot/                 # U-Boot CI inputs: defconfig and Armiga patches per U-Boot version
│   ├── linux/             # Kernel config, patches/, dts/ (custom DTS), build_kernel.sh; the joypad driver lives in its own repo (amigagamesplus/armiga-joypad, cloned by build-kernel.yml)
│   ├── rootfs_overlay/
│   │   ├── usr/lib/           # Mesa .so files (stripped)
│   │   ├── usr/bin/           # armiga-launcher-wrapper, retroarch (wrapper)
│   │   ├── usr/share/armiga/  # games.idx (Amiga game index, generated by tools/build-games-idx.py), metadata.tsv (year, developer, genre, publisher)
│   │   ├── etc/retroarch/     # retroarch.cfg.template, armiga.cfg, autoconfig/
│   │   ├── etc/init.d/        # Boot scripts (S01bootsync, S02bootcheck, S06gpu, S07zram, S40partitions, S41wifi, S43update, ...)
│   │   └── media/amiga_data/  # Static mountpoint (needed: rootfs is ro)
│   ├── post-build.sh          # Generates /etc/armiga-release
│   ├── post-image.sh          # Generates extlinux.conf, amiga_data.img, invokes genimage
│   └── genimage.cfg
├── configs/armiga_defconfig
├── package/
│   ├── armiga-launcher/       # Custom launcher (C + SDL3)
│   ├── armiga-splash/
│   ├── fastfetch/
│   ├── kmsdrm-test/
│   ├── sdl-joystick-info/
│   ├── sdl3/
│   ├── sdl3_image/
│   └── sdl3_ttf/
├── tools/                     # build-games-idx.py (games.idx generator), retroarch-sync.sh
├── docs/assets/               # README images
├── release-notes/             # One file per release (vX.Y.Z.md)
├── Config.in
├── external.mk
├── external.desc
├── USER-GUIDE.md
├── RETROARCH-CONFIG.md
└── SECURITY.md
```

## Build

### Requirements

- Ubuntu 22.04+ (or GitHub Actions)
- Packages: `build-essential wget cpio unzip rsync bc python3 libssl-dev`

### Build on GitHub Actions

Manual trigger (`workflow_dispatch`) in Actions → Build armiga → Run workflow. **Verify that the branch selected in "Use workflow from" is correct** before launching.
Estimated time: 30-40 min (~1h+ if `configs/armiga_defconfig` is modified, which invalidates the ccache/toolchain cache).

### Local build

```
wget https://buildroot.org/downloads/buildroot-2026.11.tar.xz
tar xf buildroot-2026.11.tar.xz
make BR2_EXTERNAL=$PWD -C buildroot-2026.11 O=$PWD/output armiga_defconfig
make -C output -j$(nproc)
```

## Critical notes

- **Rootfs is read-only SquashFS.** Any code that writes at runtime must point to `/media/amiga_data` or tmpfs (`/tmp`, `/var/*`), never to rootfs paths. This includes generated configs (`wpa_supplicant.conf`), caches (Mesa shader cache), and mountpoints (must already exist in the overlay, not created with `mkdir` at runtime).
- **`amiga_data` must always be the last physical partition** (currently p4) — required for auto-expansion to work.
- **`rootfstype=` in `extlinux.conf` must always match the real filesystem** of system/system_b. A mismatch causes a silent boot failure.
- **Executable bit in git**: always use `git update-index --chmod=+x` after adding a new script; verify with `git ls-files -s` (should show `100755`). Don't assume a local `chmod +x` is preserved in the commit.
- **Large `.so` files**: always `aarch64-linux-gnu-strip --strip-unneeded` before committing. `libgallium` unstripped weighs ~110-120MB; stripped, ~23MB.
- **`dd` on the device is destructive** — always verify offsets (`sfdisk -d`, positional) before flashing.
- **GitHub API `/releases/latest` doesn't return prereleases** — the launcher uses `/releases`.
- **BusyBox awk doesn't support `match()` with array** — use `grep`+`cut` to parse `sfdisk -d`.
- **Never patch the squashfs manually on the SD** (`unsquashfs`/`mksquashfs` by hand) — doesn't reliably preserve extended attributes. Any change is rebuilt from Buildroot.

## License

Each component retains its original license.

## Credits

Game metadata shown in the launcher catalog (release year, developer, publisher, genre) comes from:

- [IGDB.com](https://www.igdb.com)
- [OpenRetro](https://openretro.org/amiga)
