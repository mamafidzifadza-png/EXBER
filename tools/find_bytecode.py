#!/usr/bin/env python3
"""Read-only helper: follow pointers from a Roblox Instance to a script bytecode buffer.

The buffer format used by the client is a small obfuscated header ("RSB1") followed
by a ZSTD frame. Both the header and the frame are XOR-masked with a key derived
from the first four bytes, so a plain byte search for the ZSTD magic does not work.
"""

import argparse
import ctypes
import ctypes.wintypes as wt
import struct
import sys

PROCESS_VM_READ = 0x0010
PROCESS_QUERY_INFORMATION = 0x0400
ZSTD_MAGIC = b"\x28\xb5\x2f\xfd"
RSB1 = b"RSB1"
MASK_MULT = 41
MAX_DECOMPRESSED = 64 * 1024 * 1024


def is_user_ptr(value: int) -> bool:
    return 0x10000 <= value < 0x00007FFFFFFFFFFF


class Process:
    def __init__(self, pid: int):
        self.kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
        self.kernel32.OpenProcess.restype = wt.HANDLE
        self.kernel32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
        self.handle = self.kernel32.OpenProcess(
            PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, False, pid
        )
        if not self.handle:
            raise OSError(ctypes.get_last_error(), "OpenProcess failed")
        self.kernel32.ReadProcessMemory.restype = wt.BOOL
        self.kernel32.ReadProcessMemory.argtypes = [
            wt.HANDLE,
            wt.LPCVOID,
            wt.LPVOID,
            ctypes.c_size_t,
            ctypes.POINTER(ctypes.c_size_t),
        ]

    def close(self):
        if self.handle:
            self.kernel32.CloseHandle(self.handle)
            self.handle = None

    def read(self, address: int, size: int):
        buffer = ctypes.create_string_buffer(size)
        read = ctypes.c_size_t(0)
        ok = self.kernel32.ReadProcessMemory(
            self.handle,
            ctypes.c_void_p(address),
            buffer,
            size,
            ctypes.byref(read),
        )
        if not ok or read.value != size:
            return None
        return buffer.raw

    def u64(self, address: int):
        data = self.read(address, 8)
        if data is None:
            return None
        return struct.unpack("<Q", data)[0]


def decode_rsb1(data: bytes):
    if len(data) < 12:
        return None
    key = bytearray(4)
    for i in range(4):
        key[i] = ((data[i] ^ RSB1[i]) - i * MASK_MULT) & 0xFF
    decoded = bytearray(12)
    for i in range(12):
        decoded[i] = data[i] ^ ((key[i % 4] + i * MASK_MULT) & 0xFF)
    if decoded[8:12] != ZSTD_MAGIC:
        return None
    size = struct.unpack("<I", decoded[4:8])[0]
    if size > MAX_DECOMPRESSED:
        return None
    return size


def classify(data: bytes):
    if data is None or len(data) < 12:
        return None
    if data[0:4] in (ZSTD_MAGIC, RSB1):
        return ("raw", data[0:4])
    size = decode_rsb1(data)
    if size is not None:
        return ("rsb1", size)
    return None


def scan(proc: Process, module: int, depth: int, limit: int):
    hits = []
    seen = set()

    def check(address: int, path: str):
        if address in seen:
            return
        seen.add(address)
        data = proc.read(address, 16)
        kind = classify(data)
        if kind:
            hits.append((address, kind, path))
            print(f"  hit 0x{address:016X}  {kind[0]} size={kind[1] if kind[0] == 'rsb1' else '-'}  via {path}")

    print(f"module 0x{module:016X}")
    header = proc.read(module, 0x180)
    if header is None:
        print("read module failed")
        return hits

    fields = []
    for off in range(0, 0x180, 8):
        value = struct.unpack_from("<Q", header, off)[0]
        fields.append((off, value))

    for off, value in fields:
        if not is_user_ptr(value):
            continue
        print(f"  +0x{off:03X} -> 0x{value:016X}")
        check(value, f"+0x{off:03X}")
        if depth >= 2:
            child = proc.read(value, 0x80)
            if child is None:
                continue
            for coff in range(0, 0x80, 8):
                cvalue = struct.unpack_from("<Q", child, coff)[0]
                if is_user_ptr(cvalue):
                    check(cvalue, f"+0x{off:03X}->+0x{coff:03X}")
                    if depth >= 3:
                        grand = proc.read(cvalue, 0x80)
                        if grand is None:
                            continue
                        for goff in range(0, 0x80, 8):
                            gvalue = struct.unpack_from("<Q", grand, goff)[0]
                            if is_user_ptr(gvalue):
                                check(gvalue, f"+0x{off:03X}->+0x{coff:03X}->+0x{goff:03X}")
        if len(hits) >= limit:
            break

    if not hits:
        print("no bytecode buffer found within pointer depth")
    return hits


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--pid", type=int, required=True)
    parser.add_argument("--module", type=lambda s: int(s, 0), required=True)
    parser.add_argument("--depth", type=int, default=2)
    parser.add_argument("--limit", type=int, default=32)
    args = parser.parse_args()

    proc = Process(args.pid)
    try:
        scan(proc, args.module, args.depth, args.limit)
    finally:
        proc.close()


if __name__ == "__main__":
    sys.exit(main())
