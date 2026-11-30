#!/usr/bin/env python3
"""sndcmp - compare sound (16-bit stereo WAV files) from nativemd and reference emulators
(docs/harness.md, "Sound checks"). Needs numpy.

  sndcmp.py levels WAV [STEP]              RMS of the left channel per STEP seconds (0.5)
  sndcmp.py pitch WAV START LEN            strongest frequency in [START, START+LEN) s
  sndcmp.py bands A B START_A START_B LEN  energy per octave band, A against B (dB)
  sndcmp.py compare A B START LEN [MIN_R]  align B to A's window [START, START+LEN) by
                                           their envelopes; correlation of the aligned log
                                           spectrograms. With MIN_R: exit 1 below it.

Spectrograms: mono, 2048-point frames every 20 ms, 128 bands from 0 to 8 kHz, log10 of the
energy (+1000). Files of different rates compare as they are (bands are in Hz).
"""
import struct
import sys

import numpy as np


def load(path):
    with open(path, 'rb') as f:
        d = f.read()
    if d[:4] != b'RIFF' or d[8:12] != b'WAVE':
        sys.exit(f'{path}: not a WAV file')
    rate = struct.unpack('<I', d[24:28])[0]
    channels = struct.unpack('<H', d[22:24])[0]
    pos = 12
    while pos + 8 <= len(d):                     # find the data chunk
        cid, size = d[pos:pos + 4], struct.unpack('<I', d[pos + 4:pos + 8])[0]
        if cid == b'data':
            n = min(size, len(d) - pos - 8) // (2 * channels) * channels
            a = np.frombuffer(d[pos + 8:pos + 8 + n * 2], dtype='<i2').astype(float)
            return rate, a.reshape(-1, channels)
        pos += 8 + size + (size & 1)
    sys.exit(f'{path}: no data chunk')


def spectrogram(rate, mono, hop_s=0.02, n=2048, fmax=8000.0, bands=128):
    hop = int(rate * hop_s)
    window = np.hanning(n)
    idx = np.digitize(np.fft.rfftfreq(n, 1 / rate), np.linspace(0, fmax, bands + 1)) - 1
    keep = (idx >= 0) & (idx < bands)
    frames = []
    for i in range(0, len(mono) - n, hop):
        m = np.abs(np.fft.rfft(mono[i:i + n] * window)) ** 2
        frames.append(np.log10(np.bincount(idx[keep], weights=m[keep], minlength=bands) + 1e3))
    return np.array(frames)


def levels(path, step=0.5):
    rate, a = load(path)
    left = a[:, 0]
    out = []
    t = 0.0
    while (t + step) * rate <= len(left):
        seg = left[int(t * rate):int((t + step) * rate)]
        out.append(f'{t:.1f}:{seg.std():.0f}')
        t += step
    print(f'{rate} Hz, {len(left) / rate:.2f} s')
    print(' '.join(out))


def pitch(path, start, length):
    rate, a = load(path)
    seg = a[int(start * rate):int((start + length) * rate)].mean(axis=1)
    n = len(seg)
    m = np.abs(np.fft.rfft(seg * np.hanning(n), n * 8))
    print(f'{np.fft.rfftfreq(n * 8, 1 / rate)[np.argmax(m)]:.2f} Hz')


def bands(pa, pb, ta, tb, length):
    def power(path, t):
        rate, a = load(path)
        seg = a[int(t * rate):int((t + length) * rate)].mean(axis=1)
        n, acc, k = 4096, 0, 0
        for i in range(0, len(seg) - n, n // 2):
            acc = acc + np.abs(np.fft.rfft(seg[i:i + n] * np.hanning(n))) ** 2
            k += 1
        return np.fft.rfftfreq(n, 1 / rate), acc / max(k, 1), seg.std()
    fa, ea, ra = power(pa, ta)
    fb, eb, rb = power(pb, tb)
    print(f'rms A {ra:.0f}  B {rb:.0f}')
    edges = [0, 60, 120, 250, 500, 1000, 2000, 4000, 8000, 16000]
    for lo, hi in zip(edges, edges[1:]):
        a = ea[(fa >= lo) & (fa < hi)].sum() + 1
        b = eb[(fb >= lo) & (fb < hi)].sum() + 1
        print(f'{lo:5d}-{hi:5d} Hz: A {10 * np.log10(a):6.1f} dB  B {10 * np.log10(b):6.1f} dB  '
              f'diff {10 * np.log10(a / b):+5.1f}')


def compare(pa, pb, start, length, min_r=None):
    sa = spectrogram(*(lambda r, a: (r, a.mean(axis=1)))(*load(pa)))
    sb = spectrogram(*(lambda r, a: (r, a.mean(axis=1)))(*load(pb)))
    i0, n = int(start / 0.02), int(length / 0.02)
    if i0 + n > len(sa) or n > len(sb):
        sys.exit('window longer than the files')
    ea = sa[i0:i0 + n].mean(axis=1)
    eb = sb.mean(axis=1)
    best_r, best = -2.0, 0
    for off in range(0, len(sb) - n + 1):
        seg = eb[off:off + n]
        if seg.std() == 0 or ea.std() == 0:
            continue
        r = np.corrcoef(ea, seg)[0, 1]
        if r > best_r:
            best_r, best = r, off
    r = np.corrcoef(sa[i0:i0 + n].ravel(), sb[best:best + n].ravel())[0, 1]
    print(f'B aligned at {best * 0.02:.2f} s (envelope r = {best_r:.3f}); spectrogram r = {r:.3f}')
    if min_r is not None and r < min_r:
        print(f'below {min_r}', file=sys.stderr)
        sys.exit(1)


def main(argv):
    if len(argv) < 3:
        sys.exit(__doc__)
    cmd, args = argv[1], argv[2:]
    if cmd == 'levels':
        levels(args[0], float(args[1]) if len(args) > 1 else 0.5)
    elif cmd == 'pitch' and len(args) == 3:
        pitch(args[0], float(args[1]), float(args[2]))
    elif cmd == 'bands' and len(args) == 5:
        bands(args[0], args[1], float(args[2]), float(args[3]), float(args[4]))
    elif cmd == 'compare' and len(args) in (4, 5):
        compare(args[0], args[1], float(args[2]), float(args[3]),
                float(args[4]) if len(args) == 5 else None)
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main(sys.argv)
