"""Compare deko3d readback with the same isolated NV2A draw rendered in OpenGL."""
import argparse
from array import array
from hashlib import sha256
import json
from pathlib import Path
from struct import unpack_from
import sys

BACKGROUND = 0xff302010


def pixels(path, count):
    data = path.read_bytes()
    if len(data) != count * 4:
        raise ValueError(f'{path} contains {len(data)} bytes, expected {count * 4}')
    values = array('I')
    values.frombytes(data)
    if sys.byteorder != 'little':
        values.byteswap()
    return sha256(data).hexdigest(), values


def compare(reference, candidate):
    counts = dict(exact=0, both_drawn=0, ref_only=0, deko_only=0,
                  both_drawn_exact=0, both_drawn_within_1=0)
    for a, b in zip(reference, candidate):
        counts['exact'] += a == b
        if a == BACKGROUND or b == BACKGROUND:
            counts['ref_only'] += a != BACKGROUND
            counts['deko_only'] += b != BACKGROUND
        else:
            counts['both_drawn'] += 1
            counts['both_drawn_exact'] += a == b
            counts['both_drawn_within_1'] += all(
                abs(((a >> s) & 255) - ((b >> s) & 255)) <= 1 for s in (0, 8, 16, 24))
    return counts


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('draw', type=Path)
    parser.add_argument('opengl_argb', type=Path)
    parser.add_argument('deko_argb', type=Path)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    draw = args.draw.read_bytes()
    magic, width, height = unpack_from('<III', draw)
    if magic not in (0x31444e53, 0x32444e53) or not (0 < width <= 1024 and 0 < height <= 1024):
        parser.error('invalid capture header')
    ref_hash, reference = pixels(args.opengl_argb, width * height)
    deko_hash, deko = pixels(args.deko_argb, width * height)
    report = {
        'width': width, 'height': height, 'pixels': width * height,
        'draw_sha256': sha256(draw).hexdigest(),
        'opengl_readback_sha256': ref_hash,
        'deko_readback_sha256': deko_hash,
        **compare(reference, deko),
    }
    serialized = json.dumps(report, indent=2) + '\n'
    if args.output:
        args.output.write_text(serialized, encoding='utf-8')
    print(serialized, end='')


if __name__ == '__main__':
    main()
