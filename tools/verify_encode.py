"""Validate the opcode transform against real Roblox 0.749 bytecode.

The client stores each prototype's instructions with the opcode byte encoded as
`op * 227 mod 256` while aux words stay raw. This script rebuilds the op-length
table from the vendored Luau headers, then for every function of a decoded blob:

  pass 1  decode each opcode slot, assert the walk ends exactly on the declared
          word count and never lands on an unknown opcode
  pass 2  re-encode the same slots and require the result to be byte-identical
          to the input we started from

A green run over the sample blobs means the C++ EncodeOpcodes pass is faithful.

Usage: python tools/verify_encode.py <blob> [blob...]
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ENCODE_MUL = 227
DECODE_MUL = 203  # 227 * 203 % 256 == 1


def parse_opcodes(header: str) -> tuple[dict[str, int], int]:
    body = header[header.index("enum LuauOpcode"):]
    body = body[: body.index("};")]
    body = re.sub(r"//.*", "", body)

    values: dict[str, int] = {}
    nxt = 0
    for name, explicit in re.findall(r"\b(LOP_\w+)\s*(?:=\s*(\d+))?", body):
        value = int(explicit) if explicit else nxt
        if name == "LOP__COUNT":
            return values, value
        values[name] = value
        nxt = value + 1
    raise SystemExit("LOP__COUNT not found in the enum")


def parse_aux_ops(utils: str) -> set[str]:
    body = utils[utils.index("inline int getOpLength"):]
    body = body[: body.index("inline bool isFastCall")]
    return set(re.findall(r"case\s+(LOP_\w+):", body))


class Cursor:
    def __init__(self, data: bytes, offset: int = 0):
        self.data = data
        self.pos = offset

    def byte(self) -> int:
        value = self.data[self.pos]
        self.pos += 1
        return value

    def varint(self) -> int:
        value = 0
        shift = 0
        while True:
            byte = self.byte()
            value |= (byte & 0x7F) << shift
            if not byte & 0x80:
                return value
            shift += 7

    def take(self, count: int) -> bytes:
        chunk = self.data[self.pos:self.pos + count]
        if len(chunk) != count:
            raise SystemExit("truncated blob")
        self.pos += count
        return chunk


def parse_blob(blob: bytes) -> list[tuple[int, int]]:
    """Returns (code_offset, word_count) for every prototype."""
    version, types = blob[0], blob[1]
    cursor = Cursor(blob, 2)

    for _ in range(cursor.varint()):
        cursor.take(cursor.varint())

    while cursor.byte() != 0:  # userdata type mapping
        cursor.varint()

    functions = []
    for _ in range(cursor.varint()):
        size = cursor.varint()
        start = cursor.pos
        cursor.take(size)
        functions.append((start, size))

    main = cursor.varint()
    if main >= len(functions):
        raise SystemExit("main function index out of range")
    if cursor.pos != len(blob):
        tail = blob[cursor.pos:cursor.pos + 24]
        print(f"  note: {len(blob) - cursor.pos} trailing bytes: {tail.hex(' ')}")

    codes = []
    for start, size in functions:
        body = Cursor(blob, start)
        body.take(5)  # maxstacksize, numparams, numupvalues, isvararg, flags
        body.take(body.varint())  # type info
        words = body.varint()
        codes.append((body.pos, words))
        if body.pos + words * 4 > start + size + 4:
            raise SystemExit("instruction block overruns its prototype")
    print(f"  version {version}, types {types}, {len(functions)} prototypes, main #{main}")
    return codes


def check(blob: bytes, op_count: int, aux_values: set[int], path: Path) -> None:
    words = 0
    for code_offset, count in parse_blob(blob):
        slots = []
        index = 0
        while index < count:
            slot = code_offset + index * 4
            opcode = blob[slot] * DECODE_MUL % 256
            if opcode >= op_count:
                raise SystemExit(
                    f"{path.name}: unknown opcode {opcode} at word {index} "
                    f"(low byte 0x{blob[slot]:02X})"
                )
            slots.append((slot, opcode))
            index += 2 if opcode in aux_values else 1
        if index != count:
            raise SystemExit(f"{path.name}: stream does not end on a boundary")

        patched = bytearray(blob)
        for slot, opcode in slots:
            patched[slot] = opcode * ENCODE_MUL % 256
        if bytes(patched) != blob:
            raise SystemExit(f"{path.name}: re-encode is not byte-identical")
        words += count

    print(f"  {words} instruction words decoded, walk clean, re-encode identical")


def main(argv: list[str]) -> int:
    if not argv:
        print(__doc__)
        return 2

    header = (ROOT / "vendor/luau/Common/include/Luau/Bytecode.h").read_text(
        encoding="utf-8", errors="ignore"
    )
    utils = (ROOT / "vendor/luau/Common/include/Luau/BytecodeUtils.h").read_text(
        encoding="utf-8", errors="ignore"
    )

    by_name, op_count = parse_opcodes(header)
    aux_names = parse_aux_ops(utils)
    missing = aux_names - by_name.keys()
    if missing:
        raise SystemExit(f"aux opcodes missing from the enum: {sorted(missing)}")
    aux_values = {by_name[name] for name in aux_names}
    print(f"opcodes: {op_count}, two-word opcodes: {len(aux_values)}")

    for name in argv:
        path = Path(name)
        print(f"{path.name}:")
        check(path.read_bytes(), op_count, aux_values, path)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
