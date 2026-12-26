#!/usr/bin/env python3
"""Pack a kernel and ramdisk into an Android boot v1 image using a template.

  packboot.py KERNEL RAMDISK OUT --like BOOT_BACKUP.img

The reference image (a TWRP boot backup or stock boot.img) supplies the
S-Boot header fields: kernel/ramdisk/second/tags addresses, page size,
os_version, board name, outer cmdline and extra_cmdline.  Payload sizes are
recomputed for the supplied kernel and ramdisk, and the result uses the
Android boot header v1 layout that shim/build.sh also produces with
mkbootimg.
"""
import argparse
import hashlib
import struct
import sys

HEADER_V1_SIZE = 1648


def read_reference(path):
    with open(path, 'rb') as f:
        head = f.read(2048)
    if len(head) < 48 or head[:8] != b'ANDROID!':
        raise SystemExit(f'{path}: not an Android boot image')
    (kernel_size, kernel_addr, ramdisk_size, ramdisk_addr,
     second_size, second_addr, tags_addr, page_size, header_version,
     os_version) = struct.unpack_from('<10I', head, 8)
    if header_version > 2:
        raise SystemExit(f'{path}: unsupported Android boot header v{header_version}')
    if page_size < 2048 or page_size & (page_size - 1):
        raise SystemExit(f'{path}: invalid page size {page_size}')
    if len(head) < 1632:
        raise SystemExit(f'{path}: truncated Android boot header')

    def field(start, size, label):
        raw = head[start:start + size].split(b'\0', 1)[0]
        if len(raw) > size:
            raise SystemExit(f'{path}: invalid {label}')
        return raw

    return dict(
        kernel_size=kernel_size, kernel_addr=kernel_addr,
        ramdisk_size=ramdisk_size, ramdisk_addr=ramdisk_addr,
        second_size=second_size, second_addr=second_addr,
        tags_addr=tags_addr, page_size=page_size,
        header_version=header_version, os_version=os_version,
        name=field(48, 16, 'board name'),
        cmdline=field(64, 512, 'cmdline'),
        extra_cmdline=field(608, 1024, 'extra cmdline'),
    )


def build_image(kernel, ramdisk, fields):
    page = fields['page_size']
    sha1 = hashlib.sha1()
    # The header ID covers kernel, ramdisk, second and recovery_dtbo with
    # each size prefixed as a little-endian u32.
    for blob in (kernel, ramdisk, b'', b''):
        sha1.update(blob)
        sha1.update(struct.pack('<I', len(blob)))

    hdr = bytearray(b'ANDROID!')
    hdr += struct.pack(
        '<10I', len(kernel), fields['kernel_addr'],
        len(ramdisk), fields['ramdisk_addr'],
        0, fields['second_addr'], fields['tags_addr'], page, 1,
        fields['os_version'])
    hdr += fields['name'].ljust(16, b'\0')[:16]
    hdr += fields['cmdline'].ljust(512, b'\0')[:512]
    hdr += sha1.digest().ljust(32, b'\0')
    hdr += fields['extra_cmdline'].ljust(1024, b'\0')[:1024]
    hdr += struct.pack('<IQI', 0, 0, HEADER_V1_SIZE)
    if len(hdr) != HEADER_V1_SIZE:
        raise AssertionError(f'bad header size {len(hdr)}')

    def pad(blob):
        return blob + b'\0' * (-len(blob) % page)

    # Samsung boot images carry this 16-byte tail marker; the A40 packer
    # appends it after the page-padded ramdisk as well.
    return bytearray(pad(bytes(hdr)) + pad(kernel) + pad(ramdisk) +
                     b'SEANDROIDENFORCE')


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('kernel')
    ap.add_argument('ramdisk')
    ap.add_argument('out')
    ap.add_argument('--like', required=True, metavar='BOOT_BACKUP',
                    help='boot image whose S-Boot header fields are copied')
    a = ap.parse_args()

    fields = read_reference(a.like)
    kernel = open(a.kernel, 'rb').read()
    ramdisk = open(a.ramdisk, 'rb').read()
    if not kernel:
        raise SystemExit(f'{a.kernel}: empty kernel')
    if not ramdisk:
        raise SystemExit(f'{a.ramdisk}: empty ramdisk')
    image = build_image(kernel, ramdisk, fields)
    open(a.out, 'wb').write(image)
    print(
        f"pack: template={a.like} header=v1 page={fields['page_size']} "
        f"kernel_addr=0x{fields['kernel_addr']:08x} "
        f"ramdisk_addr=0x{fields['ramdisk_addr']:08x} "
        f"tags_addr=0x{fields['tags_addr']:08x} "
        f"os_version=0x{fields['os_version']:08x} "
        f"kernel={len(kernel)} ramdisk={len(ramdisk)} image={len(image)}")


if __name__ == '__main__':
    sys.exit(main())
