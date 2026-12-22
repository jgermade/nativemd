#!/usr/bin/env python3
"""sndcmp - compare sound (16-bit stereo WAV files) from nativemd and reference emulators
(docs/harness.md, "Sound checks"). Needs numpy.

  sndcmp.py levels WAV [STEP]              RMS of the left channel per STEP seconds (0.5)
  sndcmp.py pitch WAV START LEN            strongest frequency in [START, START+LEN) s
  sndcmp.py bands A B START_A START_B LEN  energy per octave band, A against B (dB)
  sndcmp.py compare A B START LEN [MIN_R]  align B to A's window [START, START+LEN) by
                                           their envelopes; correlation of the aligned log
                                           spectrograms. With MIN_R: exit 1 below it.
  sndcmp.py rom-check A REF... [--norm NAME] -s NAME:START:LEN:CHECKS ...
                                           A (nativemd) against reference machines on the
                                           segments of a test ROM (times in seconds, the
                                           same in every file). CHECKS, letters:
                                           l  level (RMS) within the references' range,
                                              widened by LEVEL_MARGIN either way; with
                                              --norm, relative to each machine's level on
                                              that segment; where the references are
                                              silent, below SILENCE_RMS
                                           p  pitch within PITCH_HZ of every reference
                                           h  the same by its harmonics (2nd to 5th, the
                                              median of each over its number), for a tone
                                              whose fundamental wavers (periodic noise)
                                           s  spectral shape: energy in sixth-octave bands
                                              (100 Hz-8 kHz), overall level removed, within
                                              SHAPE_DB (RMS over the bands; or of how far
                                              apart the references are, if more) of the
                                              nearest reference
                                           e  envelope (RMS every 10 ms) correlates
                                              >= ENVELOPE_R with every reference, after
                                              aligning by up to 0.1 s
                                           Prints each value; exit 1 if any check fails.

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


LEVEL_MARGIN = 1.15
SILENCE_RMS = 50
PITCH_HZ = 0.1
SHAPE_DB = 3.0
ENVELOPE_R = 0.95


def segment(path, start, length):
    rate, a = load(path)
    return rate, a[int(start * rate):int((start + length) * rate)].mean(axis=1)


def peak_hz(rate, seg):
    n = len(seg)
    m = np.abs(np.fft.rfft(seg * np.hanning(n), n * 8))
    return np.fft.rfftfreq(n * 8, 1 / rate)[np.argmax(m)]


def harmonics_hz(rate, seg):
    n, f0 = len(seg), peak_hz(rate, seg)
    m, f = np.abs(np.fft.rfft(seg * np.hanning(n), n * 8)), np.fft.rfftfreq(n * 8, 1 / rate)
    near = [np.abs(f - h * f0) < f0 / 20 for h in range(2, 6)]
    return float(np.median([f[b][np.argmax(m[b])] / h for h, b in zip(range(2, 6), near)]))


def shape(rate, seg):
    n = 16384
    acc, k = 0, 0
    for i in range(0, len(seg) - n, n // 2):
        acc = acc + np.abs(np.fft.rfft(seg[i:i + n] * np.hanning(n))) ** 2
        k += 1
    f = np.fft.rfftfreq(n, 1 / rate)
    edges = 100 * 2 ** (np.arange(0, 6 * np.log2(8000 / 100) + 1) / 6)
    return np.array([10 * np.log10(acc[(f >= lo) & (f < hi)].sum() / (n * n) + 1e-3)
                     for lo, hi in zip(edges, edges[1:])])


def shape_db(ha, hb):
    """RMS difference of two band spectra in dB, their overall level difference removed,
    over the bands where either has energy within 40 dB of its peak."""
    keep = (ha > ha.max() - 40) | (hb > hb.max() - 40)
    d = ha[keep] - hb[keep]
    return float(np.sqrt(np.mean((d - d.mean()) ** 2)))


def envelope(rate, seg, hop=0.01):
    h = int(rate * hop)
    return np.array([seg[i:i + h].std() for i in range(0, len(seg) - h + 1, h)])


def best_envelope_r(ea, eb, max_shift=10):
    best = -2.0
    for s in range(-max_shift, max_shift + 1):
        a = ea[max(0, s):len(ea) + min(0, s)]
        b = eb[max(0, -s):len(eb) + min(0, -s)]
        n = min(len(a), len(b))
        if n > 2 and a[:n].std() > 0 and b[:n].std() > 0:
            best = max(best, np.corrcoef(a[:n], b[:n])[0, 1])
    return best


def rom_check(args):
    files, segs, norm = [], [], None
    i = 0
    while i < len(args):
        if args[i] == '--norm' and i + 1 < len(args):
            norm = args[i + 1]
            i += 2
        elif args[i] == '-s' and i + 1 < len(args):
            name, start, length, checks = args[i + 1].split(':')
            segs.append((name, float(start), float(length), checks))
            i += 2
        else:
            files.append(args[i])
            i += 1
    if len(files) < 2 or not segs:
        sys.exit(__doc__)
    a, refs = files[0], files[1:]
    failed = 0

    def report(ok, text):
        nonlocal failed
        failed += not ok
        print(('  ok    ' if ok else '  FAIL  ') + text)

    # Levels relative to each machine's level on the --norm segment (machines differ in
    # overall gain; what is compared is the balance between sources).
    scale = [1.0] * len(files)
    if norm:
        ns = [x for x in segs if x[0] == norm]
        if not ns:
            sys.exit(f'--norm {norm}: no such segment')
        _, st, ln, _ = ns[0]
        scale = [segment(f, st, ln)[1].std() for f in files]
        print(f'levels relative to {norm} (= 1000 on each machine)')
    for name, start, length, checks in segs:
        print(f'{name} ({start:g}-{start + length:g} s)')
        ra, sa = segment(a, start, length)
        rs = [segment(r, start, length) for r in refs]
        if 'l' in checks:
            la = sa.std() * 1000 / scale[0] if norm else sa.std()
            lr = [s.std() * 1000 / scale[k + 1] if norm else s.std() for k, (_, s) in enumerate(rs)]
            if max(lr) < SILENCE_RMS * (1000 / min(scale) if norm else 1):
                report(sa.std() < SILENCE_RMS, f'silence: rms {sa.std():.0f} (< {SILENCE_RMS})')
            else:
                lo, hi = min(lr) / LEVEL_MARGIN, max(lr) * LEVEL_MARGIN
                report(lo <= la <= hi, f'level {la:.0f}, references {" ".join(f"{x:.0f}" for x in lr)} '
                                       f'(range {lo:.0f}-{hi:.0f})')
        if 'p' in checks or 'h' in checks:
            hz = harmonics_hz if 'h' in checks else peak_hz
            pa, pr = hz(ra, sa), [hz(r, s) for r, s in rs]
            report(all(abs(pa - p) <= PITCH_HZ for p in pr),
                   f'pitch {pa:.2f} Hz, references {" ".join(f"{p:.2f}" for p in pr)}')
        if 's' in checks:
            ha = shape(ra, sa)
            hr = [shape(r, s) for r, s in rs]
            dr = [shape_db(ha, h) for h in hr]
            spread = max([shape_db(x, y) for k, x in enumerate(hr) for y in hr[k + 1:]], default=0.0)
            tol = max(SHAPE_DB, spread)
            report(min(dr) <= tol, f'spectral shape: {" ".join(f"{d:.1f}" for d in dr)} dB from the references, '
                                   f'which are {spread:.1f} apart (<= {tol:.1f} from the nearest)')
        if 'e' in checks:
            ea = envelope(ra, sa)
            cr = [best_envelope_r(ea, envelope(r, s)) for r, s in rs]
            report(min(cr) >= ENVELOPE_R, f'envelope r {" ".join(f"{c:.3f}" for c in cr)} (>= {ENVELOPE_R})')
    print('rom-check: ' + ('all pass' if not failed else f'{failed} check(s) FAIL'))
    sys.exit(1 if failed else 0)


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
    elif cmd == 'rom-check':
        rom_check(args)
    elif cmd == 'compare' and len(args) in (4, 5):
        compare(args[0], args[1], float(args[2]), float(args[3]),
                float(args[4]) if len(args) == 5 else None)
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main(sys.argv)
