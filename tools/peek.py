#!/usr/bin/env python3
"""Read-only memory inspection for the attached Roblox client.

Two jobs the probe cannot do from C++ yet:

  --read   hex + ascii dump of a target address
  --module follow ModuleScript+0x120 to the bytecode holder and validate the
           RSB1 container properly: the key is only accepted when the XXH32 of
           the unmasked buffer matches, which is what tells us the holder
           layout is really the one we think it is.

Usage:
  python tools/peek.py --pid 4796 --module 0x2D6DD310D20
  python tools/peek.py --pid 4796 --read 0x2D6FF5DF6E0 96
"""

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
SEED = 42

P1, P2, P3, P4, P5 = 0x9E3779B1, 0x85EBCA77, 0xC2B2AE3D, 0x27D4EB2F, 0x165667B1
M32 = 0xFFFFFFFF


class Process:
    def __init__(self, pid):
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
            wt.HANDLE, wt.LPCVOID, wt.LPVOID, ctypes.c_size_t,
            ctypes.POINTER(ctypes.c_size_t),
        ]

    def close(self):
        if self.handle:
            self.kernel32.CloseHandle(self.handle)
            self.handle = None

    def read(self, address, size):
        buf = ctypes.create_string_buffer(size)
        got = ctypes.c_size_t(0)
        ok = self.kernel32.ReadProcessMemory(
            self.handle, ctypes.c_void_p(address), buf, size, ctypes.byref(got)
        )
        if not ok or got.value != size:
            return None
        return buf.raw

    def u64(self, address):
        data = self.read(address, 8)
        return None if data is None else struct.unpack("<Q", data)[0]


def rotl(value, bits):
    return ((value << bits) | (value >> (32 - bits))) & M32


def xxh32(data, seed=SEED):
    length = len(data)
    pos = 0

    if length >= 16:
        v1 = (seed + P1 + P2) & M32
        v2 = (seed + P2) & M32
        v3 = seed
        v4 = (seed - P1) & M32

        def rnd(acc, word):
            acc = (acc + word * P2) & M32
            acc = rotl(acc, 13)
            return (acc * P1) & M32

        while pos <= length - 16:
            v1 = rnd(v1, int.from_bytes(data[pos:pos + 4], "little")); pos += 4
            v2 = rnd(v2, int.from_bytes(data[pos:pos + 4], "little")); pos += 4
            v3 = rnd(v3, int.from_bytes(data[pos:pos + 4], "little")); pos += 4
            v4 = rnd(v4, int.from_bytes(data[pos:pos + 4], "little")); pos += 4
        h = (rotl(v1, 1) + rotl(v2, 7) + rotl(v3, 12) + rotl(v4, 18)) & M32
    else:
        h = (seed + P5) & M32

    h = (h + length) & M32

    while pos + 4 <= length:
        h = (h + int.from_bytes(data[pos:pos + 4], "little") * P3) & M32
        h = (rotl(h, 17) * P4) & M32
        pos += 4
    while pos < length:
        h = (h + data[pos] * P5) & M32
        h = (rotl(h, 11) * P1) & M32
        pos += 1

    h ^= h >> 15
    h = (h * P2) & M32
    h ^= h >> 13
    h = (h * P3) & M32
    h ^= h >> 16
    return h


def unmask(blob):
    """Returns (unmasked buffer, key read out of the first four bytes)."""
    key = bytearray(4)
    for i in range(4):
        key[i] = ((blob[i] ^ RSB1[i]) - i * MASK_MULT) & 0xFF

    out = bytearray(blob)
    for i in range(len(out)):
        out[i] ^= (key[i % 4] + i * MASK_MULT) & 0xFF
    return bytes(out), int.from_bytes(bytes(key), "little")


def dump(data, base):
    for offset in range(0, len(data), 16):
        chunk = data[offset:offset + 16]
        text = "".join(chr(c) if 32 <= c < 127 else "." for c in chunk)
        print(f"{base + offset:016X}  {chunk.hex(' '):<47}  {text}")


def hash_check(proc, holder, stored, plain, code):
    """The first 16 holder bytes look like a digest; if the client checks it, a
    patched buffer must carry a matching one, so identify the algorithm."""
    import hashlib

    head = proc.read(holder, 16)

    def digests(name, data):
        return {
            f"md5({name})": hashlib.md5(data).digest(),
            f"sha1({name})[:16]": hashlib.sha1(data).digest()[:16],
            f"sha256({name})[:16]": hashlib.sha256(data).digest()[:16],
            f"blake2b16({name})": hashlib.blake2b(data, digest_size=16).digest(),
            f"blake2s16({name})": hashlib.blake2s(data, digest_size=16).digest(),
            f"xxh32({name})x2": struct.pack("<II", xxh32(data), xxh32(data, 41)),
        }

    print(f"holder[0:16] {head.hex()}")

    if plain is None:
        print("  (no RSB1 header in this buffer, only stored-data digests apply)")
        sources = [("stored", stored)]
    else:
        sources = [("stored", stored), ("plain", plain)]
        if code is not None:
            sources.append(("code", code))

    candidates = {}
    for name, data in sources:
        candidates.update(digests(name, data))

    # The two qwords may be stored in the opposite order, so test that too.
    swapped = head[8:16] + head[0:8]
    for name, value in candidates.items():
        hit = "HIT " if value in (head, swapped) else "    "
        print(f"  {hit}{name:<22} {value.hex()}")


def describe_module(proc, module, data_offset, size_offset, hashes):
    holder = proc.u64(module + 0x120)
    print(f"module   0x{module:016X}")
    print(f"holder   0x{holder:016X}" if holder else "holder   null")
    if not holder:
        return 1

    data = proc.u64(holder + data_offset)
    size = proc.u64(holder + size_offset)
    print(f"data     0x{data:016X}  size {size}")
    print(f"holder extra: +0x20 {proc.u64(holder + 0x20)}  +0x30 {proc.u64(holder + 0x30)}"
          f"  +0x38 {proc.u64(holder + 0x38)}")
    if not data or not size or size > 1 << 24:
        print("buffer fields look wrong for this holder")
        return 1

    blob = proc.read(data, size)
    if blob is None:
        print("read buffer failed")
        return 1

    plain, key = unmask(blob)
    valid = xxh32(plain) == key
    code = None

    print(f"magic    {blob[:4]!r} -> {plain[:4]!r}")
    print(f"key      0x{key:08X}  xxh32 ok: {valid}")

    if valid:
        print(f"declared {struct.unpack_from('<I', plain, 4)[0]}")
        frame = plain[8:]
        try:
            code = zstd.decompress(frame)
            print(f"zstd     ok, {len(code)} bytes, version {code[0]} types {code[1]}")
        except Exception as error:  # noqa: BLE001 - diagnosis tool
            print(f"zstd     FAILED: {error}")
    else:
        plain = None
        print("container: not mask(RSB1 ...) as built from the first four bytes")

    if hashes:
        hash_check(proc, holder, blob, plain, code)

    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--pid", type=int, required=True)
    ap.add_argument("--module", type=lambda s: int(s, 0))
    ap.add_argument("--read", nargs=2, type=lambda s: int(s, 0), metavar=("ADDR", "SIZE"))
    ap.add_argument("--rsb1", nargs=2, type=lambda s: int(s, 0), metavar=("ADDR", "SIZE"),
                    help="treat the buffer as an RSB1 container and validate it")
    ap.add_argument("--data-offset", type=lambda s: int(s, 0), default=0x18)
    ap.add_argument("--size-offset", type=lambda s: int(s, 0), default=0x28)
    ap.add_argument("--hashes", action="store_true",
                    help="compare the holder's first 16 bytes against candidate digests")
    args = ap.parse_args()

    if args.module is None and args.read is None and args.rsb1 is None:
        ap.print_help()
        return 2

    proc = Process(args.pid)
    try:
        if args.module is not None:
            return describe_module(proc, args.module, args.data_offset, args.size_offset,
                                   args.hashes)
        if args.rsb1 is not None:
            addr, size = args.rsb1
            blob = proc.read(addr, size)
            if blob is None:
                print("read failed")
                return 1

            plain, key = unmask(blob)
            if xxh32(plain) != key:
                print(f"xxh32 MISMATCH (key 0x{key:08X}) - not our container layout")
                dump(blob[:32], addr)
                return 1

            declared = struct.unpack_from("<I", plain, 4)[0]
            print(f"xxh32 ok  key 0x{key:08X}  magic {plain[:4]!r}  declared {declared}")
            try:
                code = zstd.decompress(plain[8:])
            except Exception as error:  # noqa: BLE001 - diagnosis tool
                print(f"zstd FAILED: {error}")
                dump(plain[8:56], addr + 8)
                return 1

            print(f"zstd ok   {len(code)} bytes, version {code[0]} types {code[1]}")
            return 0

        addr, size = args.read
        blob = proc.read(addr, size)
        if blob is None:
            print("read failed")
            return 1
        dump(blob, addr)
    finally:
        proc.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
