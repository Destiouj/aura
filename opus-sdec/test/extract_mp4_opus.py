#!/usr/bin/env python3
"""Extract dOps + Opus packets from an MP4/MOV file into PACKETS.bin for host_test.c."""
import struct
import sys


def parse_boxes(buf, start, end):
    pos = start
    while pos + 8 <= end:
        sz = struct.unpack(">I", buf[pos:pos + 4])[0]
        ty = buf[pos + 4:pos + 8]
        hdr = 8
        if sz == 1 and pos + 16 <= end:
            sz = struct.unpack(">Q", buf[pos + 8:pos + 16])[0]
            hdr = 16
        elif sz == 0:
            sz = end - pos
        if sz < hdr or pos + sz > end:
            break
        yield ty, pos + hdr, pos + sz
        pos += sz


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: extract_mp4_opus.py IN.mp4 OUT.bin")
    buf = open(sys.argv[1], "rb").read()

    # Find Opus track stbl
    pre_skip = 312
    channels = 2
    sizes = []
    chunk_offsets = []
    stsc = []

    def walk_stbl(s, e):
        nonlocal pre_skip, channels, sizes, chunk_offsets, stsc
        is_opus = False
        loc_sizes, loc_co, loc_stsc = [], [], []
        for ty, cs, ce in parse_boxes(buf, s, e):
            if ty == b"stsd" and cs + 8 <= ce:
                entry_s = cs + 8
                for ety, ecs, ece in parse_boxes(buf, entry_s, ce):
                    if ety == b"Opus":
                        is_opus = True
                        ver = struct.unpack(">H", buf[ecs + 8:ecs + 10])[0]
                        skip = 28 if ver == 0 else (44 if ver == 1 else 64)
                        for cty, ccs, cce in parse_boxes(buf, ecs + skip, ece):
                            if cty == b"dOps" and cce - ccs >= 11:
                                channels = buf[ccs + 1]
                                pre_skip = struct.unpack(">H", buf[ccs + 2:ccs + 4])[0]
                            elif cty == b"wave":
                                for wty, wcs, wce in parse_boxes(buf, ccs, cce):
                                    if wty == b"dOps" and wce - wcs >= 11:
                                        channels = buf[wcs + 1]
                                        pre_skip = struct.unpack(">H", buf[wcs + 2:wcs + 4])[0]
            elif ty == b"stsz" and cs + 12 <= ce:
                fixed, count = struct.unpack(">II", buf[cs + 4:cs + 12])
                if fixed:
                    loc_sizes = [fixed] * count
                else:
                    loc_sizes = [struct.unpack(">I", buf[cs + 12 + 4 * i:cs + 16 + 4 * i])[0]
                                 for i in range(count)]
            elif ty == b"stco" and cs + 8 <= ce:
                count = struct.unpack(">I", buf[cs + 4:cs + 8])[0]
                loc_co = [struct.unpack(">I", buf[cs + 8 + 4 * i:cs + 12 + 4 * i])[0]
                          for i in range(count)]
            elif ty == b"co64" and cs + 8 <= ce:
                count = struct.unpack(">I", buf[cs + 4:cs + 8])[0]
                loc_co = [struct.unpack(">Q", buf[cs + 8 + 8 * i:cs + 16 + 8 * i])[0]
                          for i in range(count)]
            elif ty == b"stsc" and cs + 8 <= ce:
                count = struct.unpack(">I", buf[cs + 4:cs + 8])[0]
                for i in range(count):
                    fc, spc, _ = struct.unpack(">III", buf[cs + 8 + 12 * i:cs + 20 + 12 * i])
                    loc_stsc.append((fc, spc))
        if is_opus:
            sizes, chunk_offsets, stsc = loc_sizes, loc_co, loc_stsc

    def walk(s, e):
        for ty, cs, ce in parse_boxes(buf, s, e):
            if ty in (b"moov", b"trak", b"mdia", b"minf"):
                walk(cs, ce)
            elif ty == b"stbl":
                walk_stbl(cs, ce)

    walk(0, len(buf))
    if not sizes or not chunk_offsets or not stsc:
        raise SystemExit("No Opus track found in %s" % sys.argv[1])

    out = bytearray(struct.pack(">III", pre_skip, channels, len(sizes)))
    sample_idx = 0
    for ci, off in enumerate(chunk_offsets):
        chunk_num = ci + 1
        spc = stsc[0][1]
        for fc, s_per_c in stsc:
            if chunk_num >= fc:
                spc = s_per_c
            else:
                break
        pos = off
        for _ in range(spc):
            if sample_idx >= len(sizes):
                break
            sz = sizes[sample_idx]
            out += struct.pack(">I", sz) + buf[pos:pos + sz]
            pos += sz
            sample_idx += 1

    with open(sys.argv[2], "wb") as f:
        f.write(out)
    print("Extracted %d Opus packets (%d ch, preSkip=%d)" % (sample_idx, channels, pre_skip))


if __name__ == "__main__":
    main()
