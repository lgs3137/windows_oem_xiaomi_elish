#!/usr/bin/env python3
"""Validate one elish-camera frame and optionally render a provisional Bayer preview."""
import argparse
import hashlib
import struct
from array import array
from pathlib import Path

HEADER = struct.Struct('<6IQ8I')
WIDTH, HEIGHT, STRIDE = 1632, 1224, 2048
ROW_BYTES = WIDTH * 5 // 4
PATTERNS = ('BGGR', 'GBRG', 'GRBG', 'RGGB')
BEAT = struct.Struct('<Q')


def frame_sentinel(beat):
    return 0xD46FE329A6057B81 ^ ((beat * 0x9E3779B97F4A7C15) & 0xFFFFFFFFFFFFFFFF)


def unpack_row(row):
    pixels = array('H')
    for i in range(0, len(row), 5):
        b0, b1, b2, b3, low = row[i:i+5]
        pixels.extend(((b0 << 2) | (low & 3), (b1 << 2) | ((low >> 2) & 3),
                       (b2 << 2) | ((low >> 4) & 3), (b3 << 2) | (low >> 6)))
    return pixels


def decode(data):
    if len(data) != HEADER.size + STRIDE * HEIGHT:
        raise ValueError(f'unexpected total size {len(data)}')
    version, seq, w, h, pitch, size, qpc, exposure, analog, digital, *reserved = HEADER.unpack_from(data)
    if (version, w, h, pitch, size) != (1, WIDTH, HEIGHT, STRIDE, STRIDE * HEIGHT) or not seq or not qpc or any(reserved):
        raise ValueError('invalid frame header')
    payload = memoryview(data)[HEADER.size:]
    legacy_sentinel = b'\xab' * ROW_BYTES
    pixels = array('H')
    for y in range(h):
        row = payload[y*pitch:y*pitch + ROW_BYTES]
        if row == legacy_sentinel:
            raise ValueError(f'unchanged DMA sentinel on row {y}')
        first_beat = y*pitch // BEAT.size
        whole, tail = divmod(ROW_BYTES, BEAT.size)
        if tail and row[-tail:] == BEAT.pack(frame_sentinel(first_beat + whole))[:tail]:
            raise ValueError(f'unchanged partial DMA beat on row {y}')
        for x, (beat,) in enumerate(BEAT.iter_unpack(row[:whole * BEAT.size])):
            if beat == frame_sentinel(first_beat + x):
                raise ValueError(f'unchanged DMA data on row {y} at byte {x*BEAT.size}')
        pixels.extend(unpack_row(row))
    if min(pixels) == max(pixels):
        raise ValueError('all pixels have the same value')
    return pixels, (seq, qpc, exposure, analog, digital)


def rgb_at(pixels, w, h, x, y, pattern):
    sums = [0, 0, 0]
    counts = [0, 0, 0]
    for row in range(max(0, y-1), min(h, y+2)):
        for col in range(max(0, x-1), min(w, x+2)):
            channel = 'BGR'.index(pattern[(row & 1)*2 + (col & 1)])
            sums[channel] += pixels[row*w + col]
            counts[channel] += 1
    native = 'BGR'.index(pattern[(y & 1)*2 + (x & 1)])
    sums[native] = pixels[y*w+x]
    counts[native] = 1
    return bytes((value // n) >> 2 for value, n in zip(sums, counts))


def write_bmp(path, pixels, pattern):
    pitch = (WIDTH * 3 + 3) & ~3
    body = bytearray(pitch * HEIGHT)
    for y in range(HEIGHT):
        for x in range(WIDTH):
            offset = y*pitch + 3*x
            body[offset:offset+3] = rgb_at(pixels, WIDTH, HEIGHT, x, y, pattern)
    path.write_bytes(struct.pack('<2sIHHI', b'BM', 54 + len(body), 0, 0, 54) +
                     struct.pack('<IiiHHIIiiII', 40, WIDTH, -HEIGHT, 1, 24, 0, len(body), 0, 0, 0, 0) + body)


def write_png(path, pixels, pattern, rotate):
    """Diagnostic bilinear demosaic. Preserve native samples and leave the RAW unchanged."""
    import numpy as np
    from PIL import Image
    src = np.maximum(np.asarray(pixels, dtype=np.float32).reshape(HEIGHT, WIDTH) - 64, 0)
    rgb = np.empty((HEIGHT, WIDTH, 3), dtype=np.float32)
    # Interpolate each colour with the separable [1, 2, 1] kernel.
    def interpolate(a):
        t = np.pad(a, 1, mode='reflect')
        t = t[:, :-2] + 2*t[:, 1:-1] + t[:, 2:]
        return t[:-2] + 2*t[1:-1] + t[2:]
    for channel, colour in enumerate('RGB'):
        mask = np.zeros_like(src)
        for i, site in enumerate(pattern):
            if site == colour:
                mask[i//2::2, i%2::2] = 1
        rgb[:, :, channel] = interpolate(src * mask) / interpolate(mask)
    means = rgb.mean(axis=(0, 1), dtype=np.float64)
    rgb *= np.clip(means[1] / np.maximum(means, 1), 0.5, 3)
    white = max(16, np.percentile(rgb, 99.75))
    image = np.uint8(np.clip(rgb / white, 0, 1)**(1/2.2)*255 + 0.5)
    Image.fromarray(image[::-1, ::-1] if rotate else image).save(path, format='PNG')


def self_test():
    top, bottom = bytes((25, 50, 25, 50, 0x99)), bytes((75, 100, 75, 100, 0x66))
    assert list(unpack_row(top)) == [101, 202, 101, 202]
    assert list(unpack_row(bottom)) == [302, 401, 302, 401]
    tile = unpack_row(top) + unpack_row(bottom)
    assert rgb_at(tile, 4, 2, 1, 0, 'BGGR') == bytes((25, 50, 100))
    assert rgb_at(tile, 4, 2, 0, 0, 'BGGR') == bytes((25, 63, 100))
    header = HEADER.pack(1, 2, WIDTH, HEIGHT, STRIDE, STRIDE * HEIGHT, 9, 128, 128, 1024, *([0]*5))
    rows = tuple(sample*(WIDTH//4) + b'\xab'*(STRIDE-ROW_BYTES) for sample in (top, bottom))
    data = header + b''.join(rows)*(HEIGHT//2)
    pixels, info = decode(data)
    assert (min(pixels), max(pixels), info[:2]) == (101, 401, (2, 9))
    partial = bytearray(data)
    last_offset = (HEIGHT-1)*STRIDE + ((ROW_BYTES-1)//BEAT.size)*BEAT.size
    BEAT.pack_into(partial, HEADER.size + last_offset, frame_sentinel(last_offset // BEAT.size))
    for invalid in (data[:-1], data[:HEADER.size] + b'\xab'*STRIDE + data[HEADER.size+STRIDE:], partial):
        try:
            decode(invalid)
        except ValueError:
            continue
        raise AssertionError('accepted an invalid frame')
    print('PASS synthetic RAW10 unpack, padded stride, header, sentinel and Bayer interpolation')


def main():
    global WIDTH, HEIGHT, STRIDE, ROW_BYTES
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('raw', nargs='?', type=Path)
    parser.add_argument('--bmp', type=Path)
    parser.add_argument('--png', type=Path, help='tone-adjusted RGB preview, requires NumPy and Pillow')
    parser.add_argument('--rotate180', action='store_true', help='rotate the PNG preview only')
    parser.add_argument('--bayer', choices=PATTERNS, help='required for preview; verify the pattern with a colour target')
    sensor = parser.add_mutually_exclusive_group()
    sensor.add_argument('--depth',action='store_true',help='Hi556 2592x1944')
    sensor.add_argument('--rear', action='store_true', help='OV13B10 2104x1560 instead of OV8856')
    parser.add_argument('--self-test', action='store_true')
    args = parser.parse_args()
    if args.depth:
        WIDTH, HEIGHT, STRIDE = 2592, 1944, 3248
        ROW_BYTES = WIDTH * 5 // 4
    if args.rear:
        WIDTH, HEIGHT, STRIDE = 2104, 1560, 2640
        ROW_BYTES = WIDTH * 5 // 4
    if args.self_test:
        self_test()
    if not args.raw:
        if args.bmp or args.png or args.rotate180 or args.bayer or not args.self_test:
            parser.error('specify a RAW input file or --self-test')
        return
    if (args.bmp or args.png) and not args.bayer:
        parser.error('preview requires an explicit --bayer pattern')
    if args.rotate180 and not args.png:
        parser.error('--rotate180 requires --png')
    paths = [p.resolve() for p in (args.raw, args.bmp, args.png) if p]
    if len(set(paths)) != len(paths):
        parser.error('use separate paths for input and outputs')
    data = args.raw.read_bytes()
    pixels, info = decode(data)
    print(f'{WIDTH}x{HEIGHT} RAW10 stride={STRIDE} seq={info[0]} qpc={info[1]} min={min(pixels)} max={max(pixels)}')
    print(f'SHA256 {hashlib.sha256(data).hexdigest()}')
    if args.png:
        write_png(args.png, pixels, args.bayer, args.rotate180)
        print(f'Wrote {args.png} using {args.bayer}')
    if args.bmp:
        write_bmp(args.bmp, pixels, args.bayer)
        print(f'Wrote {args.bmp} using {args.bayer}')


if __name__ == '__main__':
    main()
