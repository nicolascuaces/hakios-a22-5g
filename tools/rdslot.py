#!/usr/bin/env python3
"""
The small image (userland/root.apfs) in a slot of the xnusys partition instead of the XNU payload, so that the
boot partition (32 MiB for Android's kernel, mtkloader and XNU's kernel) does not limit it. mtkloader reads it
into memory each XNU boot (mtkloader.c, rdslot_load); the system image at the partition's start is not touched.

  rdslot.py make ROOT.apfs SLOT.bin ENTRY.bin   the slot's contents (a 4 KB header, then the image) and the
                                                payload's "rdslot" entry (the image's stamp and length)
  rdslot.py wants PAYLOAD.bin                   status 0 if that payload names a slot
  rdslot.py write SLOT.bin                      writes the slot from Android (root), unless it already holds
                                                it, and reads it back

Where: the slot is 64 MB and ends 576 MB before the partition does, as mtkloader has it (RDSLOT_MB,
RDSLOT_END_GAP_MB). Before writing, the partition is checked: the slot has to start at least 128 MB past the
end of the APFS containers at its start (the system image) and end before the last 512 MB (/private/var's
store, redwood_emmc.c). Nothing else is ever written: not another partition, not the system image.
The serial number comes from HAKIOS_SERIAL only.
"""
import hashlib
import os
import struct
import subprocess
import sys

MB = 1 << 20
SLOT = 64 * MB
END_GAP = 576 * MB
HDR = 4096
VAR_TAIL = 512 * MB         # redwood_emmc.c, EMMC_W_BYTES
MARGIN = 128 * MB           # between the system image and anything else
PART = '/dev/block/by-name/xnusys'
TMP = '/data/local/tmp/xnu-rdslot.bin'


def adb(*args, binary=False):
    serial = os.environ.get('HAKIOS_SERIAL')
    cmd = ['adb'] + (['-s', serial] if serial else []) + list(args)
    r = subprocess.run(cmd, capture_output=True, check=True)
    return r.stdout if binary else r.stdout.decode().strip()


def su(command, binary=False):
    return adb('shell', f"su -c '{command}'", binary=binary)


def make(root, slot_out, entry_out):
    image = open(root, 'rb').read()
    if len(image) + HDR > SLOT:
        sys.exit(f'rdslot: {root} is {len(image)} bytes, the slot takes {SLOT - HDR}')
    stamp = struct.unpack('<Q', hashlib.sha256(image).digest()[:8])[0]
    header = b'XNURDSLT' + struct.pack('<QQ', stamp, len(image))
    open(slot_out, 'wb').write(header + b'\0' * (HDR - len(header)) + image)
    open(entry_out, 'wb').write(struct.pack('<QQ', stamp, len(image)))
    print(f'rdslot: {root}: {len(image)} bytes, stamp {stamp:#018x}')


def wants(payload):
    d = open(payload, 'rb').read()
    magic, size = struct.unpack_from('<II', d)
    p = 8
    while p + 24 <= 8 + size:
        name, n, _ = struct.unpack_from('<16sII', d, p)
        name = name.rstrip(b'\0')
        if not name:
            break
        if name == b'rdslot':
            return 0
        p += 24 + (n + 15) // 16 * 16
    return 1


def write(slot):
    data = open(slot, 'rb').read()
    assert data[:8] == b'XNURDSLT' and len(data) <= SLOT, f'{slot} is not a slot made by rdslot.py make'
    part = int(su(f'blockdev --getsize64 {PART}'))
    start = part - END_GAP - SLOT

    # the system image: APFS containers back to back from the partition's start, as mtkloader follows them
    sys_end = 0
    while True:
        blk = su(f'dd if={PART} bs=4096 skip={sys_end // 4096} count=1 2>/dev/null', binary=True)
        if len(blk) < 48 or blk[32:36] != b'NXSB':
            break
        bs, count = struct.unpack_from('<IQ', blk, 36)
        if bs < 512 or bs > 65536 or count == 0:
            break
        sys_end += bs * count
        if sys_end >= part:
            break
    print(f'rdslot: xnusys {part // MB} MB, system image {sys_end // MB} MB, slot at {start // MB} MB')
    if start % 4096 or start < sys_end + MARGIN or start + SLOT > part - VAR_TAIL:
        sys.exit('rdslot: the slot would not lie in free space: NOTHING WRITTEN')

    want = hashlib.sha256(data).hexdigest()
    seek, count = start // 4096, (len(data) + 4095) // 4096
    read_back = f'dd if={PART} bs=4096 skip={seek} count={count} 2>/dev/null | head -c {len(data)} | sha256sum'
    if su(read_back).split()[0] == want:
        print('rdslot: the slot already holds this image')
        return
    adb('push', slot, TMP)
    su(f'dd if={TMP} of={PART} bs=4096 seek={seek} conv=notrunc,fsync 2>/dev/null; rm -f {TMP}')
    if su(read_back).split()[0] != want:
        sys.exit('rdslot: THE SLOT DOES NOT READ BACK AS WRITTEN')
    print(f'rdslot: {len(data)} bytes written and read back')


if __name__ == '__main__':
    a = sys.argv[1:]
    if a[:1] == ['make'] and len(a) == 4:
        make(*a[1:])
    elif a[:1] == ['wants'] and len(a) == 2:
        sys.exit(wants(a[1]))
    elif a[:1] == ['write'] and len(a) == 2:
        write(a[1])
    else:
        sys.exit(__doc__)
