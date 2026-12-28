#!/bin/bash
# Build boot-fixer.img and boot-normal.img from a verified CI kernel and the
# TWRP/Samsung boot backup used as the S-Boot header template.
#
#   tools/build-a30s-boot.sh KERNEL BOOT_BACKUP.img [OUTDIR]
#
# Outputs in OUTDIR (default ./boot-out):
#   a30s.adt, payload-normal.bin, payload-fixer.bin,
#   boot-normal.img, boot-fixer.img
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
CALLER_PWD=$PWD

[ $# -ge 2 ] || { echo "usage: $0 KERNEL BOOT_BACKUP.img [OUTDIR]" >&2; exit 2; }
case "$1" in /*) KERNEL=$1 ;; *) KERNEL=$CALLER_PWD/$1 ;; esac
case "$2" in /*) TEMPLATE=$2 ;; *) TEMPLATE=$CALLER_PWD/$2 ;; esac
OUTDIR=${3:-boot-out}
case "$OUTDIR" in /*) ;; *) OUTDIR=$CALLER_PWD/$OUTDIR ;; esac

[ -s "$KERNEL" ] || { echo "error: kernel not found/empty: $KERNEL" >&2; exit 1; }
[ -f "$TEMPLATE" ] || { echo "error: boot backup not found: $TEMPLATE" >&2; exit 1; }
[ "$(head -c 8 "$TEMPLATE")" = "ANDROID!" ] || {
	echo "error: not an Android boot image: $TEMPLATE" >&2
	exit 1
}
for tool in python3 clang ld.lld llvm-objcopy llvm-nm llvm-readelf; do
	command -v "$tool" >/dev/null 2>&1 || {
		echo "error: missing tool $tool (install clang, lld, llvm, python3)" >&2
		exit 1
	}
done

mkdir -p "$OUTDIR"
NORMAL_CMDLINE='debug=0xc serial=3 -noprogress cpus=1 keepsyms=1 rd=ufsroot0 ufsroot=userdata ufsrw=1 rootrw=1 unentitled_ios_sim_launch=1 ignition_level=1 wdt_test=no_user_checkin launchd_unsecure_cache=1 wdt=-1 sweetusb=0 sweetbattery=0 sweetkeys=0 sweettouch=0 sweetfb_hz=30'
FIXER_CMDLINE="$NORMAL_CMDLINE launchdsuffix=a30sfix"

python3 "$ROOT/tools/mkadt-a30s.py" "$OUTDIR/a30s.adt"
python3 "$ROOT/tools/mkpayload.py" "$KERNEL" "$OUTDIR/a30s.adt" \
	"$OUTDIR/payload-normal.bin" --cmdline "$NORMAL_CMDLINE"
python3 "$ROOT/tools/mkpayload.py" "$KERNEL" "$OUTDIR/a30s.adt" \
	"$OUTDIR/payload-fixer.bin" --cmdline "$FIXER_CMDLINE"

BOOT_TEMPLATE="$TEMPLATE" "$ROOT/shim/build.sh" \
	"$OUTDIR/payload-fixer.bin" "$OUTDIR/boot-fixer.img"
BOOT_TEMPLATE="$TEMPLATE" "$ROOT/shim/build.sh" \
	"$OUTDIR/payload-normal.bin" "$OUTDIR/boot-normal.img"

for img in "$OUTDIR/boot-fixer.img" "$OUTDIR/boot-normal.img"; do
	sha256sum "$img"
	stat -c '%s bytes  %n' "$img"
done
