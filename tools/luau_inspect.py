#!/usr/bin/env python3
"""Parse the Luau bytecode of a 0.749 ModuleScript and report opcode encoding.

Read-only. Answers one question: does Roblox encode the 7-bit opcode field
(op * 227 mod 256) or store plain Luau opcodes?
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
        if data is None:
            return None
        return struct.unpack("<Q", data)[0]


def decode_rsb1(blob):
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


class Reader:
    def __init__(self, data, pos=0):
        self.data = data
        self.pos = pos

    def byte(self):
        v = self.data[self.pos]
        self.pos += 1
        return v

    def varint(self):
        v = 0
        shift = 0
        while True:
            b = self.byte()
            v |= (b & 0x7F) << shift
            if not (b & 0x80):
                return v
            shift += 7

    def uint32(self):
        v = struct.unpack_from("<I", self.data, self.pos)[0]
        self.pos += 4
        return v

    def take(self, n):
        v = self.data[self.pos:self.pos + n]
        self.pos += n
        return v


def parse(code_blob):
    r = Reader(code_blob)
    version = r.byte()
    types_version = r.byte()
    nstrings = r.varint()
    strings = [r.take(r.varint()).decode("utf-8", "replace") for _ in range(nstrings)]

    # userdata type mapping: (id, nameRef) pairs terminated by 0
    while True:
        index = r.byte()
        if index == 0:
            break
        r.varint()

    nfuncs = r.varint()
    protos = []
    for _ in range(nfuncs):
        size = r.varint()
        protos.append(r.take(size))

    main = r.varint() if r.pos < len(r.data) else 0
    return {
        "version": version,
        "types_version": types_version,
        "strings": strings,
        "protos": protos,
        "main": main,
    }


def parse_proto(blob):
    r = Reader(blob)
    maxstack = r.byte()
    numparams = r.byte()
    nups = r.byte()
    isvararg = r.byte()
    flags = r.byte()
    r.take(r.varint())  # typeinfo
    sizecode = r.varint()
    code = [r.uint32() for _ in range(sizecode)]
    return {
        "maxstack": maxstack,
        "numparams": numparams,
        "nups": nups,
        "isvararg": isvararg,
        "flags": flags,
        "code": code,
    }


OP_NAMES = [
    "NOP", "BREAK", "LOADNIL", "LOADB", "LOADN", "LOADK", "MOVE", "GETGLOBAL",
    "SETGLOBAL", "GETUPVAL", "SETUPVAL", "CLOSEUPVALS", "GETIMPORT", "GETTABLE",
    "SETTABLE", "GETTABLEKS", "SETTABLEKS", "GETTABLEN", "SETTABLEN",
    "NEWCLOSURE", "NAMECALL", "CALL", "RETURN", "JUMP", "JUMPBACK", "JUMPIF",
    "JUMPIFNOT", "JUMPIFEQ", "JUMPIFLE", "JUMPIFLT", "JUMPIFNOTEQ",
    "JUMPIFNOTLE", "JUMPIFNOTLT", "ADD", "SUB", "MUL", "DIV", "MOD", "POW",
    "ADDK", "SUBK", "MULK", "DIVK", "MODK", "POWK", "AND", "OR", "ANDK", "ORK",
    "CONCAT", "NOT", "MINUS", "LENGTH", "NEWTABLE", "DUPTABLE", "SETLIST",
    "FORNPREP", "FORNLOOP", "FORGLOOP", "FORGPREP_INEXT", "FASTCALL3",
    "FORGPREP_NEXT", "NATIVECALL", "GETVARARGS", "DUPCLOSURE", "PREPVARARGS",
    "LOADKX", "JUMPX", "FASTCALL", "COVERAGE", "CAPTURE", "SUBRK", "DIVRK",
    "FASTCALL1", "FASTCALL2", "FASTCALL2K", "FORGPREP", "JUMPXEQKNIL",
    "JUMPXEQKB", "JUMPXEQKN", "JUMPXEQKS", "IDIV", "IDIVK", "GETUDATAKS",
    "SETUDATAKS", "NAMECALLUDATA", "NEWCLASSMEMBER", "CALLFB", "CMPPROTO",
    "FASTPCALL", "NEWCLASS", "CONSTRUCT", "FINCONSTRUCT", "GETPRIVATEFIELD",
    "SETPRIVATEFIELD",
]


def op_name(op):
    return OP_NAMES[op] if 0 <= op < len(OP_NAMES) else f"?{op}"


def opcode_stats(words, name, decode=None, limit=10):
    hist = {}
    invalid = 0
    for w in words:
        op = w & 0xFF
        if decode is not None:
            op = decode(op)
        hist[op] = hist.get(op, 0) + 1
        if op >= len(OP_NAMES):
            invalid += 1
    top = sorted(hist.items(), key=lambda kv: -kv[1])[:limit]
    print(f"  {name}: {len(hist)} distinct, invalid: {invalid}, top: "
          + ", ".join(f"{op_name(k)}:{v}" for k, v in top))
    return hist, invalid


def decode_op(op):
    # inverse of op * 227 mod 256
    return (op * 227) % 256


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--pid", type=int, required=True)
    ap.add_argument("--module", type=lambda s: int(s, 0), required=True)
    ap.add_argument("--save", help="write decoded bytecode here")
    args = ap.parse_args()

    proc = Process(args.pid)
    try:
        holder = proc.u64(args.module + 0x120)
        if not holder:
            print("ModuleScript+0x120 is null (module not loaded)")
            return 1
        data_ptr = proc.u64(holder + 0x18)
        size = proc.u64(holder + 0x28)
        print(f"holder   0x{holder:016X}")
        print(f"data     0x{data_ptr:016X}  size {size}")
        blob = proc.read(data_ptr, size)
        if blob is None:
            print("read buffer failed")
            return 1
        declared, compressed = decode_rsb1(blob)
        code = zstd.decompress(compressed)
        print(f"decoded  {len(code)} bytes (declared {declared})")
        if args.save:
            with open(args.save, "wb") as fh:
                fh.write(code)
        info = parse(code)
        print(f"version {info['version']} types {info['types_version']} "
              f"strings {len(info['strings'])} funcs {len(info['protos'])} main {info['main']}")
        words = []
        for i, proto in enumerate(info["protos"]):
            p = parse_proto(proto)
            words.extend(p["code"])
            if i == info["main"]:
                print(f"main proto: {len(p['code'])} insns, maxstack {p['maxstack']}, "
                      f"params {p['numparams']}, nups {p['nups']}, flags {p['flags']}")
        opcode_stats(words, "raw       ")
        opcode_stats(words, "x203(227)", decode=decode_op)
        if info["protos"]:
            p = parse_proto(info["protos"][info["main"]])
            print("  first 12 main insns:")
            for w in p["code"][:12]:
                print(f"    {w:08X}  op={op_name(w & 0xFF)} A={(w >> 8) & 0xFF} "
                      f"B={(w >> 16) & 0xFF} C={(w >> 24) & 0xFF} D={struct.unpack('<h', struct.pack('<H', (w >> 16) & 0xFFFF))[0]}")
    finally:
        proc.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
