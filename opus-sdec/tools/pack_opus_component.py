#!/usr/bin/env python3
"""Pack a Retro68 PowerPC PEF into a one-file QuickTime 6 'sdec' component
for Mac OS 9 (Layout B1, matching H264 Decoder 1.0).

Outputs:
  <out_prefix>.bin  MacBinary II file ("Opus Decoder 1.0", type 'thng', creator 'Opus')
  <out_prefix>.hqx  BinHex 4.0 file (verified against .bin via aura/tools/binhex.py)
"""
import os
import struct
import subprocess
import sys
import time

MAC_EPOCH = 2082844800

# Component & Sound Codec Info flags (Sound.h / Components.h)
COMP_FLAGS = (1 << 2) | (1 << 3) | (1 << 10) | (1 << 11)  # k16BitIn|kStereoIn|k16BitOut|kStereoOut = 0x0C0C
REG_FLAGS = (1 << 0) | (1 << 3)                            # componentDoAutoVersion | componentHasMultiplePlatforms = 9
SNFO_FLAGS = (1 << 1) | (1 << 4) | (1 << 5)                # VariableCompression | RequiresExternalFraming | VariableDuration = 0x32


def crc16_xmodem(data):
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


def find_pef_export(pef, symbol_name):
    if pef[:12] != b"Joy!peffpwpc":
        raise ValueError("not a PowerPC PEF container")
    nsec = struct.unpack(">H", pef[32:34])[0]
    loader_off = None
    for i in range(nsec):
        off = 40 + 28 * i
        if pef[off + 24] == 4:  # kPEFLoaderSection
            loader_off = struct.unpack(">I", pef[off + 20:off + 24])[0]
            break
    if loader_off is None:
        raise ValueError("PEF has no loader section")
    (_, _, _, _, _, _, _, _, _, _, str_off, hash_off, hash_pow, n_exp) = struct.unpack(
        ">iIiIiIIIIIIIII", pef[loader_off:loader_off + 56]
    )
    key_tab = loader_off + hash_off + 4 * (1 << hash_pow)
    sym_tab = key_tab + 4 * n_exp
    for i in range(n_exp):
        key = struct.unpack(">I", pef[key_tab + 4 * i:key_tab + 4 * i + 4])[0]
        name_len = key >> 16
        cls_name, val, sec = struct.unpack(">IIh", pef[sym_tab + 10 * i:sym_tab + 10 * i + 10])
        sym_class = cls_name >> 24
        s_off = loader_off + str_off + (cls_name & 0xFFFFFF)
        if pef[s_off:s_off + name_len] == symbol_name:
            return loader_off, sec, val, sym_class
    raise ValueError("export %r not found in PEF" % symbol_name)


def pstr(s):
    b = s.encode("mac_roman")
    if len(b) > 255:
        raise ValueError("Pascal string too long: %d" % len(b))
    return bytes([len(b)]) + b


def build_vers(major_bcd, minor_bcd, stage, nonrel, short_ver, long_ver):
    return bytes([major_bcd, minor_bcd, stage, nonrel]) + struct.pack(">H", 0) + pstr(short_ver) + pstr(long_ver)


def build_rsrc_fork(resources):
    """Build a classic Mac OS resource fork from [(type4, res_id, bytes), ...]."""
    data = bytearray()
    offsets = {}
    for rtype, rid, payload in resources:
        offsets[(rtype, rid)] = len(data)
        data += struct.pack(">I", len(payload)) + payload

    types = sorted({t for t, _, _ in resources})
    type_list = bytearray(struct.pack(">H", len(types) - 1))
    refs = bytearray()
    ref_base = 2 + 8 * len(types)

    for t in types:
        mine = [(rid, payload) for tt, rid, payload in resources if tt == t]
        type_list += struct.pack(">4sHH", t, len(mine) - 1, ref_base + len(refs))
        for rid, _ in mine:
            off = offsets[(t, rid)]
            if off >= (1 << 24):
                raise ValueError("resource data exceeds 16 MB")
            refs += struct.pack(">hhI4x", rid, -1, off)

    body = bytes(type_list + refs)
    rmap = bytes(24) + struct.pack(">HH", 28, 28 + len(body)) + body
    head = struct.pack(">IIII", 256, 256 + len(data), len(data), len(rmap))
    return head + bytes(240) + bytes(data) + rmap


def build_macbinary(mac_name, ftype, creator, flags, data_fork, rsrc_fork, mac_date):
    name_b = mac_name.encode("mac_roman")
    if not 1 <= len(name_b) <= 31:
        raise ValueError("invalid Mac filename: %r" % mac_name)
    hdr = bytearray(128)
    hdr[1] = len(name_b)
    hdr[2:2 + len(name_b)] = name_b
    hdr[65:69] = ftype
    hdr[69:73] = creator
    hdr[73] = (flags >> 8) & 0xFF
    struct.pack_into(">IIII", hdr, 83, len(data_fork), len(rsrc_fork), mac_date, mac_date)
    hdr[101] = flags & 0xFF
    hdr[122] = 129  # MacBinary II
    hdr[123] = 129
    struct.pack_into(">H", hdr, 124, crc16_xmodem(hdr[:124]))

    def pad128(b):
        return b + bytes(-len(b) % 128)

    return bytes(hdr) + pad128(data_fork) + pad128(rsrc_fork)


def main():
    if len(sys.argv) < 3:
        sys.exit("usage: pack_opus_component.py INPUT.pef OUT_PREFIX [MAC_NAME]")
    pef_path = sys.argv[1]
    out_prefix = sys.argv[2]
    mac_name = sys.argv[3] if len(sys.argv) > 3 else "Opus Decoder 1.0"

    pef = bytearray(open(pef_path, "rb").read())
    loader_off, sec, val, sym_class = find_pef_export(pef, b"OpusSdecDispatchRD")
    if sym_class != 1:
        raise SystemExit("OpusSdecDispatchRD must be class 1 (data), got %d" % sym_class)

    # Patch PEF loader header mainSection & mainOffset to point to OpusSdecDispatchRD
    struct.pack_into(">iI", pef, loader_off, sec, val)

    # Build 'thng' (256) v2 extended template (76 bytes)
    thng = (
        b"sdec" + b"Opus" + b"Opus"
        + struct.pack(">II", COMP_FLAGS, 0)
        + b"sdec" + struct.pack(">h", 256)
        + b"STR " + struct.pack(">h", 256)
        + b"STR " + struct.pack(">h", 257)
        + b"\x00\x00\x00\x00" + struct.pack(">h", 0)
        + struct.pack(">IihI", 0x00010000, REG_FLAGS, 0, 1)
        + struct.pack(">I", COMP_FLAGS) + b"sdec" + struct.pack(">hh", 256, 2)  # platformPowerPC = 2
        + b"thnr" + struct.pack(">h", 256)
    )
    assert len(thng) == 76

    # Build 'thnr' (256): map public ('snfo', 0/1/128) -> Mac ('snfo', 256)
    thnr = b"".join(
        b"snfo" + struct.pack(">hh", pub_id, 0) + b"snfo" + struct.pack(">hh", 256, 0)
        for pub_id in (0, 1, 128)
    )
    # Build 'snfo' (256): 8 bytes (0, featureFlags)
    snfo = struct.pack(">II", 0, SNFO_FLAGS)

    vers1 = build_vers(0x01, 0x00, 0x80, 0x00, "1.0", "Opus Decoder 1.0 (libopus 1.5.2)")
    str_name = pstr("Opus Audio")
    str_info = pstr("Opus audio decoder for QuickTime 6 (Mac OS 9 / PowerPC), powered by libopus 1.5.2.")

    rsrc = build_rsrc_fork([
        (b"thng", 256, thng),
        (b"thnr", 256, thnr),
        (b"snfo", 256, snfo),
        (b"STR ", 256, str_name),
        (b"STR ", 257, str_info),
        (b"vers", 1, vers1),
        (b"sdec", 256, bytes(pef)),
    ])

    date_epoch = int(os.environ.get("SOURCE_DATE_EPOCH", int(time.time())))
    macbin = build_macbinary(mac_name, b"thng", b"Opus", 0, b"", rsrc, date_epoch + MAC_EPOCH)

    os.makedirs(os.path.dirname(os.path.abspath(out_prefix)), exist_ok=True)
    bin_path = out_prefix + ".bin"
    hqx_path = out_prefix + ".hqx"
    with open(bin_path, "wb") as f:
        f.write(macbin)

    binhex_py = os.path.normpath(
        os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools", "binhex.py")
    )
    subprocess.check_call([sys.executable, binhex_py, bin_path, hqx_path])
    subprocess.check_call([sys.executable, binhex_py, "--compare", hqx_path, bin_path])
    print("Packed %s: main=sec %d + 0x%X, PEF=%d B, rsrc=%d B -> %s & %s" % (
        mac_name, sec, val, len(pef), len(rsrc), bin_path, hqx_path))


if __name__ == "__main__":
    main()
