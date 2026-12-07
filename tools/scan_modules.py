#!/usr/bin/env python3
"""List ModuleScripts under a Roblox subtree and grade their bytecode holder.

Read-only. Two things matter for the execute path:

  valid RSB1  the holder already carries a bytecode container we can decode, so
              the client had a real blob there and our replacement fits the same
              shape
  no holder   the client never compiled that module yet

Usage: python tools/scan_modules.py --pid 4796 --root 0x2D6D5500830 [--depth 6]
"""

import argparse
import ctypes
import ctypes.wintypes as wt
import struct
import sys

from compression import zstd

PROCESS_VM_READ = 0x0010
PROCESS_QUERY_INFORMATION = 0x0400
NAME, CHILDREN, DESCRIPTOR, EMBEDDED = 0x68, 0x70, 0x18, 0x120
DATA, SIZE = 0x18, 0x28
RSB1 = b"RSB1"
MASK_MULT = 41
P1, P2, P3, P4, P5 = 0x9E3779B1, 0x85EBCA77, 0xC2B2AE3D, 0x27D4EB2F, 0x165667B1
M32 = 0xFFFFFFFF


class Process:
    def __init__(self, pid):
        self.k32 = ctypes.WinDLL("kernel32", use_last_error=True)
        self.k32.OpenProcess.restype = wt.HANDLE
        self.k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
        self.handle = self.k32.OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION,
                                           False, pid)
        if not self.handle:
            raise OSError(ctypes.get_last_error(), "OpenProcess failed")
        self.k32.ReadProcessMemory.restype = wt.BOOL
        self.k32.ReadProcessMemory.argtypes = [
            wt.HANDLE, wt.LPCVOID, wt.LPVOID, ctypes.c_size_t,
            ctypes.POINTER(ctypes.c_size_t),
        ]

    def close(self):
        if self.handle:
            self.k32.CloseHandle(self.handle)
            self.handle = None

    def read(self, address, size):
        buf = ctypes.create_string_buffer(size)
        got = ctypes.c_size_t(0)
        ok = self.k32.ReadProcessMemory(self.handle, ctypes.c_void_p(address), buf,
                                        size, ctypes.byref(got))
        if not ok or got.value != size:
            return None
        return buf.raw

    def u64(self, address):
        data = self.read(address, 8)
        return None if data is None else struct.unpack("<Q", data)[0]

    def text(self, address):
        if not address:
            return ""
        raw = self.read(address + 0x10, 8)
        if raw is None:
            return ""
        length = struct.unpack("<Q", raw)[0]
        if not 0 < length < 512:
            return ""
        if length >= 16:
            data = self.read(address, 8)
            if data is None:
                return ""
            address = struct.unpack("<Q", data)[0]
            if not address:
                return ""
        payload = self.read(address, length)
        if payload is None:
            return ""
        return payload.decode("utf-8", "replace")


def rotl(value, bits):
    return ((value << bits) | (value >> (32 - bits))) & M32


def xxh32(data, seed=42):
    length, pos = len(data), 0
    if length >= 16:
        v = [(seed + P1 + P2) & M32, (seed + P2) & M32, seed, (seed - P1) & M32]
        while pos <= length - 16:
            for i in range(4):
                word = int.from_bytes(data[pos:pos + 4], "little")
                acc = (v[i] + word * P2) & M32
                v[i] = (rotl(acc, 13) * P1) & M32
                pos += 4
        h = (rotl(v[0], 1) + rotl(v[1], 7) + rotl(v[2], 12) + rotl(v[3], 18)) & M32
    else:
        h = (seed + P5) & M32
    h = (h + length) & M32
    while pos + 4 <= length:
        h = (rotl((h + int.from_bytes(data[pos:pos + 4], "little") * P3) & M32, 17) * P4) & M32
        pos += 4
    while pos < length:
        h = (rotl((h + data[pos] * P5) & M32, 11) * P1) & M32
        pos += 1
    h ^= h >> 15
    h = (h * P2) & M32
    h ^= h >> 13
    h = (h * P3) & M32
    return h ^ (h >> 16)


def grade(proc, module):
    holder = proc.u64(module + EMBEDDED)
    if not holder:
        return "no-holder", 0

    data, size = proc.u64(holder + DATA), proc.u64(holder + SIZE)
    if not data or not size or size > 1 << 24:
        return "odd-fields", 0

    blob = proc.read(data, size)
    if blob is None:
        return "unreadable", 0

    key = bytes(((blob[i] ^ RSB1[i]) - i * MASK_MULT) & 0xFF for i in range(4))
    plain = bytes(b ^ ((key[i % 4] + i * MASK_MULT) & 0xFF) for i, b in enumerate(blob))
    if xxh32(plain) != int.from_bytes(key, "little"):
        return "not-rsb1", size

    try:
        code = zstd.decompress(plain[8:])
    except Exception:  # noqa: BLE001 - grading tool
        return "rsb1-bad-zstd", size
    return f"rsb1-v{code[0]}t{code[1]}", size


def children(proc, address):
    container = proc.u64(address + CHILDREN)
    if not container:
        return []
    begin, end = proc.u64(container), proc.u64(container + 8)
    if not begin or not end or end <= begin:
        return []
    count = min((end - begin) // 16, 4096)
    found = []
    for i in range(count):
        child = proc.u64(begin + i * 16)
        if child:
            found.append(child)
    return found


def class_name(proc, address):
    descriptor = proc.u64(address + DESCRIPTOR)
    if not descriptor:
        return ""
    return proc.text(proc.u64(descriptor + 8))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--pid", type=int, required=True)
    ap.add_argument("--root", type=lambda s: int(s, 0), required=True)
    ap.add_argument("--depth", type=int, default=6)
    args = ap.parse_args()

    proc = Process(args.pid)
    good = 0
    try:
        queue = [(args.root, "")]
        for _ in range(args.depth):
            next_queue = []
            for address, prefix in queue:
                for child in children(proc, address):
                    kind = class_name(proc, child)
                    name = proc.text(proc.u64(child + NAME))
                    label = f"{prefix}.{name}" if prefix else name
                    if kind == "ModuleScript":
                        state, size = grade(proc, child)
                        if state.startswith("rsb1"):
                            good += 1
                        print(f"0x{child:016X}  {state:<14} {size:>7}  {label}")
                    next_queue.append((child, label))
            queue = next_queue
    finally:
        proc.close()

    print(f"\n{good} module(s) carry a decodable RSB1 container")
    return 0


if __name__ == "__main__":
    sys.exit(main())