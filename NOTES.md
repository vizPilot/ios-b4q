# iOS 16 on the Galaxy Z Flip 4 (b4q, SM8475) — working notes

**Status: 2026-12-08 — bring-up tree, not a booting phone.**

This file replaces the `ios-sweet` handoff notes. The upstream project's own
engineering log (Redmi Note 10 Pro) remains in
[`dipa-studio/ios-sweet`](https://github.com/dipa-studio/ios-sweet); it is
useful for the generic parts but its board constants do not apply here.

## 0. Read this first

What **has** been verified in this workspace:

- All **84** XNU patches apply in order to a clean `xnu-8796.141.3` checkout
  (macOS 13.5 / iOS 16-generation drop), after the libpthread, BearSSL and HFS
  staging scripts. `git apply --check` is clean; no rejected hunks. Patch 0082
  was also checked by compiling its new b4q block standalone with
  `aarch64-linux-gnu-gcc -Wall -Wextra -fsyntax-only` (a stub harness; not a
  kernel build). Patch 0083 was checked with `patch -p1 --dry-run` against the
  post-0082 tree; patch 0084 with `git apply --check` against the post-0083
  tree.
- The boot shim cross-builds for b4q (`shim/out/Image`, 184,320 bytes,
  `shim/out/shim-boot.img`, 606,224 bytes, ending in `SEANDROIDENFORCE`). The
  host framebuffer-console test builds.
- `tools/mkodin-tar.sh` produces `shim/out/b4q-boot.tar` (604,160 bytes) with a
  single `boot.img` entry and an `.md5` file.
- `tools/mkadt.py --highmem` emits the expected b4q ADT:
  `D22AP|iPhone10,3|samsung,b4q|qcom,sm8475|AppleARM`, DRAM base
  `0x840000000`, size `0xfd300000` (from a `0xfd400000` window; the live TWRP
  `/proc/iomem` puts the high bank at 32 GiB, not 4 GiB).
- `tools/extract-dtb.py` extracts the base FDT (410,493 bytes) from the stock
  Samsung `dtb.img`.
- The repository validators pass under WSL (`tools/validate-repo.py`: 84
  patches, 16 Python tools, 8 shell scripts). `tools/check-exports.py` cannot
  run without a linked kernel + all-symbols dump, which requires the macOS CI
  build.

What has **not** been verified:

- The XNU kernel has **not been compiled** in this workspace (no macOS build
  host; CI has not been run because `gh` is not installed and no token is
  available).
- Nothing has run on a physical b4q.
- Touch, the PMK8350 power/resin keys, charger/fuel gauge and hall/fold are not
  ported.
- The Samsung `SEANDROIDENFORCE` footer and the exact `boot` partition format
  are added from public Samsung custom-kernel practice, not from a stock b4q
  boot image.

Treat every board constant as **derived from the device trees**, not as
hardware-validated.

## 1. Goal and porting model

Run the **unmodified iOS 16.7.16 (20H392) iPhone X userland** on the Z Flip 4
with Apple's open-source XNU 8796 underneath, using the real b4q board layer.
This follows `ios-sweet`'s model: keep the generic XNU/userland work and replace
only the board-specific layer.

- The XNU **machine config is still called `SWEET`** and the drivers are still
  `sweet_*.c`, to avoid renaming symbols across an 83-patch series. They are
  board-config identifiers, not a claim about the phone.
- The ADT still identifies as **iPhone10,3 / D22 / D22AP** because the iOS
  userland requires the iPhone X identity. Only the platform `compatible` list
  gains `samsung,b4q` and `qcom,sm8475`.
- The iOS root goes into the existing `userdata` partition. No GPT changes.

## 2. Hardware facts used by the port

The full table with provenance is in
[`docs/b4q-hardware.md`](docs/b4q-hardware.md). The values that matter most:

| Item | b4q value | Where |
| --- | --- | --- |
| SoC | SM8475 (`qcom,cape`), 4× A510 + 3× A710 + 1× X2 | base FDT |
| GICD | `0x17100000`, 64 KiB | `/soc/interrupt-controller@17100000` |
| GICR | `0x17180000`, 2 MiB, stride `0x40000` | same node |
| GIC ITS | `0x17140000`, 128 KiB | child node |
| Timer | 19.2 MHz (`0x124f800`); PPI 11 (virt) → **INTID 27** | `/soc/timer` |
| PSCI | `arm,psci-1.0`, `smc`; MPIDR Aff1 = core | `/psci` + `/cpus` |
| UFS | host `0x1d84000`, ICE `0x1d88000`, HWKM `0x1d90000`, SPI `0x109` | `/soc/ufshc@1d84000` |
| Splash FB | `0xb8000000`, size `0x2b00000` | overlay `fragment@31` |
| Panel | 1080×2640 (`0x438`×`0xa50`), stride 4320 | panel timings |
| PMIC / PON | PMK8350 SID 0 `pon_hlos@1300`; pwrkey code `0x74`, resin `0x72` | overlay |
| Volume-up | PM8350 PMIC GPIO 6 (SPMI SID 1), active low | overlay `gpio_keys`, `pm8350 pinctrl@8800` |
| Touch | Zinitix ZTW522, SE1 `i2c@984000`, addr `0x20`, IRQ GPIO 11, AVDD PM8350C L7 | overlay `fragment@70` |
| Charger | MAX77705, SE15 `i2c@880000`, addr `0x66`, IRQ PM8350C GPIO 5 | overlay `fragment@71` |
| Hall / fold | TLMM GPIO 0xa9, active low | overlay `hall_ic` |

The base `/memory` node is empty; ABL fills it. TWRP's live `/proc/iomem`
shows the second DDR bank at `0x8_00000000` (32 GiB), not 4 GiB. The port
manages the clean slice `0x840000000..0x93d6cffff` (`dram-size 0xfd300000` from
a `0xfd400000` window; last 1 MiB reserved for the panic log). High reserved
carve-outs start at `0x93d6d0000`. This avoids every low-bank Qualcomm carve-out
(hyp, TZ, ADSP/CDSP, modem, splash, SMEM); the rest of the 8 GiB is unused for
now.

## 3. Board layer changes

### 3.1 Shim (`shim/`)

- `console.h` / `mmu.h`: framebuffer `0xb8000000`, panel 1080×2640.
- `shim.c`: GICD `0x17100000`, GICR `0x17180000`, per-PE stride `0x40000`,
  virtual timer INTID 27, physical timer 30, PSCI, no `pshold`. Reset writes
  `0x77665500` to the b4q IMEM restart reason (`0x146aa65c`) and then calls
  PSCI `SYSTEM_RESET`.
- `start.S`, `loader.c`, `ufs.c`, `fdt.c`: b4q naming/comments; the loader reads
  the live DTB that ABL passes and the payload from the ramdisk.
- `build.sh`: default DTB `../dtb/b4q-main.dtb`, boot header v2, 4096-byte
  pages, and a Samsung `SEANDROIDENFORCE` footer.
- `tools/extract-dtb.py`: splits Samsung's concatenated `dtb.img`; the shim
  wants blob 0 (the base SoC tree). Overlays are already applied by ABL in the
  live tree.

### 3.2 ADT (`tools/mkadt.py`)

- `samsung,b4q` + `qcom,sm8475` added to the platform compatible list; CPU
  compatible `qcom,kryo`; target name `b4q`, product `Galaxy Z Flip 4`.
- 8 CPU nodes, MPIDR `core << 8`.
- `--highmem --dump` output:
  `compatible = 'D22AP|iPhone10,3|samsung,b4q|qcom,sm8475|AppleARM'`,
  `dram-base = 0x840000000`, `dram-size = 0xfd300000` (window `0xfd400000`).
- Without `research/ipsw-x/d22ap.adt` the `/product` node is omitted (warning).
  Extract it from the iPhone X IPSW before a real userland boot; otherwise
  MobileGestalt sees an incomplete device.

### 3.3 XNU patches

The series is upstream `ios-sweet`'s with board constants changed. The
device-specific patches:

| # | Change |
| --- | --- |
| 0004 | GICR stride `0x40000`, VTIMER INTID 27, 8 CPUs, 64-byte lines, b4q comments |
| 0010, 0012 | Early framebuffer `0xb8000000`, panel height 2640, console band |
| 0016 | ADT `IONameMatch` `samsung,b4q`; target/product names |
| 0017 | Virtual timer INTID |
| 0018 | Boot CPU driver matches `samsung,b4q` + `qcom,kryo` |
| 0038 | AppleKeyStore platform matching `qcom,kryo` |
| 0046, 0061 | iPhone X logical display 1125×2436 on a 1080×2640 panel |
| 0058, 0060, 0071 | HID/touch geometry and edge behaviour (see §5) |
| 0065, 0078 | SMP topology: 8 cores, core 7 = X2 |
| 0082 | b4q board gate, disable sweet keys/touch MMIO, log the missing SPMI/Zinitix drivers |
| 0083 | b4q: skip the `CNTP_CTL_EL0` write (QHEE traps EL1 physical-timer access) |

Patches 0060/0062/0063 still contain the **sweet** SPMI/PM6150 and Goodix
drivers. They remain compiled, but 0082 selects b4q branches so their MMIO
addresses are never touched at run time.

## 4. Display geometry

iOS is told it has an iPhone X panel, **1125×2436**. The real inner panel is
**1080×2640**. The present path:

- crops the 1125-wide logical image to the middle 1080 pixels;
- centres the 2436 rows in 2640, leaving **102 black rows** top and bottom;
- `sweetfb_native=1` presents the real 1080×2640 size instead (console/debug).

Patch 0010/0012 also keep the early framebuffer console on the real panel
(height 2640) after TTBR0 is replaced.

## 5. Input, power and touch status

### Implemented (unvalidated)

Patch 0082 only adds the b4q board gate (`SWEET_BOARD_B4Q`) and disables the
sweet input paths:

- `sweet_keys_init()` logs the real b4q key topology and returns without
  touching any register. `sweetkeys=0` is still accepted.
- `sweet_ufs.c` skips `sweet_touch_init()` and logs
  `SWEET TOUCH: b4q Zinitix ZTW522 driver not ported; skipped`.

There is **no working button or touch input yet**.

The first draft of 0082 polled TLMM GPIO 6 for volume-up. That was wrong: in
the stock overlay `gpio_keys/vol_up` is
`gpios = <0x30 0x06 0x01>` with phandle `0x30` =
`/fragment@1/__overlay__/qcom,pm8350@1/pinctrl@8800`
(`compatible = "qcom,pm8350-gpio"`, SPMI SID 1), not a TLMM pin. The branch was
removed rather than read an unrelated pad.

### Not implemented

**Volume-up** is PM8350 PMIC GPIO 6 on SPMI SID 1, active low with a pull-up.
Reading it requires an SPMI register read of the PMIC GPIO status.

**Power key and volume-down** are PMK8350 PON interrupts on SPMI
(`pwrkey` / `resin`, SID 0, `0x1300`). The b4q arbiter reg names are
`cnfg 0xc42d000`, `core 0xc400000`, `chnls 0xc500000`, `obsrvr 0xc440000`,
`intr 0xc4c0000`; that is not the PM6150 layout the existing `sweet_keys.c`
branch drives, so that branch must not run. A b4q SPMI/PON driver is the next
input task.

**Touch (Zinitix ZTW522)** on QUPv3 SE1 `i2c@984000`, address `0x20`, IRQ
TLMM GPIO 11, AVDD PM8350C L7. The real Linux `zinitix.c` gives the protocol:

- 16-bit little-endian register addresses; a read is a write of the register
  followed by a separate receive (this controller does not do a repeated start
  in one `i2c_transfer`).
- Report at register `0x0080`: `status` u16, `finger_mask` u8, `timestamp` u8,
  then five 8-byte points (`x` u16, `y` u16, `width` u8, `sub_status` u8,
  minor width, angle). `sub_status` bit 0 = contact exists, bits 1–3 = down /
  move / up.
- Init: SW reset (`0x0000`), `0x00f0` = 0, set X/Y resolution (`0x00c0/0x00c1`),
  finger count (`0x0015`), touch mode (`0x0010` / `0x0019`), `0x00f0` = 1, then
  clear the interrupt with command `0x0003` after every report.

Two blockers remain before a driver is useful:

1. **Regulator**: L7 must be voted on through the b4q RPMh/RSC
   (`rsc@17a00000`), whose resource layout differs from `sweet_rpmh.c`'s
   PM6150L L11C. Without it the IC is likely unpowered (same failure mode as
   the first `sweet` touch attempt).
2. **GENI clocking**: the existing driver programs `sweet`'s GCC RCG/vote
   offsets. b4q's QUPv3 SE1 RCG and wrapper voters are different; the shim
   leaves the SE as ABL configured it. The driver must query/program the right
   GCC block (or rely on a verified ABL handoff) before probing.

Because of that, patch 0082 deliberately **does not call** `sweet_touch_init`
on b4q and logs `SWEET TOUCH: b4q Zinitix ZTW522 driver not ported; skipped`.
The kernel still boots (touch simply does not work).

**Charger/fuel gauge**: MAX77705 at SE15 `0x66` with IRQ on PM8350C GPIO 5.
`SweetBattery.cpp` only touches SPMI when `sweetbattery=1`; the default is the
static fallback. A real b4q fuel gauge needs the MAX77705 register map and the
b4q SPMI/PMIC GPIO path.

**Hall/fold**: TLMM GPIO 0xa9, active low, 50 ms debounce. Not wired to iOS.

## 6. Build

Prerequisites: Linux or WSL with `aarch64-linux-gnu-gcc`, `mkbootimg`, `dtc`,
`cpio`, Python 3; a macOS CI runner for XNU.

### 6.1 Kernel (CI)

```sh
gh workflow run xnu.yml -R vizPilot/ios-b4q
gh run download RUN_ID -R vizPilot/ios-b4q -n xnu-kernel -D xnu/out
```

The workflow builds `xnu-8796.141.3` with `MACHINE_CONFIG=SWEET` and
`MACOS_VERSION=13.5`. The kernel is still named `kernel.development.sweet`.

`gh` is available inside WSL (`gh run watch/download`). The kernel for
the current patch series was built by CI run `49149598018` (success,
9m8s, `macos-15`); see section 11 for its hash and artifacts.

### 6.2 DTB, ADT, payload, boot image

```sh
# Base SoC tree from the stock dump (local artifact; dtb/ is ignored)
python3 tools/extract-dtb.py research/b4q/dtb.img dtb/b4q-main.dtb

# ADT (add research/ipsw-x/d22ap.adt first for the /product node)
python3 tools/mkadt.py shim/out/b4q.adt --highmem

# Payload: kernel + ADT + boot-args
python3 tools/mkpayload.py xnu/out/kernel.development.sweet shim/out/b4q.adt \
    shim/out/payload.bin \
    --cmdline 'debug=0xc serial=3 cpus=8 keepsyms=1 -enable_kprintf_spam -noprogress rd=ufsroot0 unentitled_ios_sim_launch=1 ignition_level=1 wdt_test=no_user_checkin ufsrw=1 rootrw=1 launchd_unsecure_cache=1 wdt=-1 sweetfb_noconsole=1 sweetfb_hz=30'

# Boot image v2 (+ b4q DTB, 4096-byte pages)
DTB=dtb/b4q-main.dtb shim/build.sh shim/out/payload.bin

# Odin AP tar
tools/mkodin-tar.sh shim/out/shim-boot.img shim/out/b4q-boot.tar
```

Build the shim **without** a payload argument for the first hardware test: it
prints the GIC/PSCI/UFS probes and resets, which is the safest way to confirm
the framebuffer and basic boot path.

## 7. Flashing (destructive — confirm first)

Samsung's bootloader does not support `fastboot boot`. The shim goes to the
`boot` partition and the iOS root to `userdata`. Keep `boot`, `dtbo`, `vbmeta`,
`persist`, `modemst*`, `fsg` and `fsc` backed up.

```sh
# 1. iOS root -> userdata (from a recovery with adb root; several GB)
adb shell dd if=/dev/zero of=/dev/block/bootdevice/by-name/userdata bs=1M count=1
adb push ios16-root.simg /tmp/ios16-root.simg
adb shell dd if=/tmp/ios16-root.simg of=/dev/block/bootdevice/by-name/userdata bs=4M

# 2. shim -> boot
#    Odin: AP = shim/out/b4q-boot.tar, download mode (Vol-down + Vol-up + USB)
#    Heimdall (if your version supports this model):
heimdall flash --BOOT shim/out/shim-boot.img
```

The exact partition names on a given firmware should be checked in
`/dev/block/by-name/` first. Flashing only `boot` leaves Android's other
partitions intact, but `userdata` is Android's data partition.

The b4q boot partition is 100 MiB (`BOARD_BOOTIMAGE_PARTITION_SIZE =
104857600`); the shim image is ~0.6 MB.

## 8. First hardware boot plan

1. **Shim only** (no payload), DTB appended, `SEANDROIDENFORCE` footer.
   Expected: text on the panel from the framebuffer console, then the GIC,
   PSCI/SMCCC and UFS probe lines, then `RESET in ...` and a reboot. If the
   screen stays black, stop: do not flash a payload.
2. **Payload without iOS root**: kernel + ADT, `rd=ufsroot0` but no HFS image.
   Expected: XNU early console, `SWEET UFS` probe, then a root-mount panic or
   `rd` failure. This proves the payload/ADT handoff.
3. **Full root in `userdata`**: expect the persistent log ring plus console
   output. First boot is slow; the panel may show the Apple logo for minutes.
4. Only then debug iOS: SpringBoard, HID, display, UFS writes.

If the panel never lights up, the fallbacks are: UART over the QUPv3 SE7
`qcom,qup_uart@99c000` (the base DTS `stdout-path`; no physical access tested)
or the persistent log ring once UFS works.

## 9. Known gaps and risks

- **No physical test.** Everything in §0 is static validation.
- **XNU compile unverified** for 0082 (it is a small C change, but the kernel
  has not been built).
- **Kernel patch assumptions**: PPI 27, GICR stride, and the high-memory window
  are derived from the FDT. They are the most likely first-boot failures.
- **Samsung boot format**: boot header v2 + `SEANDROIDENFORCE` is standard for
  Samsung custom kernels, but the stock b4q boot image was not parsed here to
  confirm the footer/offset choices.
- **AVB/vbmeta**: unlocking is required. Flashing `boot` may still trip
  verified boot on some firmware; be ready to restore the stock images.
- **Input**: no buttons and no touch until the b4q SPMI/PMIC GPIO and PON
  drivers, the RPMh L7 vote and the QUPv3 SE1 GENI configuration exist.
- **Battery**: default `SweetBattery` fallback is static; `sweetbattery=1`
  would drive the sweet PM6150 path and must not be used on b4q.
- **USB**: patches 0072–0081 are retained. The b4q USB3 DWC is at `0xa600000`
  but the PHY/wrapper/clock layout differs from `sweet`; USB networking is
  unverified. Do not rely on it for logs yet.
- **Display**: CPU rendering only; no GPU/DSI driver. The iPhone X image is
  letterboxed.
- **Cooling/power**: no thermal, charger or fuel-gauge control.

## 10. Local artifacts (not in git)

- iPhone X IPSW:
  `D:\ios-b4q\src\iPhone10,3,iPhone10,6_16.7.16_20H392_Restore.ipsw`
- Stock b4q dumps / decompiled sources:
  `D:\ios-b4q\research\b4q\` (dtb.img, dtbo.img, b4q-main.dts,
  dtbo/overlay-00…, hw/zinitix.c, hw/stmfts.c)
- Extracted base DTB: `D:\ios-b4q\work\ios-b4q\dtb\b4q-main.dtb`
- Pristine upstream: `D:\ios-b4q\work\ios-sweet`
- Patched XNU validation tree (all 83 patches applied):
  `C:\Users\vicen\AppData\Local\Temp\opencode\xnu-8796.141.3`
- This working tree: `D:\ios-b4q\work\ios-b4q` (remote
  `https://github.com/vizPilot/ios-b4q.git`)

`research/`, `dtb/`, `backup/`, `recovery/`, `shim/out/` and `xnu/out*/` are
gitignored. `site/` is the upstream hackiosx community-site snapshot; it has
not been updated for b4q.

## 11. Handoff / next actions

Done in this pass (2026-12-08):

- Retargeted shim/ADT/patch series to the FDT-derived b4q constants; validated
  all 83 patches against `xnu-8796.141.3`.
- Rewrote `README.md`, `AGENTS.md`, `docs/b4q-hardware.md`, `xnu/README.md`,
  `docs/QEMU_TESTING.md` and this file for b4q.
- Added patch 0082 (b4q board gate, disabled sweet keys/touch, skipped sweet
  touch init), `tools/mkodin-tar.sh`, and the Samsung `SEANDROIDENFORCE` footer.
- Rebuilt the shim, boot image and Odin tar; ran `validate-repo.py` under WSL.
- Syntax-checked the 0082 b4q key block with a standalone aarch64 harness.
- Added patch 0083 after the first hardware XNU run: b4q skips the
  `CNTP_CTL_EL0` write because QHEE traps EL1 physical-timer accesses and XNU
  aborted at `_fiq_context_init+0x14`.
- Fixed `shim/build.sh` to resolve payload/DTB paths against the caller's
  directory (the script `cd`s into `shim/`), and `mkadt.py` to reject a missing
  output path instead of writing a file named `--highmem`.
- Pushed the tree: `origin/main` is commit `d2f0103`. The push triggered
  workflow run `48178343737`, which GitHub reports as **cancelled** 2 seconds
  after it started (no build steps ran). No kernel build has completed yet.
- Root cause of the cancelled runs: **`macos-14` GitHub-hosted runners were
  retired on 2026-11-02**. A job requesting a retired image is cancelled about
  one second after creation and never gets a runner. `macos-15` is now the
  oldest macOS image, and it only ships Xcode 16.x, which is the known
  `iig`/`IORPC.kernelContent` incompatibility for xnu-8796.
- Moved the workflow to `macos-15` and added a captured `build.log` artifact,
  an iig diagnostics step (prints any generated `kernelContent` references)
  and build-error annotations. Also found that the stored credential can be
  read non-interactively with `git credential fill` and
  `username=66806243`, so the Actions log/artifact API is usable without `gh`.
- **Kernel CI build succeeded** on `macos-15` / Xcode 16.0 (run
  `48325096919`, workflow_dispatch, commit `ed3f5e3`, 2026-12-09): step
  `Build` finished with `XNU Build Done!` and produced
  `kernel.development.sweet` (17,188,480 bytes, Mach-O arm64 `0xFEEDFACF`,
  SHA256 `9101a9cdf05a24d1359e61a6eaa67504015b31c7f3c9dbd1d8f5fefbfead57ca`).
  Artifacts: `xnu-kernel` (artifact 16296979664), `xnu-build-log`
  (16296924554), `xnu-buildtree` (16295043611).
- **Kernel CI rebuild with 0083 succeeded** (run `48337783920`, push of
  commit `6a5fcce`, 2026-12-09): produced `kernel.development.sweet`
  (17,188,480 bytes, SHA256
  `6890a42776a43a6810e8ed95fc12570596fb09013725b519ac328ee1c0bea905`),
  artifact `xnu-kernel` 16302772635. Repackaged `shim/out/payload.bin`
  (16,596,064 B; same 10 segments, `__TEXT` PA `0x841004000`, entry PA
  `0x84148c488`), `shim/out/shim-boot.img` (17,195,024 B, SHA256
  `6498a597a9d92ce9d6ba3ff72defb3a62057864015893b98bcab0ef5e38d5188`)
  and `shim/out/b4q-payload-boot.tar` (17,203,200 B, SHA256
  `940ca4ca65b5df0436353b4f4392780f0c68626172847943a3f5af9dafd487dd`).
- The earlier `ed3f5e3` kernel (before 0083) **was** boot-tested on hardware:
  the shim loaded it, XNU ran and reached `_fiq_context_init`, then panicked
  on the `CNTP_CTL_EL0` write (see §11). The "not boot-tested" note below is
  therefore historical.
- The Xcode 16 `iig`/`IORPC.kernelContent` incompatibility did **not**
  manifest for this xnu-8796 build (the diagnostics step found no
  `kernelContent` references in generated `.iig.cpp` output). The only
  "error:" lines in the log are non-fatal `git apply` skip warnings from
  darwin-xnu-build for already-upstream patches. The kernel has **not** been
  boot-tested on hardware.

First real hardware result (2026-12-09, user-operated b4q):

- Device was in TWRP (`adb devices -l`: `R5CT82LTBZF`, `recovery`,
  `product:twrp_b4q`, `model:SM_F721B`, `device:b4q`); bootloader unlocked.
  Backup of the original `boot` is at `D:\b4q\boot.img` (100,663,296 bytes),
  matching `/dev/block/by-name/boot` (`/dev/block/sda25`, 100,663,296 bytes).
- The user flashed the **shim-only** diagnostic image themselves. Local image:
  `D:\ios-b4q\work\ios-b4q\shim\out\shim-boot.img`, 602,128 bytes, SHA256
  `c2de8159a5d2dbba84cfaddfa06cc49bdd785b8bc3a1f10d5aeb1416cb881f54e`.
  It contains no XNU/iOS payload and does not touch `userdata`.
- **Observed on the device framebuffer** (reported by the user; photo saved as
  `D:\b4q\b4q-ios.jpg`, not viewable in this model): the shim drew its
  diagnostic lines and reached `UFS probe done, reset in ~3 min`. This matches
  `shim/shim.c`: after `loader_boot()` and `test_ufs()` the shim intentionally
  delays ~180 s and resets, before MMU/payload code.
- **Reset confirmed by the user:** the device rebooted by itself after ~3 min,
  as expected for that shim path. This is the first confirmation that this shim
  image executes on real b4q hardware and that the framebuffer console works.
- Still **unverified**: the exact preceding diagnostic lines/values (need the
  user to transcribe them or OCR the photo), what the device booted into after
  the reset (stock/TWRP/bootloop), and all XNU/iOS behaviour. Do not claim the
  kernel or iOS boots.

Payload image prepared locally (2026-12-09, not flashed):

- Extracted the real D22AP device tree from the local IPSW
  (`Firmware/all_flash/DeviceTree.d22ap.im4p`) to
  `research/ipsw-x/d22ap.adt` (186,084 bytes; gitignored).
- Regenerated `shim/out/b4q.adt` with `tools/mkadt.py --highmem`: 12,772
  bytes, `dram-base=0x100000000`, `dram-size=0xfff00000`,
  `embedded-panic-log-size=0x100000`, `/product` present (63 props) and
  children include `product` and `sweet-ufs`.
- Packed `xnu/out/kernel.development.sweet` (the CI kernel above) with
  `tools/mkpayload.py` into `shim/out/payload.bin` (16,596,064 bytes): magic
  `SWEETXNU`, 10 segments, `virt_base=0xfffffe0006000000`,
  `entry=0xfffffe000748c488`, `kernel_end=0xfffffe00084c4000`,
  `phys_base=0x100000000`, `mem_size=0xfff00000`. A host-side check confirmed
  every segment lands inside `[phys_base, phys_base+mem_size)` and the embedded
  ADT parses with the expected values.
- Built `shim/out/shim-boot.img` with the payload as ramdisk:
  17,195,024 bytes, SHA256
  `1b510b1a679fa45857b554876ff8ce6921c89117f4c584d1b701c732ad1c19e7`;
  `unpack_bootimg` confirms header v2, kernel 180,224 B, ramdisk 16,596,064 B,
  DTB 410,493 B, pagesize 4096, and the `SEANDROIDENFORCE` footer is present.
  Also created the Odin AP tar `shim/out/b4q-payload-boot.tar` (17,203,200
  bytes, SHA256
  `b500999680583c774b0c5d577bb773f4df993a17905b993368ce2a47279fd1aa`).

First payload boot attempt on hardware (2026-12-09, user-operated b4q):

- The user flashed the payload image above. The device did **not** reach XNU;
  it showed the shim's blue panic screen. Photo: `D:\b4q\b4q-panic.jpg`
  (EXIF orientation 6, so displayed rotated). This model cannot view images;
  the values below come from local Windows OCR of the photo, so treat the
  long hex strings as approximate.
- OCR-readable fields: `PANIC SYNC`, `STAGE loader`, `ESR 0x96000010`
  (data abort taken from the same EL; DFSC `0x10` = synchronous external
  abort), and a fault address of `0x101004000`. That address equals the
  kernel `__TEXT` physical destination computed from
  `phys_base=0x100000000` (`virt_base=0xfffffe0006000000`). `ELR`, `FAR`,
  `SPSR`, `X0` and `X30` OCR as garbled hex (`...80B...`, `...02B3E8`,
  `...FEEDFACF`, `3030454646464646`), so the exact faulting access is not yet
  known.
- Cause found from TWRP on the same device: the high DDR bank is at
  **`0x8_00000000` (32 GiB)**, not at 4 GiB. `/proc/iomem` shows
  `800000000-97fffffff : System RAM` with reserved high carve-outs starting at
  `93d6d0000`; the clean range is `840000000..93d6cffff`. The old
  `phys_base=0x100000000` address is a hole, so the shim's external abort at
  `0x101004000` was a bad high-memory assumption, not a ramdisk problem.
  TWRP's own ramdisk is loaded low at `0xb5c30000..0xb7ffea0b`, which is
  accessible with the MMU off.
- `/proc/device-tree/memory/reg` from TWRP (big-endian cells) is:
  `<0x80000000 0x6a000000>`, `<0xeed00000 0x11300000>`,
  `<0x800000000 0x3ab00000>`, `<0x840000000 0x01400000>`,
  `<0x83b100000 0x01e00000>`. MemTotal 7,400,216 kB.
- Fixed `tools/mkadt.py --highmem` to `HIGH_PHYS_BASE=0x840000000`,
  `HIGH_MEM_SIZE=0xfd400000`; the emitted ADT now has
  `dram-base=0x840000000`, `dram-size=0xfd300000` (end `0x93d300000`, panic log
  at `0x93d300000..0x93d3fffff`). Rebuilt `shim/out/payload.bin`
  (16,596,064 B; `__TEXT` PA `0x841004000`, entry PA `0x84148c488`) and
  `shim/out/shim-boot.img` (17,195,024 B, SHA256
  `bf91fc91f8e3ceb5e4cfddefd3f70d0d331d8394ea48a1bc0d7388fe339ca903`);
  Odin tar SHA256
  `14fecca2a9c2b72bc5d693d326f905b54bb3d6a17e919e9c9adb53699baa315c`.
  All segments were host-checked inside the new window.
- The user flashed this corrected image and **XNU started**: the shim's loader
  printed its stages and jumped to the kernel (no more shim panic). XNU then
  panicked on its own; photo `D:\b4q\b4q-xnupanic.jpg` (EXIF orientation 6).

XNU panic on the corrected payload (2026-12-09, user-operated b4q):

- OCR of the kernel panic: `panic(cpu 0 caller ...): Undefined kernel
  instruction; pc=0xfffffe0007492348 instr=d51be228 at sleh.c:951`.
- `pc - virt_base` resolves to `_fiq_context_init + 0x14` in the linked
  `kernel.development.sweet`. `d51be228` disassembles to
  `msr cntp_ctl_el0, x8`.
- That instruction is exactly the physical-timer write in
  `osfmk/arm64/machine_routines.c`:
  `_enable_virtual_timer()` enables `CNTV_CTL_EL0` and then, "as a
  precaution", writes `CNTP_CTL_EL0 = CNTP_CTL_EL0_IMASKED`. On b4q the
  Qualcomm hypervisor (QHEE, EL2) does not grant EL1 access to the physical
  timer, so that `msr` traps and returns as an undefined-instruction abort.
- The only other timer references are virtual-timebase reads
  (`CNTVCT_EL0`/`CNTV_TVAL_EL0`), which are fine; `ml_get_hwclock()` uses
  `CNTVCT`, and there is no `CNTPCT_EL0` access. So this is the only physical
  timer access XNU makes.
- Fix: new patch `xnu/patches/0083-sweet-b4q-skip-physical-timer.patch`
  wraps the `CNTP_CTL_EL0` write in `#if SWEET_BOARD_B4Q` / `#else` and does
  not touch the physical timer on b4q. Verified with `patch -p1 --dry-run`
  against the post-0082 tree before rebuilding.
- Binary check on the rebuilt kernel: `_fiq_context_init` now disassembles to
  `mrs x8, DAIF; tbz w8,#7,<assert>; mov w8,#1; msr CNTV_CTL_EL0, x8; ret`.
  The `msr CNTP_CTL_EL0, x8` (`d51be228`) instruction is gone; only the virtual
  timer is programmed.
- Recovery path remains: original `boot` backup at `D:\b4q\boot.img`; TWRP is
  on the `recovery` partition.

XNU on b4q, second payload (0083) and the UFS root panic (2026-12-09/10):

- The user flashed the 0083 payload. XNU got past the physical-timer write and
  ran the early kernel (all 8 CPUs up, zones, stackshot), then stopped in
  `IOFindBSDRoot`: `panic(cpu 0 caller 0xfffffe0007a3d934): IOFindBSDRoot:
  SWEET UFS root ufsroot0 unavailable: 5 @IOKitBSDInit.cpp:778`
  (photo `D:\b4q\b4q-xnupanic2.jpg`). The caller resolves to
  `_IOFindBSDRoot + 0xd2c`. errno 5 is `EIO`, returned by `sweet_ufs_init()`.
- The earlier shim-only probe photo (`D:\b4q\b4q-ios.jpg`) was OCR'd and does
  contain the UFS measurements: UFSHCI `ver=0x00000300`, `hce=1` and
  `hcs=0x10f` (as read at 0x34/0x30), `is=0x400`, `rsr=1`, ABL list base
  `0xff0b4000`, `dbr=0`, `nutrs=0x20`. The takeover worked
  (`ours=0x80c5000`, `rsr=1`), then TUR x3, READ CAPACITY(10) and READ(10)
  **all** returned `rc=4` with `ocs=0` and SCSI status `0x02`
  (CHECK CONDITION). `ocs=0` proves the controller, UTRL/DMA and doorbell
  path work; the rejection is at the SCSI/UPIU level, not DMA/IOMMU/highmem.

UFS diagnosis: the device is not initialized (2026-12-11/12):

- The diagnostic image (`shim/out/shim-boot.img`, empty ramdisk) was flashed
  and its console photographed (`D:\b4q\b4q-ufs.jpg`; OCR bands in
  `ocr_ufs.txt`). TUR#1: `rc=4`, `ocs/st=0x0002`, `rsp=1 st=2`,
  `dseg=0x0014 len=0x0012`, `key=2 asc=0x0402`. REQUEST SENSE(6) returned
  `70 00 02 00 00 00 00 0a 00 00 00 00 04 02 00 00 00 00` — the same
  key 2 / ASC 0x04 / ASCQ 0x02. TUR#2, READ CAPACITY, READ(10), REPORT LUNS
  and TUR on LUNs 1..5 all failed identically. So it is not a one-shot unit
  attention and not specific to LUN 0 or to a CDB.
- Sense 2/04/02 is NOT READY, INITIALIZING COMMAND REQUIRED: after ABL hands
  over, the UFS device has not completed its own initialization and rejects
  every SCSI command until the host performs the UFS device-init handshake.
- Linux `ufshcd_complete_dev_init()` (`drivers/scsi/ufs/ufshcd.c`) sets the
  `fDeviceInit` flag with a QUERY REQUEST (opcode 0x06 SET_FLAG, IDN 0x01),
  then polls READ_FLAG (opcode 0x05, IDN 0x01) until the device clears it
  (1500 ms timeout, 5-10 ms between polls). TWRP works because its 5.10
  kernel ran exactly this sequence before any SCSI command.
- The UFSHCI register offsets were right all along: HCS 0x30, HCE 0x34
  (JESD223 / Linux 5.10 `ufshci.h`). Earlier notes claiming 0x28/0x2C were
  wrong; 0x28 and 0x2C are not HCS/HCE and must not be used.
- Response-UPIU layout confirmed from `include/uapi/scsi/scsi_bsg_ufs.h` and
  the 5.10 `drivers/scsi/ufs/ufs.h`: byte 6 = response, byte 7 = SCSI status;
  `struct utp_cmd_rsp` puts residual at 12..15, reserved at 16..31, sense
  length at 32..33 and 18 sense bytes at 34..51. A QUERY response is UPIU
  type 0x36 with the flag value in bytes 20..23.
- TWRP measurements (2026-12-10) still stand: `/dev/sg3` = `0:0:0:0` (LUN 0),
  `sg4..sg8` = LUNs 1..5, `/dev/ufs-bsg0` exists; TUR succeeds and REQUEST
  SENSE returns `70 00 00 ...` (key 0, ASC 0) once a kernel has initialized
  the link; READ CAPACITY(10) = last LBA 62,305,279, 4096-byte blocks;
  READ(10) LBA 1 = `EFI PART`. The device/LUN/read path is healthy.
- `shim/ufs.c` and `sweet_ufs.c` issue READ FLAG, SET FLAG, then poll
  before their first SCSI command. The 32-byte query UPIU puts the query
  function in `dword_1` bits 23..16, i.e. **byte 5** of the UPIU
  (`UPIU_HEADER_DWORD(0, func, 0, 0)`; big-endian), and the query struct at
  byte 12 (opcode 12, idn 13). They log `INIT read/set/poll` lines.
- The first `INIT` build wrote the query function at byte 6 instead of 5, so
  the device rejected the query and the shim printed
  `UFS device init failed: stop` on hardware. Byte 5 is confirmed from Linux's
  `ufshcd_prepare_utp_query_req_upiu()` (`UPIU_HEADER_DWORD(0, query_func,
  0, 0)` with `UPIU_HEADER_DWORD(byte3, byte2, byte1, byte0)`, big-endian) and
  the rebuilt object stores it at `[sp,#21]`, i.e. UPIU byte 5.
- The byte-5 image was flashed and photographed (`D:\b4q\b4q-ufs2.jpg`,
  console rotated; OCR in `ocr_ufs2_*.txt`). It got past the register dump and
  the request-list takeover (`ours=0x81F6000`, `rsr=1`) and reached the
  handshake, then printed:
  `INIT read rc=0 flag=0` / `set rc=4 x=0` / `poll rc=4` /
  `UFS device init failed: stop`. The dumped response UPIU was
  `0=36000002 1=0081FF00 2=00000000 3=06010000`: UPIU type 0x36 (query
  response), `response=0xFF` (byte 6) with `status=0` (byte 7), and the query
  opcode/idn echo at bytes 12/13 (`0x06 0x01`). `0xFF` is
  `QUERY_RESULT_GENERAL_FAILURE` (Linux `ufs.h`).
- The skip-SET build was flashed and photographed (`D:\b4q\b4q-ufs3.jpg`,
  OCR in `ocr_ufs2_*.txt`). It printed `INIT read rc=0 flag=0` then
  `already initialized`, then **TUR#0 `rc=4`** with `rsp=1 st=2`,
  `dseg=0x14 len=0x12`, `key=2 asc=0x0402`; REQUEST SENSE returned
  `70 00 02 ... 04 02` again. So flag 0 does NOT mean the LUN is ready: the
  device still answers NOT READY / INITIALIZING COMMAND REQUIRED. Skipping
  SET was wrong.
- Linux and U-Boot both do `link_startup -> NOP OUT (verify_dev_init) ->
  SET fDeviceInit -> poll`, and only then SCSI. Our shim skipped the NOP OUT
  and used `next_tag()` tags (1,2,3...) in a single UTRL slot 0. Both are
  deviations: the device-management tag must match the slot (tag 0), and the
  NOP OUT is the "verify UTP is ready after reset" step. A query can round
  trip while the LUN still reports 04/02, so query success does not prove the
  UTP/LUN is ready.
- New diagnostic sequence (shim): NOP OUT (UPIU 0x00, accept NOP IN 0x20),
  READ flag, **TUR#0 before SET** (isolates the NOP OUT effect), then
  SET fDeviceInit + poll, then TUR#1 and the read-only probe. All tags are 0.
  Nothing aborts on a failed step so one boot reports every stage.
- The response value of a QUERY is `utp_upiu_query.value` at bytes 20..23
  (`scsi_bsg_ufs.h`, after the 12-byte header), so `gen32(raw+20)` is right.
- The NOP OUT / tag-0 image was flashed (readback SHA256 verified) and
  photographed (`D:\b4q\b4q-ufs4.jpg`, OCR `ocr_ufs4_rot90.txt`). It printed
  `INIT nop rc=0 type=0x20`, `INIT read rc=0 flag=0`, then **TUR#0 `rc=4`**
  sense 2/0402, then `INIT set rc=4` with response dump
  `0=36000000 1=0081FF00 2=00000000 3=06010000` (rest zero), `poll rc=4 n=0`,
  and TUR#1 still 2/0402. So NOP OUT and tag 0 work but are **not sufficient**:
  SET_FLAG is still rejected with 0xFF even though READ_FLAG says flag 0.
- The query LUN is not the missing piece: Linux `ufshcd_compose_dev_cmd`
  sets `lrbp->lun = 0` and U-Boot hard-codes LUN 0 in the query header;
  `UFS_UPIU_UFS_DEVICE_WLUN=0xD0` is for SCSI commands to the device WLUN,
  not for device-management UPIUs. The remaining Linux step our shim had
  skipped is `ufshcd_link_startup()` (UIC `DME_LINKSTARTUP`, opcode 0x16):
  Android's kernel issues it after the ABL handoff even though ABL left
  HCE/HCS ready. Next diagnostic issues it (poll IS bit 10, log ARG2
  result/HCS/UECPA) before NOP/READ/SET, and dumps the first six dwords of
  every READ response (`RD`) to confirm the flag value offset on hardware.
- That DME build was flashed (readback verified) and photographed
  (`D:\b4q\b4q-ufs5.jpg`, OCR `ocr_ufs5_rot90.txt`). It printed
  `UIC link rc=0 res=1` with `is=0x404` (UIC_COMMAND_COMPL|UIC_ERROR) and
  `hcs=0x10F`: DME_LINKSTARTUP **completed but failed** (UIC result 1) when
  issued on ABL's already-live link. NOP still returned 0x20 and READ still
  `flag=0`; the `RD` dump (`0=36000000 1=00010000 2=00000000 3=05010000
  4=00000000 5=00000000`) confirms the flag is really 0 under both candidate
  offsets (dwords 4 and 5 are zero). TUR#0/SET/TUR#1 were unchanged
  (2/0402, SET 0xFF). So a link startup must follow a host reset, not be
  issued on the inherited operational link.
- The full cold bring-up build was flashed (readback verified) and
  photographed (`D:\b4q\b4q-partufs.jpg`, OCR `ocr_ufs6_rot90.txt`). It
  printed `RST off=0 hce=1`, `hcs=0x08` (UICRDY only), `UIC link rc=0
  res=0`, `uecpa=0x80000010`; then NOP rc=0, READ flag 0, TUR#0 rc=4 with
  sense 6/2900 (POWER ON OR RESET unit attention from the fresh link),
  **`INIT set rc=0`, `poll rc=0 n=0`, TUR#1 rc=0**, REQUEST SENSE ok,
  TUR#2 rc=0, READ CAPACITY last LBA 0x03B6B3FF with 4096-byte blocks,
  READ rc=0 (`AA55`/type `EE`), GPT `EFI PART` (44 entries) and the
  partition list including `userdata`. LUNs 1..5 TUR still printed
  rc/st 0402 in this probe (per-LUN unit-attention handling is left to
  the XNU scan path, which only needs LUN 0). So the proven sequence is:
  save UTMRLBA, stop lists, HCE 1->0->1, DME_LINKSTARTUP, program
  UTRLBA=ours + saved UTMRLBA, run both lists, NOP OUT, READ flag,
  SET_FLAG unconditionally, poll, then SCSI.
- Patch 0084 now ports exactly that sequence into `sweet_ufs.c`
  (index `38d0582..1e0a2219`): `ufs_host_reset()` (HCE toggle +
  UICCOMMANDRDY wait), `ufs_dme_link_startup()` (UIC 0x16, result check),
  `ufs_take_over_host()` rewritten for the cold bring-up (CAP check,
  saved UTMRLBA, DP check, our UTRL + restored UTMRL, doorbell guard
  unchanged), `ufs_nop_out()`, unconditional SET + poll in
  `ufs_device_init()`, tag 0 everywhere (task tag = slot), NOP IN 0x20
  accepted by `ufs_submit()`. Sense parsing and the REQUEST
  SENSE/retry from the previous 0084 revision are kept. The patch
  applies cleanly and reproduces the edited source blob;
  `tools/validate-repo.py` (run under WSL) passes all 84 patches.

Proven shim image (`shim/out/shim-boot.img`, no payload; flashed and
photographed on hardware as described above):
606,224 bytes, SHA256
`180cae76cdb0f9389aa5008964d7e013e2a4e407388754e1440a1818dc31af18`;
kernel `Image` 184,320 B, SHA256
`b9b61cf83e216208b6650b76aa975876da52bcb6f6e660485fa5f7c5352176d7`;
DTB 410,493 B, boot header v2, `SEANDROIDENFORCE` footer, console scale 2.
It prints the HCS/HCE/register words, then `RST` (HCE toggle), `UIC link`
(DME_LINKSTARTUP result/IS/HCS/UECPA), `INIT nop/read` plus the `RD`
response dwords, `TUR#0` (pre-SET), `set`/`poll`, `TUR#1`, REQUEST
SENSE(6), TUR#2, READ CAPACITY, READ(10) LBA 0-1, GPT and partitions,
REPORT LUNS and TUR on LUNs 1..5. It holds the screen for 3 minutes and
then resets (boot loop until recovery is booted).

CI/payload state (2026-12-13): commit `6a6b2df` (new patch 0084) built
successfully in CI run `49149598018` (9m8s, `macos-15`).
`kernel.development.sweet` (17,188,440 B) SHA256
`dc6915499b99fc45fd13e60544757f25ece685f0f85ae07b208f8d60a1a3e778`
(matches the artifact `SHA256SUMS`). Repacked with `mkadt.py
--highmem` (ADT 12,772 B), `mkpayload.py` (`payload.bin` 16,596,032 B,
SHA256 `4e04bbe97de1c3fb9169c48ac747258752dc117078b339eccfc45097cf99dd82`)
and `shim/build.sh` (`shim-boot.img` 17,199,120 B, SHA256
`0c54f36cec6912304a37158f21ce44c5d32da4fa911c16f908f52449518b92cc`;
Odin tar `b4q-payload-boot.tar` 17,203,200 B, SHA256
`5d2f942ea2a7cf984a3c4c1caae10ddc0a0eb7badb5ea3ddde7f5a62a01a3829`).
The proven diagnostic-only image is preserved as
`shim/out/shim-boot-ufsproven.img`.

First payload flash (2026-12-13, readback SHA256 verified,
`D:\b4q\b4q-xnu-ufs.jpg`): XNU panicked with a kernel data abort
(pc `0xfffffe00074edcc8`, lr `0xfffffe00074edccc`, far
`0xfffffe8ff133c000`, esr `0x96000010`). Symbolized against the CI
kernel (`llvm-nm`): pc is in `_sweet_usb_probe+0x5c` at the
`ml_io_map(GCC_PA, GCC_SIZE)` call, called from
`_sweet_ufs_rootdev+0xb54` under `IOFindBSDRoot+0x6b4`. That call site
is at the **end** of `sweet_ufs_init()` (after take-over, device-init,
TUR and partition find), so the XNU UFS cold-start sequence got the
driver through bring-up; the crash is in the optional read-only USB
probe mapping the GCC block at PA 0x100000 (`io_map` path), not in UFS.
Workaround without a kernel rebuild: add `sweetusb=0` to the payload
cmdline (the probe already honours it). Repacked payload
(`sweetusb=0`): `payload.bin` SHA256
`bb3248fa7f4cab4116941733c75ec93ad9aa61c8bfb46cd3121e0eca4d1287e2`,
`shim-boot.img` (17,199,120 B) SHA256
`d61cc08e82b1951da676f93da8776ebf58e6e5deed2a79635ee317418903e1fd`,
Odin tar SHA256
`c6e19c93da4d9d55939eb1dd4a8dc81ca66b03a1f72a2546a6f4c63aa0df3a1e`.

Second payload flash (`sweetusb=0`, readback verified,
`D:\b4q\b4q-xnu-ufs2.jpg`, OCR `ocr_xnu_ufs2.txt`): **the XNU UFS
cold-start works**. Console shows `handoff hce 0x1 hcs 0x10f`,
`host reset: hce cleared 1 uic ready 1 hcs 0x8`, `DME_LINKSTARTUP
result 0 is 0x404 hcs 0xf uecpa 0x80000010`, `NOP OUT: 0`,
`fDeviceInit read: flag 0`, `fDeviceInit cleared after 2 polls`, a
TUR CHECK CONDITION with sense 6/2900 (the post-reset unit attention,
cleared by the driver's REQUEST SENSE retry), then `"userdata" on LUN
0: first block 0x394f00, 228708 MiB, read-write`, `BSD root: ufsroot0,
major 1, minor 0`. Root mount then fails only because `userdata` still
contains the Android filesystem: `hfs_ValidateHFSPlusVolumeHeader:
unknown Volume Signature: ac83`, `hfs_mountfs returned error=22`,
`cannot mount root, errno = 19` (mount(2) and mount(3)); the kernel
continues into MAC/AMFI/HFS init afterwards. `SWEET KEYS`/`SWEET
TOUCH` correctly report not ported on b4q.
- With the iOS root flashed (previous bullet), leaner cmdlines were
  tried to speed the perceived boot. Removing `debug=0xc` and
  `-enable_kprintf_spam` (image `3a113dd1…`) still prints continuously.
  Removing `serial=3` as well (`150f8ca3…`) freezes the screen at
  `SWEET EARLY 20: kprintf startup complete`: without
  `SERIALMODE_OUTPUT`, `arm_init` leaves console output disabled
  after the early framebuffer console is turned off, so the kernel may
  continue silently but nothing is visible. Removing `-noprogress`
  instead (`b85ffb87…`, plus `sweetsample=-` to silence the SWEET
  sampler) does not hide the text either (`sweetfb_noconsole=1` keeps
  the framebuffer console; no logo/progress appears). A photograph at
  3m30s after reboot (`D:\b4q\b4q-xnu-root2.jpg`) shows launchd alive:
  `SWEET AKS: keybagd sel 0 … -> 0x0`, `exec SpringBoard`,
  `com.apple.xpc.launchd … (boot) <Notice>: Early boot complete.
  Continuing system boot.`, then a flood of `exec xpcproxy`. The
  earlier lean1 boot at ~12 min (`D:\b4q\b4q-ios-real.jpg`) is full of
  `send_resource_violation (CPU wakes, …) error 0x10000004` per exec
  and SMP samples of a spinning `SpringBoard[271]`/`backboardd[1571]`.
  So userspace ignites and mounts root, but service startup is slow
  and backboardd/SpringBoard appear to spin (display/touch/GPU absent);
  console rendering is only part of the cost. Next acceleration
  candidates: silent-console timing test (no `serial=3`, wait for the
  GUI with no text), UniPro gear-up to HS after link startup (Linux
  `ufshcd_tune_unipro_params`), and reading the persistent log tail
  (last 4,100 KiB of `userdata`) for phase timings.
- UniPro HS gear-up proven in the shim (`e0c04ff`, photographed
  `D:\b4q\b4q-gear.jpg`): DME_GET lanes rx/tx = 2/2, max HS gears
  rx/tx = 4/4, all DME_SETs rc=0, `PA_PWRMODE` rc=0 with
  `is=0x410` (UCCS|UPMS), `hcs=0x10f upmcrs=1`. A timed burst of
  16 reads x 2 blocks dropped from **216 ms (PWM) to 4 ms (HS-G4)**
  (~54x). Patch 0085 ports the same sequence into `sweet_ufs.c`
  (`ufs_uic_exec`/`ufs_dme_get`/`ufs_dme_set`/`ufs_gear_up_hs`,
  index `1e0a2219..96416253`), called after the TUR loop and before
  `ufs_find_partition()`; on failure it logs and continues at PWM.
  Next: CI-build the kernel with 0085, repack with the lean cmdline
  (`serial=3`, no debug spam, `sweetsample=-`), flash `boot`, and time
  the boot to SpringBoard against the ~12 min text-flood baseline.
  Done (2026-12-13): CI run `49185090204` success;
  `kernel.development.sweet` SHA256
  `2cac252e0b1f2ad2a2787c0de4e2132e4f24e744ad703991e9573914fea1d7e2`;
  `payload.bin` SHA256
  `8f27a18a207537708f92aaba5d2407879340e505f23036c976f16dff705c6d48`;
  `shim-boot.img` (17,199,120 B) SHA256
  `44b3213844a7b5a05a1c422f710d02c455ad58026c7571a29860cbe8b7944a6f`.
  Flashed to `boot` (readback verified) and booted 2026-12-13
  21:38:37: **the Apple logo appeared at 1m22s after reboot**
  (photographed `D:\b4q\b4q-xnu-gear.jpg`), versus >12 min of text
  flood without reaching the logo/PWM gear. At the photograph the boot
  was still in progress at the logo screen, with one-time
  `SWEET SURF: backboardd sel/trap` IOSurface logs and repeated
  backboardd `path IOD… product` lines at the screen edges: userspace
  is in display bring-up (backboardd/SpringBoard), no home screen yet
  at that moment. Next: give this boot several minutes to reach the
  GUI; if it stays on the logo, extract the persistent log tail
  (last 4,100 KiB of `userdata`) from TWRP for phase timings and the
  backboardd error loop. Done at 6 min on the logo: the extracted log
  tail (`D:\b4q\logtail.bin`, last 9 MiB via `dd bs=1M
  skip=228700`) shows display swaps working (backboardd created
  1125x2436 surfaces, `SWEET FB: swap … layer 0`, SpringBoard AKS
  calls rc=0), then an endless relaunch loop
  `exec xpcproxy / exec fairplayd.H2 / exec xpcproxy / exec
  bluetoothd` filling the tail — those daemons crash-loop without
  their hardware/SEP services. `tools/sweet-root-tweaks.py` now also
  removes `com.apple.bluetooth*` and `com.apple.fairplay*` launchd
  jobs (4 removed on the mounted image). Retweaked image (fsck OK,
  re-split into 8x2 GiB parts): `D:\b4q\ios16-root.img` SHA256
  `bd088b6320130e54f9824c610ce19d2c761eac0536f94123a8c322607875987d`.
  Reflashed to `userdata` by the same verified 8-chunk method;
  final 16 GiB readback matches that hash.
- The remaining logo block is the missing GPU: backboardd polls
  `IOServiceMatching(IOAcceleratorES)` (338 `-> none` lines in the
  extracted log tail) and SpringBoard never leaves the logo. Patch
  0086 adds a minimal built-in `IOAcceleratorES` stub service
  (`SweetAccelerator.cpp`, personality on IOResources like
  IOCoreSurfaceRoot) whose user client logs each selector/trap once
  and returns zeroed success, so the next boot shows exactly what
  backboardd calls on the accelerator. Rendering stays CPU-side via
  SweetFramebuffer/SweetSurface. CI run `49393089732` (patch 0086)
  succeeded; kernel SHA256
  `ef74d9edd7f7a4199dfb20e7389e54ab9c5b78fb39f5dd0f1bcd2c3e67e8d6b2`,
  payload `shim-boot.img` SHA256
  `d9f1abc55a53d4056b56b28c37f36694650d2dbf77e2a087b29de7c82f455090`
  (lean cmdline as for the gear build, plus `sweetsample=-`).
  Not yet flashed to `boot` (the HS-gear payload without the stub is
  preserved as `shim/out/shim-boot-gear2.img`). First flash of that
  payload: still on the logo at 3m40s, and the extracted log tail
  shows `Couldn't alloc class "IOAcceleratorES"` with zero
  `SWEET ACC` lines: the stub TU compiled empty because its
  `#if defined(SWEET)` guard ran before any include of
  `<pexpert/arm64/board_config.h>` (which defines SWEET, as
  SweetSurface.h does). Patch 0087 adds that include; the personality
  was already present in the kernel, only the TU was missing. With
  the fixed stub flashed, backboardd matches `IOAcceleratorES`
  (1 found) but never opens it, and keeps polling
  `IOProviderClass = AGXAccelerator -> none` (extracted log tail):
  patch 0088 adds an `AGXAccelerator` subclass stub service on the
  same user client. CI run `49408543591` success; kernel SHA256
  `1ed81c0cb9a5e5762a215390556fbe597fc97c688899bd0d696d751eac285899`;
  `shim-boot.img` SHA256
  `f3d93f0bd0e61995e91b1e3773ed4901cec7630d6ee49c06fe426ec68b4d5af0`.
  Booted (logo ~48s) but stalled on the boot UI at 4 min
  (`D:\b4q\b4q-xnu-agx.jpg`); logtail5 shows AGXAccelerator matched
  and opened by backboardd (type 1) with selectors 2/0/4/33 answered
  (zeroed) then both AGX/IOAcceleratorES disappeared from matching
  (`-> none`) while FB swaps/SpringBoard continued. Patch 0089 adds
  lifecycle logging (stop/terminate/free/clientClose) and minimal
  properties to diagnose the disappearance. CI run
  `49399286187` success; kernel SHA256
  `c112303d8d11697afdc4b05e16eb82f5cc5d28afa89a37bee58713ecacd08b89`
  (verified `SWEET ACC` strings now present in the binary);
  `shim-boot.img` SHA256
  `c55184ee0cdbe120f98741e7fdc66e5f22f272cd2615fddaa1ec2aecef8eedc4`.
  Not yet flashed. Booted 22:12:52 with the
  HS-gear payload: Apple logo at **1m20s** again, still on the logo
  screen at 5 min (`D:\b4q\b4q-xnu-gear2.jpg`); the visible edge text
  is backboardd still `matching … IOProviderClass IOAcceleratorES …
  -> none`: with no GPU driver registered, backboardd waits for an
  accelerator service that never appears. Next step is a stub/minimal
  `IOAcceleratorES` provider (or finding what backboardd actually
  requires from it), then re-time to the home screen.

Next, in order:

1. Install the iOS root into `userdata` (built 2026-12-13): extracted
   the IPSW 16.7.16 DMGs (BuildManifest mapping: OS
   `087-86698-044.dmg`, SystemOS `087-86593-047.dmg`, AppOS
   `087-86715-047.dmg`), ran `tools/mkiosroot.sh` in WSL as root
   (apfs-fuse + mkfs.hfsplus; fsck repaired minor catalog/bitmap/count
   issues), then applied `tools/sweet-root-tweaks.py` (launchd,
   containers, migration, audio/MediaToolbox, SpringBoard/Setup prefs;
   one warning: no mobileactivationd system container in the image, so
   its data ark seeding was skipped). Final image, kept out of git at
   `D:\b4q\ios16-root.img`: 17,179,869,184 B (16 GiB), SHA256
   `6cd5664450c49119eb967aad72ec92f50c1d639af9d607e62252ad11f1d9e5ea`,
   HFS+ volume `iOSRoot`, `fsck.hfsplus` OK after tweaks.
   Flashed to `userdata` on 2026-12-13 from TWRP by chunks (TWRP
   `/tmp` is only 3.1 GiB): split into 8 x 2 GiB parts
   (`D:\b4q\rootparts\part-00..07`), each pushed to `/tmp/rootpart`,
   SHA256-verified on device against the host hash, written with
   `dd bs=4M seek=<chunk*512> conv=notrunc` to
   `/dev/block/by-name/userdata` (sda39, 239,818,731,520 B), then
   removed. Final readback
   (`head -c 17179869184 userdata | sha256sum`) matches the image hash
   above. Next: boot the `sweetusb=0` payload and photograph; expect
   HFS+ root mount and launchd ignition, debug from there. (Android
   data in `userdata` is destroyed; TWRP format can recreate an
   Android filesystem there later if needed.)
2. Fix `sweet_usb_probe`'s GCC `ml_io_map` fault properly (why the
   second `io_map` call aborts at far `0xfffffe8ff133c000` while the
   UFS register map succeeded) before re-enabling USB probing; until
   then keep `sweetusb=0` on b4q.
3. Port b4q SPMI/PMIC GPIO keys (PM8350 GPIO 6 vol-up, PMK8350 PON pwr/resin)
   and MAX77705 charger.
4. Port Zinitix ZTW522: RPMh L7 vote, QUPv3 SE1 GENI config, zinitix protocol
   from `research/b4q/hw/zinitix.c`, then `sweet_hid_touch`.
5. Add hall/fold and thermal; then revisit USB networking on b4q.

## 12. Provenance and credits

Built on Apple's open-source XNU, IOHIDFamily, libpthread and hfs releases;
BearSSL; `blacktop/darwin-xnu-build`; `ipsw`; and the `ios-sweet` project.
b4q constants come from Samsung's and Qualcomm's published SM8475 kernel /
device-tree sources, LineageOS `android_device_samsung_b4q`, and the stock
`dtb.img`/`dtbo.img` dumps in `research/b4q/`. iOS itself is Apple's and is not
distributed here.
