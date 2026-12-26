# XNU for the Galaxy A30s (SM-A307FN, Exynos 7904)

Built on GitHub's macOS arm64 runners by `.github/workflows/xnu.yml`, using
[blacktop/darwin-xnu-build](https://github.com/blacktop/darwin-xnu-build) (MIT) at a pinned commit.

- The workflow fixes `MACOS_VERSION=13.5` / `XNU_VERSION=xnu-8796.141.3`
  at commit `1b191cb58250d0705d8a51287127505aa4bc0789`,
  `DEVELOPMENT`, `ARM64`, and `SWEET`; dispatch runs cannot silently select
  another source or target.
- `patches/` in this repo carries **only the Exynos patches of this
  project** (`0082` onward). The upstream ios-sweet series (0001-0081,
  MIT) is fetched by the workflow at build time from a **pinned commit**
  and merged in glob order (`0001..0081` then ours `0082+`) - so no
  Apple-authored source text is mirrored in this repository.
- Patch 0084 is verified in the patched source tree after the build. The
  workflow also checks the build log for the ARMv8-A target flag and scans
  ARM64 Mach-O executable instruction sections for decoded LSE operations
  before publishing any kernel artifact.
- Output: the verified `kernel.development.sweet` and provenance/hash files
  in artifact `xnu-kernel-<workflow commit SHA>`. The workflow does not build
  a SWEETXNU payload, shim image, or Android boot image. For that next stage,
  download this exact artifact and pass its kernel, `tools/mkadt-a30s.py`
  output, and any intended ramdisk to `tools/mkpayload.py`; then build the
  shim with the resulting payload. Do not package a checked-in or older
  kernel in place of the downloaded artifact.

Fetch a run's kernel artifact: `gh run download -R <owner>/ios-a30s -n xnu-kernel-<workflow-commit-sha> -D xnu/out`

## A30s payload command line

Generate the A30s ADT and payload with the 4 KiB / Cortex-A53 kernel from a
verified CI run:

```bash
python3 tools/mkadt-a30s.py a30s.adt
python3 tools/mkpayload.py xnu/out/kernel.development.sweet a30s.adt payload.bin --cmdline \
  'debug=0xc keepsyms=1 -enable_kprintf_spam -noprogress rd=ufsroot0 unentitled_ios_sim_launch=1 ignition_level=1 wdt_test=no_user_checkin ufsrw=1 rootrw=1 launchd_unsecure_cache=1 wdt=-1 cpus=1 sweetusb=0 sweetbattery=0 sweetfb_hz=30 sweetfb_noconsole=1'
```

For the first (fixer) boot add `launchdsuffix=a30sfix`; see
[docs/EMMC_BRINGUP.md](../docs/EMMC_BRINGUP.md) for the root-image and
first-boot sequence.
