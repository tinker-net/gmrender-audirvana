#!/usr/bin/env python3
"""Generate a short, synthetic stereo DFF fixture with deterministic payload."""
import struct
import sys

def chunk(tag, payload):
    return tag + struct.pack(">Q", len(payload)) + payload + b"\0" * (len(payload) % 2)

def fixture(path, provisional=False, rate=2822400):
    prop = b"SND " + chunk(b"FS  ", struct.pack(">I", rate))
    prop += chunk(b"CHNL", struct.pack(">H", 2) + b"SLFTSRGT")
    prop += chunk(b"CMPR", b"DSD " + bytes([3]) + b"DSD")
    # 100 ms; known bit-pattern, only use with a simulated output.
    data = bytes([0x10, 0x20, 0x11, 0x21, 0x12, 0x22, 0x13, 0x23]) * 8820 + b"\x10\x20"
    audio = b"DSD " + struct.pack(">Q", 0 if provisional else len(data)) + data
    dff = chunk(b"FRM8", b"DSD " + chunk(b"FVER", b"\x01\x05\x00\x00") + chunk(b"PROP", prop) + audio)
    if provisional:
        dff = dff[:4] + struct.pack(">Q", len(dff) - 16) + dff[12:]
    with open(path, "wb") as file:
        file.write(dff)

if __name__ == "__main__":
    rates = [int(a.split("=", 1)[1]) for a in sys.argv[2:] if a.startswith("--rate=")]
    fixture(sys.argv[1], "--provisional" in sys.argv[2:], rates[0] if rates else 2822400)
