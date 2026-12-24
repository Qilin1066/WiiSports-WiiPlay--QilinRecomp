"""Make a checked C++ pipeline seed from one or more renderer journals."""
import argparse
from pathlib import Path
import re
import struct
import sys

from shader_build_common import write_generated

GX_HEADER = struct.Struct("<8sII")
RR7_HEADER = struct.Struct("<8sIIQ")
RR7_KEY_BYTES = 64


def fnv64(data):
    value = 0xCBF29CE484222325
    for byte in data:
        value = ((value ^ byte) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return value


def gx_records(data, path, shape, recover=False):
    if len(data) < GX_HEADER.size:
        raise ValueError(f"{path}: pipeline journal header is incomplete")
    magic, key_bytes, words = GX_HEADER.unpack_from(data)
    if magic != b"POPKEYS1":
        raise ValueError(f"{path}: invalid pipeline journal signature")
    if (key_bytes, words) != shape:
        raise ValueError(f"{path}: pipeline key layout is {key_bytes}/{words}, expected {shape[0]}/{shape[1]}")
    offset = GX_HEADER.size
    result = []
    while offset < len(data):
        kind = data[offset]
        size = 1 + key_bytes + (words * 4 if kind == 1 else 0)
        if kind > 1 or size > len(data) - offset:
            issue = f"{path}: incomplete or invalid pipeline record at byte {offset}"
            if not recover:
                raise ValueError(issue)
            print(f"{issue}; using the complete prefix", file=sys.stderr)
            break
        result.append(data[offset:offset + size])
        offset += size
    return result


def rr7_records(data, path, version):
    if len(data) < RR7_HEADER.size:
        raise ValueError(f"{path}: pipeline journal header is incomplete")
    magic, actual_version, count, checksum = RR7_HEADER.unpack_from(data)
    if magic != b"RR7PKEYS":
        raise ValueError(f"{path}: invalid pipeline journal signature")
    if version != actual_version:
        raise ValueError(f"{path}: pipeline key version is {actual_version}, expected {version}")
    body = data[RR7_HEADER.size:]
    if len(body) != count * RR7_KEY_BYTES or fnv64(body) != checksum:
        raise ValueError(f"{path}: incomplete or damaged pipeline journal")
    return [body[i:i + RR7_KEY_BYTES] for i in range(0, len(body), RR7_KEY_BYTES)]


# The text form of a game's seed (rp/src/pipeline_seed_<game>.txt, embedded by the build and read
# by pipeline_seeds.cpp): one line a pipeline, so a review sees which were added or dropped.
#   # comment
#   POPKEYS1 <key bytes> <words> <pipelines> <fnv64 of the records, hex>
#   u <key, hex>                 the ubershader's pipeline for that key
#   s <key, hex> <words...>      specialised: the shape's words, hex; "v*n" is v n times and
#                                "a,b*n" the pair a b n times
TEXT_MAGIC = "POPKEYS1"


def encode_words(words):
    tokens, i, n = [], 0, len(words)
    while i < n:
        same = i
        while same < n and words[same] == words[i]:
            same += 1
        run = same - i
        pairs = 0
        if i + 1 < n and words[i + 1] != words[i]:
            k = i
            while k + 1 < n and words[k] == words[i] and words[k + 1] == words[i + 1]:
                k += 2
            pairs = (k - i) // 2
        if pairs >= 2 and 2 * pairs > run:
            tokens.append(f"{words[i]:x},{words[i + 1]:x}*{pairs}")
            i += 2 * pairs
        elif run >= 2:
            tokens.append(f"{words[i]:x}*{run}")
            i += run
        else:
            tokens.append(f"{words[i]:x}")
            i += 1
    return " ".join(tokens)


def decode_words(tokens, count, where):
    words = []
    for token in tokens:
        value, _, times = token.partition("*")
        repeat = int(times) if times else 1
        parts = value.split(",")
        if len(parts) > 2 or repeat < 1 or not all(re.fullmatch(r"[0-9a-f]{1,8}", part) for part in parts):
            raise ValueError(f"{where}: invalid word {token!r}")
        words += [int(part, 16) for part in parts] * repeat
    if len(words) != count:
        raise ValueError(f"{where}: {len(words)} words, expected {count}")
    return words


def write_seed_text(path, shape, records, comment):
    body = b"".join(records)
    lines = [f"# {line}" for line in comment] + [f"{TEXT_MAGIC} {shape[0]} {shape[1]} {len(records)} {fnv64(body):016x}"]
    for record in records:
        key = record[1:1 + shape[0]].hex()
        if record[0] == 0:
            lines.append(f"u {key}")
        else:
            words = struct.unpack_from(f"<{shape[1]}I", record, 1 + shape[0])
            lines.append(f"s {key} {encode_words(words)}")
    write_generated(path, lines)


def read_seed_text(path, shape):
    """The seed's journal bytes (header and records), checked against its count and checksum."""
    lines = [line.strip() for line in path.read_text(encoding="utf-8").splitlines()]
    lines = [line for line in lines if line and not line.startswith("#")]
    if not lines:
        raise ValueError(f"{path}: empty pipeline seed")
    head = lines[0].split()
    if len(head) != 5 or head[0] != TEXT_MAGIC or (int(head[1]), int(head[2])) != shape:
        raise ValueError(f"{path}: the first line isn't {TEXT_MAGIC} {shape[0]} {shape[1]} <count> <checksum>")
    body = bytearray()
    for number, line in enumerate(lines[1:], 2):
        fields = line.split()
        where = f"{path}: pipeline {number - 1}"
        if len(fields) < 2 or fields[0] not in ("u", "s") or not re.fullmatch(f"[0-9a-f]{{{2 * shape[0]}}}", fields[1]):
            raise ValueError(f"{where}: invalid line")
        if fields[0] == "u":
            if len(fields) != 2:
                raise ValueError(f"{where}: the ubershader's pipeline has no words")
            body += b"\0" + bytes.fromhex(fields[1])
        else:
            body += b"\1" + bytes.fromhex(fields[1]) + struct.pack(f"<{shape[1]}I", *decode_words(fields[2:], shape[1], where))
    if len(lines) - 1 != int(head[3]) or f"{fnv64(body):016x}" != head[4]:
        raise ValueError(f"{path}: {len(lines) - 1} pipelines or their checksum don't match the first line")
    return GX_HEADER.pack(b"POPKEYS1", *shape) + bytes(body)


def read_seed(path):
    text = path.read_text(encoding="utf-8")
    match = re.fullmatch(r"(?:\s*//[^\n]*\n)*\s*static const unsigned char kPipelineSeed\[\]\s*=\s*"
                         r"\{((?:\s*0x[0-9a-fA-F]{2}\s*,)+)\s*\};\s*", text)
    if not match:
        raise ValueError(f"{path}: invalid generated pipeline seed")
    return bytes(int(word, 16) for word in re.findall(r"0x([0-9a-fA-F]{2})", match[1]))


def version_from(header):
    match = re.search(r"\bkPipelineKeyVersion\s*=\s*(\d+)\s*;", header.read_text(encoding="utf-8"))
    if not match:
        raise ValueError(f"{header}: no pipeline key version")
    return int(match[1])


def main(*, gx_shape=None, version_header=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="validate an existing seed")
    if gx_shape is not None:
        parser.add_argument("--recover-prefix", action="store_true", help="use the complete prefix of a damaged journal")
    parser.add_argument("seed", type=Path, help="generated header, or a game's seed as text (.txt)")
    parser.add_argument("--from-seed", type=Path, action="append", default=[],
                        help="also take the pipelines of an existing seed (header or .txt)")
    parser.add_argument("journals", type=Path, nargs="*", help="renderer journal files")
    args = parser.parse_args()
    recover = getattr(args, "recover_prefix", False)
    if args.check and (args.journals or recover or args.from_seed):
        parser.error("--check takes one seed")
    try:
        version = version_from(version_header) if version_header is not None else None
        if gx_shape is not None:
            def read_records(data, path):
                return gx_records(data, path, gx_shape, recover)
        else:
            def read_records(data, path):
                return rr7_records(data, path, version)
        text_form = gx_shape is not None and args.seed.suffix == ".txt"
        if args.check:
            seed = read_seed_text(args.seed, gx_shape) if text_form else read_seed(args.seed)
            records = read_records(seed, args.seed)
            print(f"{args.seed}: {len(records)} pipelines")
            return 0
        unique = {}
        for path in getattr(args, "from_seed", []):
            seed = read_seed_text(path, gx_shape) if gx_shape is not None and path.suffix == ".txt" else read_seed(path)
            for record in read_records(seed, path):
                unique.setdefault(record, None)
        for path in args.journals:
            for record in read_records(path.read_bytes(), path):
                unique.setdefault(record, None)
        body = b"".join(unique)
        if gx_shape is not None:
            blob = GX_HEADER.pack(b"POPKEYS1", *gx_shape) + body
            columns = 24
            uber = sum(record[0] == 0 for record in unique)
            detail = f"({uber} of the ubershader's, {len(unique) - uber} specialised). The renderer compiles them as the game starts."
        else:
            blob = RR7_HEADER.pack(b"RR7PKEYS", version, len(unique), fnv64(body)) + body
            columns = 16
            detail = f"({len(unique)}), as pipelines.keys holds them. The renderer makes them ahead as the game starts."
        if text_form:
            write_seed_text(args.seed, gx_shape, list(unique), [
                "Generated by tools/make_pipeline_seed.py from the pipelines.keys of test runs (pipeline state only).",
                f"{len(unique)} pipelines: {uber} of the ubershader's, {len(unique) - uber} specialised. The renderer compiles them as the game starts."])
            print(f"{args.seed}: {len(unique)} pipelines, {args.seed.stat().st_size} bytes")
            return 0
        lines = ["// Generated by tools/make_pipeline_seed.py: the pipelines seen while making this build",
                 f"// {detail}", "static const unsigned char kPipelineSeed[] = {"]
        for i in range(0, len(blob), columns):
            lines.append("    " + ", ".join(f"0x{byte:02x}" for byte in blob[i:i + columns]) + ",")
        lines.append("};")
        write_generated(args.seed, lines)
    except (OSError, ValueError) as error:
        print(f"make_pipeline_seed: {error}", file=sys.stderr)
        return 1
    print(f"{args.seed}: {len(unique)} pipelines, {len(blob)} bytes")
    return 0
