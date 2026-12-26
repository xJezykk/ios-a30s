#!/usr/bin/env python3
"""Host checks for the A30s first-boot fixer and its prebuilt binary."""
import hashlib
import pathlib
import struct
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
FIXER = ROOT / 'fixer/launchd.a30sfix'
SOURCE = ROOT / 'fixer/a30sfix.c'
MKROOT = ROOT / 'tools/mkroot.py'


def parse_code_directory(buf):
    magic = struct.unpack_from('<I', buf, 0)[0]
    assert magic == 0xfeedfacf, 'not a 64-bit Mach-O'
    ncmds = struct.unpack_from('<I', buf, 16)[0]
    off = 32
    sig_off = sig_size = None
    for _ in range(ncmds):
        cmd, size = struct.unpack_from('<II', buf, off)
        if cmd == 0x1d:         # LC_CODE_SIGNATURE
            sig_off, sig_size = struct.unpack_from('<II', buf, off + 8)
            break
        off += size
    assert sig_off is not None and sig_off + sig_size <= len(buf)
    sig = buf[sig_off:sig_off + sig_size]
    blob_magic, blob_len, count = struct.unpack_from('>III', sig, 0)
    assert blob_magic == 0xfade0cc0 and blob_len <= len(sig)
    for i in range(count):
        typ, boff = struct.unpack_from('>II', sig, 12 + 8 * i)
        if typ != 0:
            continue
        bm, blen = struct.unpack_from('>II', sig, boff)
        if bm != 0xfade0c02:
            continue
        cd = sig[boff:boff + blen]
        (hash_off, ident_off, n_special, n_code, code_limit,
         hash_size, hash_type, platform, page_size, spare2) = \
            struct.unpack_from('>IIIIIBBBBI', cd, 16)
        ident = cd[ident_off:cd.index(b'\0', ident_off)].decode()
        return dict(cd=cd, hash_off=hash_off, n_special=n_special,
                    n_code=n_code, code_limit=code_limit,
                    hash_size=hash_size, hash_type=hash_type,
                    page_size=page_size, ident=ident)
    raise AssertionError('no CodeDirectory in code signature')


class A30sFixerTest(unittest.TestCase):
    def test_source_names(self):
        src = SOURCE.read_text()
        self.assertIn('/a30sfix.manifest', src)
        self.assertIn('A30s FIX: ', src)
        self.assertNotIn('a40', src.lower())

    def test_mkroot_names(self):
        src = MKROOT.read_text()
        for name in ('/a30sfix.manifest', 'a30sfix.manifest',
                     'launchd.a30sfix', 'fixer/a30sfix.c',
                     'launchdsuffix=a30sfix'):
            self.assertIn(name, src)
        self.assertIn('os.chmod(fixer, 0o755)', src)
        self.assertNotIn('a40', src.lower())

    def test_binary_signature_and_strings(self):
        buf = FIXER.read_bytes()
        info = parse_code_directory(buf)
        self.assertEqual(info['hash_type'], 2)      # SHA-256
        self.assertEqual(info['hash_size'], 32)
        self.assertEqual(info['ident'],
                         'launchd-5555494460feff0cdacd3bc38703dc16be3a0f4f')
        page = 1 << info['page_size']
        for i in range(info['n_code']):
            start = i * page
            end = min(start + page, info['code_limit'])
            expected = hashlib.sha256(buf[start:end]).digest()
            pos = info['hash_off'] + i * info['hash_size']
            stored = info['cd'][pos:pos + info['hash_size']]
            self.assertEqual(stored, expected, f'page {i} hash mismatch')
        for text in (b'/a30sfix.manifest',
                     b'=== A30s FIX: applying /a30sfix.manifest ===\n',
                     b'A30s FIX: no manifest, errno ',
                     b'A30s FIX: ',
                     b'A30s FIX: done, ',
                     b'=== A30s FIX: halting (RB_HALT) ===\n'):
            self.assertIn(text, buf)
        self.assertNotIn(b'a40', buf.lower())


if __name__ == '__main__':
    unittest.main()
