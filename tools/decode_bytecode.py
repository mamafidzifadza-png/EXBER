#!/usr/bin/env python3
"""Read and decode the RSB1 bytecode buffer of a Roblox ModuleScript (read-only)."""

import argparse
import ctypes
import ctypes.wintypes as wt
import struct
import sys

from compression import zstd

PROCESS_VM_READ = 0x0010
PROCESS_QUERY_INFORMATION = 0x0400
RSB1 = b"RSB1"
MASK_MULT = 41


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


def decode_rsb1(blob: bytes):
    if len(blob) < 8:
        raise ValueError("buffer too short")
    key = bytearray(4)
    for i in range(4):
        key[i] = ((blob[i] ^ RSB1[i]) - i * MASK_MULT) & 0xFF
    decoded = bytearray(blob)
    for i in range(len(decoded)):
        decoded[i] ^= (key[i % 4] + i * MASK_MULT) & 0xFF
    if decoded[0:4] != RSB1:
        raise ValueError("bad RSB1 magic")
    size = struct.unpack_from("<I", decoded, 4)[0]
    return size, bytes(decoded[8:])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--pid", type=int, required=True)
    parser.add_argument("--object", type=lambda s: int(s, 0), required=True,
                        help="address of the bytecode object at ModuleScript+0x120")
    parser.add_argument("--raw", action="store_true", help="dump raw decoded bytecode to stdout")
    args = parser.parse_args()

    proc = Process(args.pid)
    try:
        data_ptr = proc.u64(args.object + 0x18)
        size = proc.u64(args.object + 0x28)
        print(f"object   0x{args.object:016X}")
        print(f"data     0x{data_ptr:016X}")
        print(f"size     {size}")
        blob = proc.read(data_ptr, size)
        if blob is None:
            print("read buffer failed")
            return 1
        declared, compressed = decode_rsb1(blob)
        print(f"declared {declared}")
        print(f"zstd     {'ok' if compressed.startswith(b'\x28\xb5\x2f\xfd') else 'bad'}")
        raw = zstd.decompress(compressed)
        print(f"decoded  {len(raw)} bytes")
        print(f"head     {raw[:16].hex(' ')}")
        if args.raw:
            sys.stdout.buffer.write(raw)
    finally:
        proc.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
