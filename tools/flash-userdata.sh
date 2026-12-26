#!/bin/bash
# Write an A30s root.img to the phone's userdata partition from TWRP ADB.
#
#   tools/flash-userdata.sh ROOT.img [OFFSET_MIB]
#
# Ported from the A40 flow.  The image is sent in compressed 256 MiB chunks
# via `adb push` (TWRP's adb exec-in is broken), dd'ed to
# /dev/block/mmcblk0p32 on the phone, and every chunk is read back and
# compared by SHA-1 before continuing.  This overwrites Android userdata.
# Works in Linux/WSL and Git Bash (uses cygpath for Windows adb.exe).
set -euo pipefail

IMG=${1:?usage: flash-userdata.sh ROOT.img [OFFSET_MIB]}
OFF=${2:-0}
DEV=${DEV:-/dev/block/mmcblk0p32}
CHUNK_MIB=256

[ -f "$IMG" ] || { echo "missing root image: $IMG" >&2; exit 1; }
case "$OFF" in
	''|*[!0-9]*) echo "OFFSET_MIB must be a non-negative integer" >&2; exit 1 ;;
esac
for tool in sha1sum gzip dd stat mktemp awk tr tail; do
	command -v "$tool" >/dev/null 2>&1 || {
		echo "missing $tool on the host" >&2
		exit 1
	}
done

ADB_BIN=${ADB:-adb}
ADB=( "$ADB_BIN" )
if [ -n "${SERIAL:-}" ]; then
	ADB+=( -s "$SERIAL" )
fi
# Keep device paths and pushed Windows paths intact under Git Bash/MSYS.
run_adb() {
	MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*' "${ADB[@]}" "$@"
}

host_path() {
	if command -v cygpath >/dev/null 2>&1; then
		cygpath -w "$1"
	else
		printf '%s\n' "$1"
	fi
}

size=$(stat -c %s "$IMG")
[ "$size" -gt 0 ] || { echo "empty root image: $IMG" >&2; exit 1; }
if (( size % 1048576 != 0 )); then
	echo "root image size is not a whole number of MiB: $size" >&2
	exit 1
fi
total_mib=$(( size / 1048576 ))
nchunks=$(( (total_mib + CHUNK_MIB - 1) / CHUNK_MIB ))

# Fail before writing if this is not TWRP ADB or the userdata partition is
# smaller than the image.  The sysfs capacity check is best-effort because
# some TWRP builds omit it.
run_adb shell "test -b '$DEV'" >/dev/null 2>&1 || {
	echo "cannot find block device $DEV over adb; is the phone in TWRP?" >&2
	exit 1
}
dev_sectors=$(run_adb shell "cat /sys/class/block/$(basename "$DEV")/size 2>/dev/null" \
	2>/dev/null | tr -d '\r' | tail -n 1 || true)
if [[ "$dev_sectors" =~ ^[0-9]+$ ]]; then
	dev_bytes=$(( dev_sectors * 512 ))
	if (( dev_bytes < size )); then
		echo "partition $DEV is smaller ($dev_bytes bytes) than $IMG ($size bytes)" >&2
		exit 1
	fi
fi

T=$(mktemp /tmp/a30s-userdata.XXXXXX.gz)
trap 'rm -f "$T"' EXIT
T_HOST=$(host_path "$T")

echo "writing $IMG ($size bytes, $nchunks chunks) to $DEV"
for ((i = 0; i < nchunks; i++)); do
	skip_mib=$(( i * CHUNK_MIB ))
	count_mib=$CHUNK_MIB
	if (( i == nchunks - 1 && total_mib % CHUNK_MIB != 0 )); then
		count_mib=$(( total_mib % CHUNK_MIB ))
	fi
	want=$(dd if="$IMG" bs=1048576 skip="$skip_mib" count="$count_mib" 2>/dev/null |
		sha1sum | awk '{print $1}')
	dd if="$IMG" bs=1048576 skip="$skip_mib" count="$count_mib" 2>/dev/null |
		gzip -1 > "$T"
	for try in 1 2 3; do
		got=
		if run_adb push "$T_HOST" /tmp/a30s-chunk.gz >/dev/null 2>&1; then
			got=$(run_adb shell "zcat /tmp/a30s-chunk.gz | dd of=$DEV bs=1048576 seek=$((OFF + i * CHUNK_MIB)) 2>/dev/null; dd if=$DEV bs=1048576 skip=$((OFF + i * CHUNK_MIB)) count=$count_mib 2>/dev/null | sha1sum" \
				| tr -d '\r' | awk 'NF {print $1}' | tail -n 1)
		fi
		if [ -n "$got" ] && [ "$got" = "$want" ]; then
			echo "chunk $((i + 1))/$nchunks OK"
			break
		fi
		echo "chunk $((i + 1))/$nchunks try $try MISMATCH"
		if [ "$try" = 3 ]; then
			echo "FAILED" >&2
			exit 1
		fi
	done
done

run_adb shell 'rm -f /tmp/a30s-chunk.gz; sync'
echo "ALL DONE"
