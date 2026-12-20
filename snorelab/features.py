"""Sound fingerprint -> feature vector for the snore classifier.

The mic board sends, per sound event, a fingerprint: N_MELS (32) frequency bands x N_FRAMES (186) time steps of
16 ms, one byte each: byte = (dB + 120) * 2. Bands are mel-spaced from 60 Hz to 4 kHz. The same formula is
implemented on the board (firmware/mics_single, fingerprint()) and in mel_from_audio() below, which is only used
for tests and for checking the board's maths.
"""
import numpy as np

N_MELS, RATE, FFT_N, HOP = 32, 8000, 256, 128


def mel_db(raw: bytes, mels: int, frames: int) -> np.ndarray:
    return np.frombuffer(raw, dtype=np.uint8).reshape(mels, frames).astype(np.float32) / 2.0 - 120.0


def mu_decode(raw: bytes) -> np.ndarray:
    q = np.frombuffer(raw, dtype=np.uint8).astype(np.float32) - 128.0
    y = np.abs(q) / 127.0
    x = (np.power(256.0, y) - 1.0) / 255.0
    return np.where(q < 0, -x, x).astype(np.float32)


def _mel_centers(mels=N_MELS, rate=RATE, n=FFT_N):
    hz2mel = lambda f: 2595 * np.log10(1 + f / 700)
    mel2hz = lambda m: 700 * (10 ** (m / 2595) - 1)
    lo, hi = hz2mel(60.0), hz2mel(rate / 2)
    return np.array([mel2hz(lo + (hi - lo) * m / (mels + 1)) * n / rate for m in range(mels + 2)], dtype=np.float32)


def mel_from_audio(x: np.ndarray, mels=N_MELS) -> np.ndarray:
    """Same maths as the board: periodic Hann, 256-point FFT, power / N^2, triangular mel bands, byte code."""
    frames = 1 + (len(x) - FFT_N) // HOP
    win = (0.5 - 0.5 * np.cos(2 * np.pi * np.arange(FFT_N) / FFT_N)).astype(np.float32)
    c = _mel_centers(mels)
    k = np.arange(FFT_N // 2 + 1, dtype=np.float32)
    W = np.zeros((mels, len(k)), dtype=np.float32)
    for m in range(mels):
        c0, c1, c2 = c[m], c[m + 1], c[m + 2]
        lo, hi = int(np.ceil(c0)), int(np.floor(c2))
        for kk in range(lo, min(hi, FFT_N // 2) + 1):
            w = (kk - c0) / (c1 - c0) if kk <= c1 else (c2 - kk) / (c2 - c1)
            if w > 0: W[m, kk] = w
    out = np.zeros((mels, frames), dtype=np.uint8)
    for f in range(frames):
        seg = x[f * HOP: f * HOP + FFT_N] * win
        X = np.fft.rfft(seg)
        p = (X.real ** 2 + X.imag ** 2) / float(FFT_N * FFT_N)
        e = W @ p
        q = (10 * np.log10(e + 1e-14) + 120) * 2
        out[:, f] = np.clip(np.round(q), 0, 255)
    return out


LOW_BANDS = None  # bands whose centre is below ~500 Hz (computed lazily)


def _low_bands(mels):
    c = _mel_centers(mels)[1:-1] * RATE / FFT_N
    return c < 500


def features(mel: np.ndarray, meta: dict) -> np.ndarray:
    """Loudness-independent description of one event (about 150 numbers)."""
    db = mel                                                   # (mels, frames) in dB
    lin = np.power(10.0, db / 10.0)
    e = 10 * np.log10(lin.sum(axis=0) + 1e-14)                 # frame energy envelope
    act = e > e.max() - 15                                     # the event itself, not the quiet around it
    if act.sum() < 2: act = e >= np.sort(e)[-2]
    shape = db - e                                             # spectrum shape per frame (relative to frame energy)
    sa = shape[:, act]
    low = _low_bands(db.shape[0])
    p = lin[:, act] / (lin[:, act].sum(axis=0, keepdims=True) + 1e-20)
    idx = np.arange(db.shape[0])[:, None]
    centroid = (p * idx).sum(axis=0)
    flat = np.exp(np.mean(np.log(lin[:, act] + 1e-20), axis=0)) / (np.mean(lin[:, act], axis=0) + 1e-20)
    lowshare = p[low].sum(axis=0)
    de = np.diff(e[act]) if act.sum() > 2 else np.array([0.0])
    # envelope peaks inside the event (snores: one smooth hump; speech/knocks: many)
    above = (e > e.max() - 6).astype(int)
    bursts = int(np.sum(np.diff(above) == 1) + above[0])
    # band energy modulation (breathing noise is steady, snores flutter at 30-100 Hz -> spread over time)
    mod = np.std(np.diff(db[:, act], axis=1), axis=1) if act.sum() > 2 else np.zeros(db.shape[0])
    f = np.concatenate([
        sa.mean(axis=1), sa.std(axis=1), np.percentile(sa, 90, axis=1), mod,
        [centroid.mean(), centroid.std(), flat.mean(), flat.std(), lowshare.mean(), lowshare.min(), lowshare.max(),
         e.max() - np.median(e), act.sum() * 0.016, bursts, np.std(de), np.max(np.abs(de)),
         float(meta.get("dur", 0)) / 1000.0, float(meta.get("low", 0)), float(meta.get("peak", 0)) - float(meta.get("floor", 0))],
    ]).astype(np.float32)
    return np.nan_to_num(f)
