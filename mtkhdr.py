#!/usr/bin/env python3
"""mtkhdr.py NAME INPUT OUTPUT: prepends a 512-byte MediaTek header to INPUT."""
import struct, sys

name, src, dst = sys.argv[1], sys.argv[2], sys.argv[3]
data = open(src, "rb").read()
hdr = struct.pack("<II32s", 0x58881688, len(data), name.encode())  # magic, size, name
hdr += b"\xff" * (512 - len(hdr))
open(dst, "wb").write(hdr + data)
