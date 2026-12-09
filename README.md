# ios-b4q

**iOS 16 on the Samsung Galaxy Z Flip 4 (`b4q`, SM8475).**

This is a hardware port of [`dipa-studio/ios-sweet`](https://github.com/dipa-studio/ios-sweet)
to the Galaxy Z Flip 4. The generic pieces stay the same: Apple's open-source
XNU kernel (xnu-8796, the iOS 16 generation) with the **unmodified iOS 16.7.16
(20H392) userland of the iPhone X** on top. The board layer (boot shim, memory
map, GIC/timer, UFS, display, input) is retargeted to the real b4q hardware,
using the stock device trees and public Qualcomm/Samsung kernel sources rather
than guessed constants.

> **Status: bring-up in progress.** The tree, shim and patch series build, but
> nothing here has been validated on a physical Z Flip 4 yet. No claim of a
> booting phone is made. Every board constant in this repository comes from the
> b4q FDT/DTBO or the published SM8475 sources (see
> [`docs/b4q-hardware.md`](docs/b4q-hardware.md) and [`NOTES.md`](NOTES.md)).

The upstream project boots to the iOS home screen on a Redmi Note 10 Pro
(`sweet`). This port keeps its proven XNU/userland changes and replaces only the
board-specific parts, which is the porting model `ios-sweet` itself documents.

## What is ported

| Area | State |
| --- | --- |
| XNU 8796 patch series | Retargeted to b4q constants; all 83 patches apply to `xnu-8796.141.3` |
| Boot shim | Builds for b4q: GICD/GICR, 19.2 MHz timer, PPI 27, PSCI, UFS, framebuffer console |
| Memory map | Upper DDR bank at `0x8_00000000`; clean managed window `0x840000000..0x93d6cffff`; ADT `samsung,b4q`/`qcom,sm8475` |
| CPU | 8 cores enumerated (1× X2, 3× A710, 4× A510), PSCI `CPU_ON`, MPIDR Aff1 = core |
| Display | Present an iPhone X panel (1125×2436); crop to 1080 wide and letterbox into the 1080×2640 panel |
| Storage | UFS host `0x1d84000`; the iOS root still lives in `userdata` |
| Input | **No b4q driver yet.** Volume-up is PM8350 GPIO 6 (SPMI SID 1), power/volume-down are PMK8350 PON (SID 0), touch is Zinitix ZTW522. Patch 0082 disables the sweet input MMIO and logs the gap |

## What is different from `sweet`

| | `sweet` (Redmi Note 10 Pro) | `b4q` (Galaxy Z Flip 4) |
| --- | --- | --- |
| SoC | SM7150, 6× A55 + 2× A76 | SM8475, 4× A510 + 3× A710 + 1× X2 |
| GICD / GICR | `0x17a00000` / `0x17a60000` | `0x17100000` / `0x17180000` |
| GICR per-PE stride | `0x20000` | `0x40000` |
| Virtual timer PPI | 11 → INTID 19 | 11 → INTID 27 |
| Framebuffer | `0x9c000000` | `0xb8000000` (`cont_splash_region`, 0x2b00000) |
| Panel | 1080×2400 | 1080×2640 |
| UFS host | `0x1d84000` (same IP) | `0x1d84000` |
| Touch | Goodix GT9896, SE7 | Zinitix ZTW522, SE1 (`i2c@984000`) |
| PMIC | PM6150/PM6150L | PMK8350 + PM8350C + MAX77705 |
| Bootloader | Xiaomi `fastboot boot` | Samsung: `fastboot boot` is not available; flash the `boot` partition |

The `SWEET` name is kept for the XNU machine config, hooks and helper
functions. It is the board-config identifier, not a hardware claim; retargeting
its constants was safer than renaming every symbol in an 83-patch series.

## How it boots

```
ABL (stock Samsung bootloader, unlocked)
  -> boot partition: shim (Android boot.img v2, b4q base DTB appended)
     -> shim: own MMU setup, reads the live FDT, loads the payload from the ramdisk
        -> XNU Mach-O + generated Apple Device Tree (ADT) + boot-args
           -> XNU -> UFS driver -> HFS+ root in the userdata partition
              -> dyld + shared cache -> launchd -> daemons -> backboardd + SpringBoard
```

There is no serial console on b4q. The kernel draws its console into the
framebuffer ABL leaves at `0xb8000000`; the persistent log ring in `userdata`
is the other debug channel.

## Building

### 0. Prerequisites

- A Linux host (or WSL) with `aarch64-linux-gnu-gcc`, `mkbootimg`, `dtc`,
  Python 3, and `git`.
- A GitHub account for the macOS kernel build.
- A Z Flip 4 with an **unlocked bootloader**. Back up `persist`, `modemst1`,
  `modemst2`, `fsg`, `fsc` and the stock `boot`/`dtbo`/`vbmeta` first. They are
  per-device calibration data; keep them out of git.

The working copy keeps the decompiled stock b4q DTS/DTBO and the real touch
sources under `research/b4q/` (that directory is local-only and gitignored; the
files are device-derived and are not needed to build). `dtb/` is ignored too, so
extract the base tree from your own stock `dtb.img` (or the local copy):

```sh
python3 tools/extract-dtb.py research/b4q/dtb.img dtb/b4q-main.dtb
```

### 1. Build the kernel

The kernel is built on GitHub's macOS runners with
[`blacktop/darwin-xnu-build`](https://github.com/blacktop/darwin-xnu-build).
The workflow fetches `xnu-8796.141.3` (the macOS 13.5 drop used by `ios-sweet`),
runs the staging scripts, and applies `xnu/patches/` in order.

```sh
gh workflow run xnu.yml -R vizPilot/ios-b4q
gh run download RUN_ID -R vizPilot/ios-b4q -n xnu-kernel -D xnu/out
```

`xnu/out/kernel.development.sweet` is the kernel (the machine config is still
called `SWEET`).

### 2. Build the ADT and payload

`mkadt.py` needs the iPhone X `/product` node for MobileGestalt. Extract it once
from the iPhone X 16.7.16 IPSW:

```sh
python3 tools/remotezip.py IPSW_URL DeviceTree.d22ap.im4p research/ipsw-x/dt
ipsw img4 im4p extract research/ipsw-x/dt/Firmware/all_flash/DeviceTree.d22ap.im4p \
    -o research/ipsw-x/d22ap.adt
```

Then generate the b4q ADT and pack the payload:

```sh
python3 tools/mkadt.py shim/out/b4q.adt --highmem
python3 tools/mkpayload.py xnu/out/kernel.development.sweet shim/out/b4q.adt \
    shim/out/payload.bin \
    --cmdline 'debug=0xc serial=3 cpus=8 keepsyms=1 -enable_kprintf_spam -noprogress rd=ufsroot0 unentitled_ios_sim_launch=1 ignition_level=1 wdt_test=no_user_checkin ufsrw=1 rootrw=1 launchd_unsecure_cache=1 wdt=-1 sweetfb_noconsole=1 sweetfb_hz=30'
```

### 3. Build the boot image

```sh
DTB=dtb/b4q-main.dtb shim/build.sh shim/out/payload.bin
# -> shim/out/shim-boot.img
```

The image is a boot header v2 with 4096-byte pages and the b4q base DTB
appended. `tools/extract-dtb.py` and `shim/build.sh` explain the format.

## Flashing (destructive)

Samsung's bootloader does not support `fastboot boot`. The shim has to be
written to the `boot` partition with Odin or Heimdall, and the iOS root to
`userdata`. **Both steps erase data; confirm every step before running it.**

```sh
# 1. iOS root -> userdata (from a recovery with adb root; ~7 GB)
adb shell dd if=/dev/zero of=/dev/block/bootdevice/by-name/userdata bs=1M count=1
adb push ios16-root.simg /tmp/ios16-root.simg
adb shell dd if=/tmp/ios16-root.simg of=/dev/block/bootdevice/by-name/userdata bs=4M

# 2. shim -> boot
tools/mkodin-tar.sh shim/out/shim-boot.img shim/out/b4q-boot.tar   # Odin AP
heimdall flash --BOOT shim/out/shim-boot.img                        # or Heimdall
```

Keep `boot`, `dtbo`, `vbmeta` and the backups; only `boot` and `userdata` are
replaced. The exact partition names on your firmware may differ; check
`/dev/block/by-name/` first.

See [`NOTES.md`](NOTES.md) for the full engineering log and the remaining work.

## Building the iOS root image

The root image is the same as `ios-sweet`'s: the iPhone X OS, SystemOS and
AppOS images are merged into one case-sensitive journaled HFS+ volume, then the
bring-up tweaks are applied.

```sh
tools/mkiosroot.sh OS.dmg SystemOS.dmg AppOS.dmg ios16-root.img 16G
sudo fsck.hfsplus -fy ios16-root.img
sudo mount -t hfsplus -o loop,force ios16-root.img /mnt/iosroot
sudo python3 tools/sweet-root-tweaks.py /mnt/iosroot
sudo umount /mnt/iosroot
img2simg ios16-root.img ios16-root.simg
```

`tools/sweet-root-tweaks.py` is still board-neutral; it skips Setup, seeds the
activation state and disables the daemons that do not apply to this bring-up.
Read its header before changing it.

## Repository layout

| Path | What |
| --- | --- |
| `shim/` | Bare-metal boot shim (C + asm) packed as an Android boot.img v2 |
| `xnu/patches/` | XNU patch series, applied in order by CI, plus libpthread/HFS/BearSSL staging scripts |
| `.github/workflows/xnu.yml` | Kernel CI build |
| `tools/mkadt.py` | Generates the Apple Device Tree from b4q's MMIO layout and the iPhone X identity |
| `tools/mkodin-tar.sh` | Wraps the boot image in an Odin AP tar (+ `.md5`) |
| `tools/extract-dtb.py` | Splits a Samsung `dtb.img` into FDT blobs and extracts the base tree |
| `tools/mkpayload.py` | Packs kernel + ADT + boot-args into the shim payload |
| `tools/mkiosroot.sh` | Builds the HFS+ iOS root from the IPSW images |
| `tools/sweet-root-tweaks.py` | Bring-up changes to the root (Setup skip, activation, daemons) |
| `tools/sweet-log-pull.sh`, `sweet-log.py` | Read the persistent kernel log from recovery |
| `tools/sweet-crash.py` | Symbolicate console crash reports |
| `tools/xnu-cc.py` | Local single-file compile check from a CI log |
| `tools/qemu-sweet.py` | QEMU test boots with framebuffer text decoding (b4q FB address) |
| `tools/adt.py`, `remotezip.py`, `unpack_bootv2.py`, `sparsediff.py` | Helpers |
| `research/b4q/` | Local-only (ignored): decompiled stock DTS/DTBO and touch sources used to derive the constants |
| `docs/b4q-hardware.md` | b4q hardware facts and where each constant comes from |
| `NOTES.md` | Engineering log, porting decisions, boot/build results and remaining work |

Not in git: partition backups, live device trees, recovery images, Apple
firmware/root images, and downloaded/generated build trees.

## Kernel patch series

The series is `ios-sweet`'s with board constants changed. The patches that are
not board-neutral are:

| # | What changed for b4q |
| --- | --- |
| 0004 | `SWEET.h`: GICR stride 0x40000, VTIMER INTID 27, board/CPU comments |
| 0010, 0012 | Early framebuffer `0xb8000000`, panel height 2640, band row |
| 0016 | ADT `IONameMatch` `samsung,b4q`; target/product names |
| 0017 | GIC INTID for the virtual timer |
| 0018 | Boot CPU driver matches `samsung,b4q` + `qcom,kryo` |
| 0038 | AppleKeyStore platform matching `qcom,kryo` |
| 0046, 0058, 0060, 0061, 0071 | Display/HID/touch geometry: 1080×2640 panel, iPhone X logical size |
| 0065, 0078 | SMP topology: 8 cores, core 7 = X2 |
| 0069, 0072–0077, 0079–0081 | UFS/USB/display fixes retained from `sweet` |
| 0082 | b4q board gate: `SWEET_BOARD_B4Q`; disable the sweet Goodix/PM6150 input paths and log that the SPMI keys and Zinitix touch are not ported |

Patches 0060/0062/0063 still contain the **sweet** Goodix/PM6150 input and
power drivers. They remain compiled for reference, but patch 0082 selects the
b4q branches at run time so the sweet MMIO addresses are never touched. See
"remaining work" in [`NOTES.md`](NOTES.md).

## Credits

Built on Apple's open-source releases (xnu, IOHIDFamily, libpthread, hfs),
[BearSSL](https://bearssl.org),
[blacktop/darwin-xnu-build](https://github.com/blacktop/darwin-xnu-build),
[ipsw](https://github.com/blacktop/ipsw), the `ios-sweet` project, Samsung's and
Qualcomm's published b4q/SM8475 kernel and device-tree sources, LineageOS's
`android_device_samsung_b4q`, and [OrangeFox Recovery](https://orangefox.download).
iOS itself is Apple's and is not distributed here.
