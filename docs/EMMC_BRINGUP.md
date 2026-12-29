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
   debug=0xc serial=3 -noprogress cpus=1 keepsyms=1 rd=ufsroot0 ufsroot=userdata ufsrw=1 rootrw=1 unentitled_ios_sim_launch=1 ignition_level=1 wdt_test=no_user_checkin launchd_unsecure_cache=1 wdt=-1 sweetusb=0 sweetbattery=0 sweetfb_hz=30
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

## Console diagnostics (2026-12-27)

- Patch 0088 adds `printf` breadcrumbs before `kmem_alloc_contig()`,
  `a30s_blk_probe()`, `ml_io_map()`, the first DW-MMC MMIO snapshot, and the
  CMD13 card-ready check so a future CI build can locate the last completed
  step around `sweet_ufs_init()` / `dw_probe()`.
- Patch 0085 makes `sweet_early_putc()` issue `dsb sy` on every output path.
- Patch 0091 updates `sweet-fbcon` (`fbcon_newline()` / `fbcon_init()`): when
  the cursor advances past the last row it clears the whole framebuffer and
  wraps to row 0 instead of wrapping modulo rows while leaving stale text on
  screen. This keeps `bsd_init()`, `sweet_ufs_init()`, `a30s_blk_probe()`, and
  userland output visible from the top of the 720x1560 panel.
- `tools/build-a30s-boot.sh` remains on `debug=0xc`; the local `debug=0x8`
  test image was built directly with `mkpayload.py` without changing the repo.
- `sweet_early` is not active during `bsd_init()`: patch 0012 calls
  `sweet_early_disable()` in `arm_init()` after `kprintf` startup whenever
  `serial_init()` returns success. On A30s, the `sweet-fbcon` framebuffer
  serial function is registered, so `serial_init()` returns 1 and
  `serial=3` selects the serial console. Normal `printf` text then drains via
  `console_write()` / `cons_ops[SERIAL]` to `sweet_fbcon`, and `PE_kputc`
  becomes `serial_putc_crlf` (also `sweet_fbcon`); neither path uses
  `sweet_early_putc()`.

## CPU handoff diagnostics (2026-12-28)

- Hardware test of kernel `cbdbc51` reached `SWEET FB: AppleCLCD ...` but
  produced no `SWEET CPU:` or `SWEETTRACE: A30S_BSD_INIT_ENTER` output.
  Source review showed `kperf_init_early()` -> `ml_wait_max_cpus()` runs
  after `PE_lockdown_iokit()` and before `bsd_init()`. `ml_set_max_cpus()` is
  only called from `SweetCPU::startAll()`, so a missing `SweetCPU` match
  leaves the boot thread blocked there.
- Root cause 1: `SweetCPU` was registered with
  `IONameMatch = 'qcom,kryo470'`, while `tools/mkadt-a30s.py` emits the CPU
  node with `compatible = 'arm,cortex-a73'` and `device_type = 'cpu'`.
  `IODTCompareNubName()` did not match the Kryo name, so the CPU was never
  probed or registered.
- Root cause 2: `SweetCPU::startAll()` required
  `topology->boot_cpu->phys_id == 0`, but Exynos 7904 reports boot MPIDR
  `0x80000100` (Aff1=1, Aff0=0) and the A30s ADT uses `reg = 0x100`.
  `ml_get_cpu_number()` maps that to logical CPU 0, so boot validation must
  accept any AFF0-aligned boot affinity instead of exact MPIDR 0.
- Patch 0092 changes `SweetCPU` `IONameMatch` to `'arm,cortex-a73'`, relaxes
  the boot-CPU check to logical CPU 0 with `(phys_id & 0xff) == 0`, adds
  `SWEET CPU:` breadcrumbs for every `SweetCPU::start()` rejection/stage and
  `startAll()` stage, and adds `SWEETTRACE: A30S_*` breadcrumbs around
  `PE_lockdown_iokit()`, `vm_set_restrictions()`, `kperf_init_early()`, and
  the `bsd_init()` call.
- Validation: `git apply --check` against the patched `cbdbc51` XNU tree and
  `python tools/validate-repo.py` passed. A new CI kernel build and an
  explicitly approved hardware test are still required.

## CPU startup timeout diagnostics (2026-12-28)

- The hardware photo `IMG20261228025921.jpg` from the fixer boot of kernel
  `86675d0` shows the patched `SweetCPU` path running far enough to reach the
  `startAll()` wait loop, then panicking:
  `SWEET CPU: cpu=0 startup timeout (reset/MMU/GIC/SGI)` at
  `SweetCPU.cpp:194`. The earlier silent stall is resolved.
- Source review found the GICv2 self-SGI helper encoded TargetListFilter in
  the wrong bits of `GICD_SGIR`. GICv2 places TargetListFilter in bits
  `[25:24]`; the old `GICD_SGIR_FILTER_SELF` value `2U << 8` landed in a
  reserved field, leaving filter `0b00` (use CPUTargetList) with an empty
  target list. The self-SGI was therefore never delivered, so the boot CPU
  could enter `SweetCPU::initCPU(true)` and set `initialized = 1`, but
  `cpu_signal_handler()` never ran and `SIGPdisabled` stayed set.
- Patch 0093 (`0093-a30s-gicv2-self-sgi.patch`) fixes
  `GICD_SGIR_FILTER_SELF` to `2U << 24` and adds diagnostics:
  GICv2 register readbacks after `pe_init_fiq()` and after the self-SGI
  write, `SWEET GIC v2: IPI` logging from `sleh_irq()`, a
  `sweet_cpu_signal_state()` observer, and `startAll()` timeout output for
  `initialized`, `signal_enabled`, raw `cpu_signal`, current CPU, and IRQ
  mask state.
- Validation: `git apply --check` against the patched `cbdbc51` XNU tree and
  `python tools/validate-repo.py` passed. A new CI kernel build and an
  explicitly approved hardware test are still required.

## Known limitations

The A30s driver inherits the A40 polled PIO implementation and the assumption
that S-Boot leaves the eMMC controller clocked with a usable card state. The
live A30s snapshot (`CTRL=0x10`, `PWREN=1`, `CLKDIV=1`, `CLKENA=1`,
`CTYPE=0x10000`, `STATUS=0x8906`, `HCON=0x08E42541`,
`VERID=0x5342270A`, `CLKSEL(0xa8)=0x03040002`) is consistent with that
assumption but does not itself prove a successful XNU block read or root
mount. Stage 3 builds XNU for 16 KiB pages and a Cortex-A73, then transfers
control from the shim's S-Boot A53 to the single cluster-0 A73 only after its
MIDR, MPIDR, and `TGran16` probe pass. The generated ADT describes that CPU as
MPIDR 0/cluster 0; GICv2 self-SGI delivery uses the corrected
`TargetListFilter=0b10` encoding and is independent of the Aff1 cluster number.
XNU RAM plus its 1 MiB panic log stop at `0xE0000000`, before the stock
`0xE0000000-0xE0D00000` reserved band. This handoff and 16 KiB operation still
require an explicitly approved hardware test; this change does not flash the
device. Do not treat userdata as a safe write target or claim a bootable iOS
root until the full storage path is verified.

The CI artifact contains the raw shim image with the XNU payload at
`out/stage3/a30s-shim-image`; it is not an Android `boot.img`. To package
device-specific images locally with a boot-backup header, run
`tools/build-a30s-boot.sh <kernel.development.sweet> <boot-backup.img> boot-out`.
That writes `boot-out/boot-normal.img` and `boot-out/boot-fixer.img`.
