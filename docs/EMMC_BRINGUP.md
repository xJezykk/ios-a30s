# A30s eMMC root bring-up

## Recorded host-side baseline (2026-10-25)

- The local IPSW is `iPhone10,3,iPhone10,6_16.7.16_20H392_Restore.ipsw`:
  iOS 16.7.16, build 20H392, for Apple iPhone X product types `iPhone10,3`
  and `iPhone10,6` (D22AP/D221AP). The archive is 6,171,035,648 bytes.
- Its manifest names an Apple `KernelCache`, Apple device trees, an iBoot
  image, restore ramdisk, SEP firmware, and trust caches. The kernel cache and
  firmware entries are IM4P payloads; this inspection read the manifest and
  container headers only.
- The IPSW is not a generic ARM64 boot image. Its kernel and device tree are
  for iPhone X hardware built around Apple A11, with Apple boot firmware and
  SEP components. The A30s uses Exynos 7904 and Samsung SBOOT. The project
  boot chain loads a separately source-built XNU `SWEET` kernel via
  `shim/loader.c`; it does not load the IPSW kernel.
- CI artifact `a30s-emmc-probe-boot-96aad960` records an older XNU build of the
  standalone eMMC-driver commit. It is unflashed and is not evidence of
  hardware access.
- The latest recorded physical-phone experiment before this change reached
  XNU and displayed `SWEET AMFI: built-in interface registered`, then stopped
  producing console output. No root filesystem/userspace result has been
  recorded on the A30s.

## Current integration (2026-12-26)

The generated A30s ADT describes the Exynos 7904 DW-MMC0 host at
`/arm-io/dwmmc0` with SOC-relative register (`0x12500000`, size `0x2000`) and
CMDQ (`0x12508000`, size `0x200`) windows, interrupt 178, an 8-bit bus, and a
non-removable card. The eMMC controller physical base is therefore
`SOC_BASE (0x01000000) + 0x12500000 = 0x13500000`.

Patch 0086 retains the opt-in, strictly read-only register snapshot
(`emmcprobe=1`). Patch 0088 mirrors the A40 layout instead of defining a
separate `emmcroot0`/`emmcw` device:

- `bsd/dev/a30s_blk.c` is added and registered in `bsd/conf/files`. It is a
  polled PIO DesignerWare MSHC (`dw_mmc`) driver reusing the controller/card
  state left by Samsung S-Boot: it disables internal DMA and interrupts,
  resets the FIFO, reads `VERID`/`FIFOTH`/`HCON` (64-bit FIFO on A30s,
  `HCON=0x08E42541`), confirms the card RCA (1, else 2) with CMD13, and
  transfers 512-byte sectors with multi-block CMD17/18/24/25 (+ CMD12 auto
  stop) in at most 256-sector (128 KiB) chunks. It does not reinitialize the
  card or switch the eMMC clock.
- `bsd/dev/sweet_ufs.c` is extended with an A30s backend flag (`su_a30s`).
  `sweet_ufs_init()` recognizes `/arm-io/dwmmc0`, translates the SOC-relative
  `reg[0]` through `pe_arm_get_soc_base_phys()`, and calls `a30s_blk_probe()`
  with the existing 1 MiB contiguous bounce buffer. Reads/writes are routed
  through `a30s_blk_read()`/`a30s_blk_write()` in 4 KiB device blocks;
  `ufs_sync_cache()` is a no-op for eMMC (no CMD35/cache enable).
- GPT handling in `ufs_find_partition()` uses the eMMC's 512-byte logical
  sectors: it reads block 0, finds the protective/GPT header at byte 512,
  reads the partition entry array through 4 KiB blocks, requires the chosen
  partition start to be 4 KiB aligned, and converts first/last sectors to
  4 KiB blocks. The partition is selected with `ufsroot=` (default
  `userdata`).
- The upstream SWEET root device remains `rd=ufsroot0` (`ufsroot0` block node,
  `rufsroot0` char node); writes are refused unless `ufsrw=1` and every write
  is rechecked against the selected partition bounds in `sweet_ufs.c`.
  Read-write mounting additionally needs `rootrw=1`. No standalone
  `emmcroot0` branch is added.
- Patch 0089 keeps only SWEET-only diagnostics around root selection and
  filesystem mount attempts in `bsd_init.c`/`vfs_subr.c`.

## Root image and first-boot fixer

`tools/mkroot.py` (macOS 13+, `hdiutil`/`newfs_hfs`) builds a case-sensitive
journaled HFS+ raw image from the three iPhone X 16.7.16 DMGs (OS, SystemOS
cryptex, AppOS cryptex). Because it runs without root, owners/modes are
recorded in `/a30sfix.manifest` and `fixer/launchd.a30sfix` (built from
`fixer/a30sfix.c`) is installed as `/usr/appleinternal/sbin/launchd.a30sfix`.

1. **Fixer boot:** boot with `launchdsuffix=a30sfix` in addition to the normal
   A30s boot arguments below. XNU runs the fixer as PID 1; it applies the
   manifest, syncs, and halts (`RB_HALT`).
2. **Normal boot:** remove `launchdsuffix` and boot with:

   ```text
   debug=0xc keepsyms=1 -enable_kprintf_spam -noprogress rd=ufsroot0 unentitled_ios_sim_launch=1 ignition_level=1 wdt_test=no_user_checkin ufsrw=1 rootrw=1 launchd_unsecure_cache=1 wdt=-1 cpus=1 sweetusb=0 sweetbattery=0 sweetfb_hz=30 sweetfb_noconsole=1
   ```

`tools/mka30sroot.sh` remains a minimal Linux-host diagnostic HFS+ root
builder; it is unrelated to the full IPSW root image.

## Status and safe implementation sequence

The rewritten patches apply cleanly in order on top of the pinned XNU tree
with upstream sweet patches 0001-0081 and local patches 0082-0087 in a local
test checkout, and repository validation/tests are run locally. They have not
yet been compiled by the CI XNU build or tested on the A30s phone.

1. Let the `xnu` GitHub Actions workflow compile the patched kernel and
   confirm `a30s_blk.c`/`sweet_ufs.c` link, the LSE scan passes, and the
   artifact hash is recorded.
2. Build the HFS+ root image from the iPhone X 16.7.16 DMGs with
   `tools/mkroot.py`; verify the image and keep the original boot/userdata
   backup.
3. Do not flash any image to the phone without separate explicit approval.
   Writing the root image to `/dev/block/mmcblk0p32` erases Android userdata;
   the boot partition write and restore path must be verified first.
4. After approval: write the root image to userdata, flash/run the fixer boot
   image once, confirm the fixer log and halt, then flash the normal boot
   image. Capture the screen, any ADB/TWRP logs, and the persistent kernel log
   from the end of userdata.

## Known limitations

The A30s driver inherits the A40 polled PIO implementation and the assumption
that S-Boot leaves the eMMC controller clocked with a usable card state. The
live A30s snapshot (`CTRL=0x10`, `PWREN=1`, `CLKDIV=1`, `CLKENA=1`,
`CTYPE=0x10000`, `STATUS=0x8906`, `HCON=0x08E42541`,
`VERID=0x5342270A`, `CLKSEL(0xa8)=0x03040002`) is consistent with that
assumption but does not itself prove a successful XNU block read or root
mount. This port remains on 4 KiB pages/Cortex-A53 first; 16 KiB/A73 and the
remaining iPhone X userspace bring-up (GPU, Wi-Fi, audio, sensors, etc.) are
outside this change. Do not treat userdata as a safe write target or claim a
bootable iOS root until the CI build and an explicitly approved hardware test
succeed.
