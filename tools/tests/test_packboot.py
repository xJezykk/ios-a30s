#!/usr/bin/env python3
"""Host tests for the TWRP-template Android boot image packer."""
import hashlib
import pathlib
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
PACKBOOT = ROOT / 'tools/packboot.py'
BUILD_SH = ROOT / 'shim/build.sh'


def make_template(path, page=2048, version=1, addr=0x10008000):
    kernel = b'OLD-KERNEL'
    ramdisk = b'OLD-RAMDISK'
    name = b'SRPSA16C004RU'
    cmdline = b'console=ram'
    extra = b'old-extra'
    sha = hashlib.sha1()
    for blob in (kernel, ramdisk, b'', b''):
        sha.update(blob)
        sha.update(struct.pack('<I', len(blob)))
    hdr = bytearray(b'ANDROID!')
    hdr += struct.pack('<10I', len(kernel), addr, len(ramdisk), addr + 0x1000000,
                       0, addr + 0x0f0000, addr + 0x100, page, version, 0x12345)
    hdr += name.ljust(16, b'\0')
    hdr += cmdline.ljust(512, b'\0')
    hdr += sha.digest().ljust(32, b'\0')
    hdr += extra.ljust(1024, b'\0')
    hdr += struct.pack('<IQI', 0, 0, 1648)
    if version >= 2:
        hdr += struct.pack('<IQ', 0, 0)
    pad = lambda b: b + b'\0' * (-len(b) % page)
    path.write_bytes(pad(bytes(hdr)) + pad(kernel) + pad(ramdisk))


def parse_image(buf):
    assert buf[:8] == b'ANDROID!'
    vals = struct.unpack_from('<10I', buf, 8)
    return dict(
        zip(('kernel_size', 'kernel_addr', 'ramdisk_size', 'ramdisk_addr',
             'second_size', 'second_addr', 'tags_addr', 'page_size',
             'header_version', 'os_version'), vals),
        name=buf[48:64].split(b'\0')[0],
        cmdline=buf[64:576].split(b'\0')[0],
        extra_cmdline=buf[608:1632].split(b'\0')[0],
        id=buf[576:608],
        recovery_dtbo_size=struct.unpack_from('<I', buf, 1632)[0],
        header_size=struct.unpack_from('<I', buf, 1644)[0],
    )


class PackbootTests(unittest.TestCase):
    def run_pack(self, template_version, template_page=2048):
        with tempfile.TemporaryDirectory() as td:
            td = pathlib.Path(td)
            ref = td / 'boot-backup.img'
            kernel = td / 'Image-payload'
            ramdisk = td / 'ramdisk.bin'
            out = td / 'boot.img'
            make_template(ref, page=template_page, version=template_version)
            kernel.write_bytes(b'NEW-KERNEL-PAYLOAD' * 17)
            ramdisk.write_bytes(b'070701' + b'0' * 504)
            r = subprocess.run(
                [sys.executable, str(PACKBOOT), str(kernel), str(ramdisk),
                 str(out), '--like', str(ref)],
                capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            data = out.read_bytes()
            h = parse_image(data)
            page = template_page
            self.assertEqual(h['header_version'], 1)
            self.assertEqual(h['header_size'], 1648)
            self.assertEqual(h['page_size'], page)
            self.assertEqual(h['kernel_size'], kernel.stat().st_size)
            self.assertEqual(h['ramdisk_size'], ramdisk.stat().st_size)
            self.assertEqual(h['kernel_addr'], 0x10008000)
            self.assertEqual(h['ramdisk_addr'], 0x10008000 + 0x1000000)
            self.assertEqual(h['second_addr'], 0x10008000 + 0x0f0000)
            self.assertEqual(h['tags_addr'], 0x10008000 + 0x100)
            self.assertEqual(h['os_version'], 0x12345)
            self.assertEqual(h['name'], b'SRPSA16C004RU')
            self.assertEqual(h['cmdline'], b'console=ram')
            self.assertEqual(h['extra_cmdline'], b'old-extra')
            sha = hashlib.sha1()
            k = kernel.read_bytes()
            rd = ramdisk.read_bytes()
            for blob in (k, rd, b'', b''):
                sha.update(blob)
                sha.update(struct.pack('<I', len(blob)))
            self.assertEqual(h['id'], sha.digest().ljust(32, b'\0'))
            self.assertEqual(data[page:page + len(k)], k)
            ram_off = page + (len(k) + page - 1) // page * page
            self.assertEqual(data[ram_off:ram_off + len(rd)], rd)
            self.assertEqual(len(data), ram_off + (len(rd) + page - 1) // page * page + 16)
            self.assertEqual(data[-16:], b'SEANDROIDENFORCE')

    def test_template_v1(self):
        self.run_pack(1)

    def test_template_v2_and_page_size(self):
        self.run_pack(2, template_page=4096)

    def test_sha_build_uses_packer(self):
        src = BUILD_SH.read_text()
        self.assertIn('BOOT_TEMPLATE', src)
        self.assertIn('../tools/packboot.py', src)

    def test_rejects_non_android_template(self):
        with tempfile.TemporaryDirectory() as td:
            td = pathlib.Path(td)
            (td / 'bad.img').write_bytes(b'not a boot image')
            (td / 'k').write_bytes(b'k')
            (td / 'r').write_bytes(b'r')
            r = subprocess.run(
                [sys.executable, str(PACKBOOT), str(td / 'k'), str(td / 'r'),
                 str(td / 'out.img'), '--like', str(td / 'bad.img')],
                capture_output=True, text=True)
            self.assertNotEqual(r.returncode, 0)
            self.assertIn('not an Android boot image', r.stderr)


if __name__ == '__main__':
    unittest.main()
