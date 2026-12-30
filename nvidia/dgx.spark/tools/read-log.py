#!/usr/bin/env python3
"""Read persistent boot logs from an ESP mount.

Usage:
  read-log.py <persistent-log> [--slot N | --slot=N | --all | --raw]
  read-log.py <loader-log> [--raw]

The persistent log is a 1MB file with a 4KB header area and rotating
66048-byte slots (512-byte slot header + 64KB kernel console snapshot).
The loader log is plain text UEFI console output.
"""
import struct
import sys

FILE_HDR_FMT = "<8sIIIIIIIII"
SLOT_HDR_FMT = "<8sIIIII"
FILE_MAGIC = b"SPKLOG01"
SLOT_MAGIC = b"SPKSLOT1"
FILE_HDR_SIZE = 512
SLOT_HDR_SIZE = 512


def parse_file_header(data):
    if len(data) < FILE_HDR_SIZE:
        return None
    vals = struct.unpack_from(FILE_HDR_FMT, data, 0)
    magic, ver, hbytes, boot, active, sbytes, scount, seq, ln, wdt = vals
    if magic != FILE_MAGIC or ver != 1:
        return None
    if hbytes < FILE_HDR_SIZE or sbytes < SLOT_HDR_SIZE or scount == 0:
        return None
    return {
        "version": ver,
        "header_bytes": hbytes,
        "boot_count": boot,
        "active_slot": active,
        "slot_bytes": sbytes,
        "slot_count": scount,
        "seq": seq,
        "len": ln,
        "wdt_status": wdt,
    }


def parse_slot_header(data, off, payload_max=65536):
    if off + SLOT_HDR_SIZE > len(data):
        return None
    vals = struct.unpack_from(SLOT_HDR_FMT, data, off)
    magic, ver, boot, seq, ln, wdt = vals
    if magic != SLOT_MAGIC or ver != 1 or ln > payload_max:
        return None
    return {
        "version": ver,
        "boot_count": boot,
        "seq": seq,
        "len": ln,
        "wdt_status": wdt,
    }


def decode_payload(raw):
    raw = raw.rstrip(b"\x00")
    try:
        return raw.decode("utf-8")
    except UnicodeDecodeError:
        return raw.decode("utf-8", errors="replace")


def main(argv):
    args = [a for a in argv[1:] if not a.startswith("--")]
    flags = {a for a in argv[1:] if a.startswith("--")}
    if not args:
        print(__doc__.strip())
        return 2
    path = args[0]
    with open(path, "rb") as f:
        data = f.read()

    hdr = parse_file_header(data)
    if hdr is None:
        # Plain text (LOADER.LOG or a raw payload dump).
        sys.stdout.write(data.decode("utf-8", errors="replace"))
        return 0

    payload_max = hdr["slot_bytes"] - SLOT_HDR_SIZE
    if "--raw" in flags:
        slot = hdr["active_slot"]
        rest = argv[1:]
        for idx, a in enumerate(rest):
            if a.startswith("--slot="):
                slot = int(a.split("=", 1)[1], 0)
            elif a == "--slot" and idx + 1 < len(rest):
                slot = int(rest[idx + 1], 0)
        if slot < 0 or slot >= hdr["slot_count"]:
            print("slot %d out of range" % slot, file=sys.stderr)
            return 1
        off = hdr["header_bytes"] + slot * hdr["slot_bytes"]
        sh = parse_slot_header(data, off, payload_max)
        if sh is None:
            print("slot %d has no valid header" % slot, file=sys.stderr)
            return 1
        raw = data[off + SLOT_HDR_SIZE:off + SLOT_HDR_SIZE + sh["len"]]
        sys.stdout.buffer.write(raw.rstrip(b"\x00"))
        return 0

    print("boot log: version=%d header=%d boot_count=%d active_slot=%d "
          "slot_bytes=%d slot_count=%d seq=%d len=%d wdt_status=0x%x" % (
              hdr["version"], hdr["header_bytes"], hdr["boot_count"],
              hdr["active_slot"], hdr["slot_bytes"], hdr["slot_count"],
              hdr["seq"], hdr["len"], hdr["wdt_status"]))

    selected = None
    payload_max = hdr["slot_bytes"] - SLOT_HDR_SIZE
    rest = argv[1:]
    for idx, a in enumerate(rest):
        if a.startswith("--slot="):
            selected = int(a.split("=", 1)[1], 0)
        elif a == "--slot" and idx + 1 < len(rest):
            selected = int(rest[idx + 1], 0)
    show_all = "--all" in flags
    for i in range(hdr["slot_count"]):
        off = hdr["header_bytes"] + i * hdr["slot_bytes"]
        sh = parse_slot_header(data, off, payload_max)
        if sh is None:
            continue
        if selected is not None and i != selected:
            continue
        if sh is None:
            continue
        mark = "*" if i == hdr["active_slot"] else " "
        print("%s slot[%d] boot=%d seq=%d len=%d wdt_status=0x%x" % (
            mark, i, sh["boot_count"], sh["seq"], sh["len"],
            sh["wdt_status"]))
        if show_all or selected is not None or i == hdr["active_slot"]:
            raw = data[off + SLOT_HDR_SIZE:off + SLOT_HDR_SIZE + sh["len"]]
            print("----- slot %d payload -----" % i)
            sys.stdout.write(decode_payload(raw))
            if not raw.endswith(b"\n"):
                sys.stdout.write("\n")
            print("----- end slot %d -----" % i)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
