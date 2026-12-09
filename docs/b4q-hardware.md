# b4q hardware facts used by this port

Everything here is taken from the live b4q device trees or the published
SM8475/Samsung sources, not from the `sweet` project. The files in
`research/b4q/` are the decompiled stock artifacts:

- `dtb.img` (2,128,929 bytes): five concatenated FDT blobs. Blob 0
  (`b4q-main.dtb`, 410,493 bytes) is the SoC base tree.
- `dtbo.img` (5,643,666 bytes): ten overlays. Overlay 0 is the full board
  configuration (`overlay-00-id00000000-rev0.dts`).
- `hw/stmfts.c`, `hw/zinitix.c`: the real touch drivers shipped for b4q
  (Zinitix is the primary panel).

## Memory

The base tree's `/memory` node is empty (`reg = <0 0 0 0>`); ABL fills it at
boot. `/proc/iomem` from TWRP on the device shows the upper DDR bank at
`0x8_00000000` (32 GiB), **not** at 4 GiB. The port manages a clean slice of
that bank:

| | |
| --- | --- |
| High System RAM | `0x800000000..0x97fffffff` (with reserved carve-outs) |
| Clean managed range | `0x840000000..0x93d6cffff` |
| Managed base | `0x840000000` |
| Managed size | `0xfd400000` (~3.96 GiB) |
| ADT `dram-base` / `dram-size` | `0x840000000` / `0xfd300000` (top 1 MiB of the `0xfd400000` window reserved for the panic log) |

The reserved high carve-outs start at `0x93d6d0000`, so the managed window
stops below them. Keeping XNU in this clean high range avoids the Qualcomm
low-bank carve-outs (hyp, TZ, ADSP/CDSP, modem, splash, SMEM). The phone has
8 GiB; the rest of the high bank is not used by XNU yet.

## Interrupt controller and timers

From `/soc/interrupt-controller@17100000`:

| | |
| --- | --- |
| GICD | `0x17100000`, 64 KiB |
| GICR | `0x17180000`, 2 MiB |
| GICR per-PE stride | `0x40000` |
| GIC ITS | `0x17140000`, 128 KiB |
| Timer | `arm,armv8-timer`, 19.2 MHz (`0x124f800`) |

The base tree lists the timer PPIs as `<1 13>, <1 14>, <1 11>, <1 12>`
(secure physical, non-secure physical, virtual, hypervisor). TrustZone owns
Group 0, so the kernel takes the virtual timer as Group 1 IRQ:

- PPI 11 → **INTID 27** (`SWEET_VTIMER_INTID`)
- PPI 14 → **INTID 30** (physical timer, if used)

`sweet` used INTID 19/18; those values are wrong for b4q.

## CPUs

`/cpus` has eight `qcom,kryo` nodes with `enable-method = "psci"` and
`capacity-dmips-mhz` 0x400 / 0x8cd / 0x952:

| CPU | MPIDR (Aff1) | Cluster |
| --- | --- | --- |
| 0–3 | 0x000–0x300 | 4× Cortex-A510 |
| 4–6 | 0x400–0x600 | 3× Cortex-A710 |
| 7 | 0x700 | 1× Cortex-X2 |

PSCI is `arm,psci-1.0`, `method = "smc"`. All cores are exposed as one
homogeneous SMP cluster; `SWEET_SMP_MAX_CPUS` is 8.

## Storage

`soc/ufshc@1d84000` (`compatible = "qcom,ufshc"`):

| | |
| --- | --- |
| UFS host | `0x1d84000`, 0x3000 |
| ICE | `0x1d88000`, 0x8000 |
| HWKM | `0x1d90000`, 0x9000 |
| PHY | `0x1d80000` (via `phys`) |
| Interrupt | GIC SPI 0x109 |
| DMA | `dma-coherent`; 2 lanes per direction |

The node is `status = "disabled"` in the base tree because ABL leaves UFS
initialized; the shim/XNU driver takes it over. The iOS root is written to the
`userdata` partition.

## Display

| | |
| --- | --- |
| Continuous splash | `cont_splash_region` at `0xb8000000`, size `0x2b00000` (overlay `fragment@31`, not the base tree) |
| Inner panel | 1080×2640 (`0x438`×`0xa50`), 32 bpp, stride 4320 |
| Cover panel | 260×512 (`0x104`×`0x200`) |
| Panel names | `B4_S6E3FAC_AMF670BS01` (inner, 0x438×0xa50), `B4_S6E36W3_AMB190ZB01` (cover, 0x104×0x200) |

iOS is told it has an iPhone X panel, 1125×2436. The present path crops the
1125-wide logical image to 1080 and letterboxes it vertically: 2436 rows are
centred in 2640, leaving 102 black rows top and bottom. `sweetfb_native=1`
presents the real 1080×2640 size instead.

## Touch

From overlay fragment 70 (`qupv3_se1_i2c`):

| | |
| --- | --- |
| Controller | Zinitix ZTW522 (`zinitix,ztw522`) |
| Bus | QUPv3 SE1 I²C, `soc/i2c@984000` |
| Address | `0x20` |
| IRQ | TLMM GPIO 11, active low |
| AVDD | PM8350C L7 (`pm8350c_l7`) |
| Firmware | `tsp_zinitix/ztw522_b4.bin` (Samsung firmware partition) |

`sweet` used a Goodix GT9896 on SE7 (`0x994000`) with PM6150L L11C. That driver
does not apply to b4q. Patch 0082 skips it on b4q and logs that the Zinitix
driver is not ported; the remaining input work is in `NOTES.md`.

The Zinitix protocol (from the real `zinitix.c`) is 16-bit little-endian
registers with a write-then-read I²C transfer. A report is read from register
`0x0080` (`status` u16, `finger_mask` u8, `timestamp` u8, then five 8-byte
`point_coord` entries; `sub_status` bit 0 = contact exists, bits 1–3 = down /
move / up). Initialisation is write `0x0000` (SW reset), write `0x00f0` = 0, set
resolution/mode, write `0x00f0` = 1, then clear the interrupt with command
`0x0003`; clearing after every report is mandatory.

## Power, keys and charger

| Function | Hardware |
| --- | --- |
| PMIC arbiter | `qcom,spmi@c42d000`, regs `0xc42d000`+0x4000, `0xc400000`+0x3000, `0xc500000`+0x400000, `0xc440000`+0x80000, `0xc4c0000`+0x10000 |
| PON / power key | PMK8350 `pon_hlos@1300` (`qcom,pm8998-pon`), SPMI SID 0; `qcom,pmk8350-pwrkey`, `linux,code = 0x74` |
| Volume down / resin | PMK8350 `resin` (`qcom,pmk8350-resin_flex`), `linux,code = 0x72` |
| Volume up | PM8350 PMIC GPIO 6 (`pinctrl@8800`, SPMI SID 1), active low (`gpio_keys/vol_up`). Not a TLMM pin; patch 0082 does not poll it |
| Charger / fuel gauge | MAX77705 at I²C `0x66` (SE15, `soc/i2c@880000`), IRQ PM8350C GPIO 5 (`0x0e` phandle) |
| Vibrator | MAX77705 vibrator |
| Hall / fold | `hall_ic/flip`, TLMM GPIO 0xa9 (169), active low, 50 ms debounce |

`sweet` read the PM6150/PM6150L SPMI blocks at `0x0c440000`/`0x0e600000`.
Those addresses are not the b4q PMIC layout; the current tree still contains
those drivers and they must be replaced before enabling input on hardware.

## Other useful addresses

| Block | Address |
| --- | --- |
| TLMM (pinctrl) | `0xf000000` |
| USB3 DWC | `0xa600000` |
| IMEM restart reason | `0x146aa65c` (`restart_reason@65c`) |
| RPMh / RSC | `0x17a00000` |
| PSCI | `arm,psci-1.0`, `smc` |

There is no `pshold` node; reset goes through PSCI `SYSTEM_RESET` or the IMEM
restart reason. The shim writes `0x77665500` to `0x146aa65c` to reboot to the
bootloader (same mechanism as `sweet`, different address).

## Boot image

- Android boot image header v2, 4096-byte pages.
- `BOARD_BOOTIMAGE_PARTITION_SIZE = 104857600` (100 MiB).
- Samsung's bootloader does not implement `fastboot boot`; the image must be
  flashed to the `boot` partition (Odin AP tar or Heimdall `--BOOT`).
- The stock `dtb.img` blob 0 is appended to the image; ABL passes its live
  (patched) DTB to the shim in `x0`.
