# iOS 16 on Galaxy A30s (SM-A307FN) — work in progress

Port of iOS 16.7.16 (iPhone X userland, build 20H392) to the **Samsung Galaxy
A30s (SM-A307FN, Exynos 7904)**, following
[tlfares/iOS16-on-A40](https://github.com/tlfares/iOS16-on-A40) and
[dipa-studio/ios-sweet](https://github.com/dipa-studio/ios-sweet).

The current target is **4 KiB pages on a Cortex-A53** (single core). The A40
build instead uses 16 KiB pages and Cortex-A73 cores; 16 KiB/A73 support on
the A30s is not enabled here. A reported 4 KiB test reached early AMFI output
on the phone, but an eMMC-mounted root filesystem and iOS userspace have
**not** been demonstrated on the A30s yet. Treat the eMMC/root path and
install steps below as experimental and ported from A40; do not flash without
verifying your backup and getting explicit approval for the hardware test.

## Device and safety notes

- Target: **SM-A307FN** with unlocked bootloader, TWRP, and ADB. Other A30s
  variants are untested.
- Writing the iOS root image overwrites the **userdata** partition
  (`/dev/block/mmcblk0p32`): **all Android data is erased**. Back up `boot`
  and `userdata` from TWRP first.
- To return to Android, restore your `boot` backup and restore/format data in
  TWRP. Verify the recovery path and backup before flashing.
- Building the full iOS root image needs **macOS 13+** (Xcode command line
  tools, Python 3, `hdiutil`, `newfs_hfs`). The root image contains Apple
  software and is not distributed here; build it from Apple's IPSW yourself.

## Build and kernel

The kernel build is described in [xnu/README.md](xnu/README.md). GitHub
Actions builds XNU from the pinned XNU source plus upstream sweet patches
0001-0081 and the A30s patches in `xnu/patches/`.

For the A30s payload, use the verified CI kernel with the A30s ADT:

```bash
python3 tools/mkadt-a30s.py a30s.adt
python3 tools/mkpayload.py xnu/out/kernel.development.sweet a30s.adt payload.bin --cmdline \
  'debug=0xc serial=3 -noprogress cpus=1 keepsyms=1 rd=ufsroot0 ufsroot=userdata ufsrw=1 rootrw=1 unentitled_ios_sim_launch=1 ignition_level=1 wdt_test=no_user_checkin launchd_unsecure_cache=1 wdt=-1 sweetusb=0 sweetbattery=0 sweetfb_hz=30'
```

Build the Android boot image with the shim as described in
[xnu/README.md](xnu/README.md). For the first (fixer) boot, add
`launchdsuffix=a30sfix` to the payload command line.

## Root image and first-boot fixer

The A40 root workflow is ported to A30s names. The current diagnostic root
image uses the alternate iPhone X iOS 16.7.15 (20H380) IPSW; this is a
userland test, while the project's original baseline is 16.7.16:

1. Download the three matching DMGs from Apple's iPhone X 16.7.15 (20H380)
   IPSW (`087-86698-041.dmg` = OS, `087-86593-044.dmg` = SystemOS cryptex,
   `087-86715-044.dmg` = AppOS cryptex) with `tools/remotezip.py`:

   ```bash
   IPSW=https://updates.cdn-apple.com/2025FallFCS/fullrestores/047-95808/6C93B138-CA05-438D-BBFC-7B024409B5E6/iPhone10,3,iPhone10,6_16.7.15_20H380_Restore.ipsw
   mkdir ipsw
   for f in 087-86698-041.dmg 087-86593-044.dmg 087-86715-044.dmg; do
     python3 tools/remotezip.py "$IPSW" "$f" ipsw
   done
   ```

2. On macOS, build the root image. Owners/modes are recorded in
   `/a30sfix.manifest`; `/usr/appleinternal/sbin/launchd.a30sfix` (built from
   `fixer/a30sfix.c`) is installed into the image:

   ```bash
   python3 tools/mkroot.py ipsw/087-86698-041.dmg ipsw/087-86593-044.dmg \
     ipsw/087-86715-044.dmg root.img 16
   ```

3. After an explicitly approved hardware test and with a verified backup:
   write `root.img` to userdata (`/dev/block/mmcblk0p32`) from TWRP. Boot the
   boot image whose payload has `launchdsuffix=a30sfix` once. The fixer runs as
   PID 1, applies the manifest, syncs, and halts (`RB_HALT`).
4. Boot the normal boot image (without `launchdsuffix`). The normal command
   line is the one shown above. Root mounting relies on patches 0001-0081 plus
   patches 0082-0089 (`a30s_blk.c` + `sweet_ufs.c`, `rd=ufsroot0`,
   `ufsroot=userdata`).

`tools/mka30sroot.sh` is a separate minimal Linux diagnostic HFS+ root builder
and does not produce the full iOS root image.

## Debugging on the phone

- Kernel panics are drawn on screen.
- The persistent console log (upstream patch 0047) lives in the last 4 MiB +
  4 KiB of userdata. From TWRP/recovery ADB:

  ```bash
  tools/sweet-log-pull.sh log.txt
  ```

  The equivalent manual read uses `mmcblk0p32` and `tools/sweet-log.py`.
- Do not enable experimental writes to Android userdata or flash images
  without explicit approval.

## How it works (short)

- **Boot**: the A30s shim loads the separately built XNU `SWEET` kernel and
  its ADT; S-Boot leaves the eMMC controller and card in a usable state.
- **Interrupts**: GIC-400 (GICv2) support from patch 0082; the A30s uses a
  4 KiB-page Cortex-A53 kernel (patches 0083/0084) and the early framebuffer
  console (0085).
- **eMMC**: patch 0088 adds `bsd/dev/a30s_blk.c` (polled PIO DW-MMC using the
  S-Boot handoff state and 64-bit FIFO) and integrates it into upstream
  `bsd/dev/sweet_ufs.c`. The ADT's SOC-relative `dwmmc0` register window
  (`0x12500000`) is translated with `pe_arm_get_soc_base_phys()` to
  `0x13500000`. `ufs_find_partition()` selects the GPT partition named by
  `ufsroot=` (default `userdata`) with 512-byte sectors, exposes
  `ufsroot0`/`rufsroot0`, and bounds writes to that partition (`ufsrw=1`,
  `rootrw=1`). Patch 0086 retains the opt-in read-only register snapshot
  (`emmcprobe=1`); patch 0089 adds root-selection/mount diagnostics.
- **Root without root on macOS**: `tools/mkroot.py` builds the HFS+ image as
  a normal user; `launchd.a30sfix` applies `/a30sfix.manifest` on the fixer
  boot (`launchdsuffix=a30sfix`).

See [docs/EMMC_BRINGUP.md](docs/EMMC_BRINGUP.md) for the controller/root
bring-up state and safe implementation sequence.

## Credits

- [tlfares/iOS16-on-A40](https://github.com/tlfares/iOS16-on-A40): the
  Exynos 7904/A40 eMMC, root-image, fixer, and `sweet_ufs.c` integration this
  port follows.
- [dipa-studio/ios-sweet](https://github.com/dipa-studio/ios-sweet): the iOS
  16 bring-up this is built on (kernel patches and root tooling).
- Apple's open-source XNU (APSL 2.0) and
  [blacktop/darwin-xnu-build](https://github.com/blacktop/darwin-xnu-build).

iOS is Apple's software: nothing from Apple's IPSW is in this repository. Use
at your own risk.
