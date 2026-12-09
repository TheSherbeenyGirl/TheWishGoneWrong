#!/usr/bin/env python3
"""Synthesises soft placeholder sound effects for The Wish Gone Wrong.

Every effect is written to assets/audio/<name>.wav (44.1 kHz, 16-bit stereo)
ONLY IF no file with that name exists yet (.wav or .ogg): real recordings you
drop in are never overwritten, and replacing a placeholder is just a matter
of putting your own file over it.

Design rules (they are placeholders, but they must not be unpleasant):
  * no clicks or snaps: every sound has an attack of at least a few ms;
  * nothing harsh: everything is low-passed, bells are kept in the mid range
    and peaks are normalised to about -8 dBFS;
  * a short soft reverb glues them together.

Needs numpy and scipy (python -m pip install numpy scipy). Deterministic:
running it twice produces identical files.

Usage: python3 tools/make_placeholder_sfx.py [assets/audio] [--force-placeholders]
  --force-placeholders  regenerate files listed in .placeholder_sfx (files this
                        script made earlier), never anything else.
"""
import os
import sys

import numpy as np
from scipy.io import wavfile
from scipy.signal import butter, fftconvolve, sosfilt

SR = 44100
rng = np.random.default_rng(20261209)


# ---------------------------------------------------------------- toolkit ---
def t_axis(dur):
    return np.arange(int(dur * SR)) / SR


def env(dur, attack=0.01, decay=0.3, hold=0.0):
    """Soft attack (raised cosine), optional hold, exponential decay."""
    t = t_axis(dur)
    a = np.clip(t / max(attack, 1e-4), 0, 1)
    a = 0.5 - 0.5 * np.cos(np.pi * a)
    d = np.where(t < attack + hold, 1.0, np.exp(-(t - attack - hold) / max(decay, 1e-4)))
    return a * d


def swell(dur, peak_at, attack_curve=2.0, release=0.4):
    t = t_axis(dur)
    up = np.clip(t / peak_at, 0, 1) ** attack_curve
    down = np.where(t < peak_at, 1.0, np.exp(-(t - peak_at) / release))
    return up * down


def fade(x, fin=0.005, fout=0.05):
    n = len(x)
    i = min(int(fin * SR), n // 2)
    o = min(int(fout * SR), n // 2)
    if i:
        x[:i] *= np.linspace(0, 1, i)
    if o:
        x[-o:] *= np.linspace(1, 0, o)
    return x


def lp(x, hz, order=2):
    return sosfilt(butter(order, min(hz, SR * 0.45), "low", fs=SR, output="sos"), x)


def hp(x, hz, order=2):
    return sosfilt(butter(order, hz, "high", fs=SR, output="sos"), x)


def bp(x, lo, hi, order=2):
    return sosfilt(butter(order, [lo, min(hi, SR * 0.45)], "band", fs=SR, output="sos"), x)


def noise(dur):
    return rng.standard_normal(int(dur * SR))


def sine(freq, dur, phase=0.0):
    """freq may be a number or an array (glide)."""
    t = t_axis(dur)
    if np.isscalar(freq):
        return np.sin(2 * np.pi * freq * t + phase)
    return np.sin(2 * np.pi * np.cumsum(freq) / SR + phase)


def bell(freq, dur, decay=0.4, attack=0.006, bright=0.35):
    """Soft mallet/bell: a few gently inharmonic partials, upper ones decaying faster."""
    out = np.zeros(int(dur * SR))
    for ratio, amp, dk in ((1.0, 1.0, 1.0), (2.0, 0.35 * bright * 2, 0.6), (2.76, 0.18 * bright * 2, 0.4),
                           (4.07, 0.06 * bright * 2, 0.25)):
        f = freq * ratio
        if f > 7000:
            continue
        out += amp * sine(f, dur, rng.uniform(0, 6.28)) * env(dur, attack, decay * dk)
    return lp(out, 6000)


def pluck(freq, dur, damp=0.996):
    """Karplus-Strong string pluck, low-passed for a soft harp-like tone."""
    n = int(dur * SR)
    period = max(2, int(SR / freq))
    buf = lp(rng.uniform(-1, 1, period), 3000)
    out = np.zeros(n)
    for i in range(n):
        v = buf[i % period]
        out[i] = v
        buf[i % period] = damp * 0.5 * (v + buf[(i + 1) % period])
    return lp(out * env(dur, 0.004, dur * 0.5), 5000)


def place(dst, src, at):
    i = int(at * SR)
    if i >= len(dst):
        return dst
    n = min(len(src), len(dst) - i)
    dst[i:i + n] += src[:n]
    return dst


def silence(dur):
    return np.zeros(int(dur * SR))


def shimmer(dur, lo=1400, hi=3400, count=40, level=0.12, rise=False):
    """Little soft sparkles scattered in time."""
    out = silence(dur)
    for k in range(count):
        at = rng.uniform(0, dur * 0.85) if not rise else (k / count) * dur * 0.8
        f = rng.uniform(lo, hi) if not rise else lo + (hi - lo) * (k / count)
        d = rng.uniform(0.15, 0.4)
        place(out, level * rng.uniform(0.4, 1.0) * sine(f, d, rng.uniform(0, 6)) * env(d, 0.006, d * 0.3), at)
    return lp(out, 6500)


def whoosh(dur, lo=250, hi=2200, peak=0.5, rising=True):
    """Band-passed noise whose band sweeps (rising or falling) under a swell."""
    n = noise(dur)
    t = t_axis(dur) / dur
    lowband, highband = bp(n, lo, lo * 3), bp(n, hi / 3, hi)
    mix = t if rising else 1 - t
    return (lowband * (1 - mix) + highband * mix) * swell(dur, dur * peak, 1.5, dur * 0.25)


def chord(freqs, dur, attack=0.05, decay=1.0, detune=0.003):
    out = silence(dur)
    for f in freqs:
        for d in (-detune, detune):
            out += 0.5 * sine(f * (1 + d), dur, rng.uniform(0, 6)) * env(dur, attack, decay)
            out += 0.12 * sine(2 * f * (1 + d), dur, rng.uniform(0, 6)) * env(dur, attack, decay * 0.6)
    return lp(out / len(freqs), 5000)


def thud(dur, f0=95, f1=55, attack=0.008, decay=0.18):
    f = np.geomspace(f0, f1, int(dur * SR))
    body = sine(f, dur) * env(dur, attack, decay)
    knock = lp(noise(dur), 500) * env(dur, attack, 0.04) * 0.4
    return body + knock


REVERB_IR = None


def reverb(x, wet=0.18, length=0.9):
    global REVERB_IR
    if REVERB_IR is None:
        ir = rng.standard_normal(int(length * SR)) * np.exp(-t_axis(length) / (length / 5))
        REVERB_IR = lp(ir, 3500) / np.sqrt(np.sum(ir ** 2))
    tail = fftconvolve(x, REVERB_IR)[: len(x) + int(length * SR * 0.5)]
    dry = np.concatenate([x, np.zeros(len(tail) - len(x))])
    return dry + wet * tail


def finish(left, right=None, peak_db=-8.0, verb=0.18, loop=False):
    """Stereo, soft reverb, fades, normalise. Loops skip reverb tails and get a seamless crossfade."""
    if right is None:
        # a touch of width: right channel slightly delayed and filtered differently
        right = np.concatenate([np.zeros(int(0.007 * SR)), left])[: len(left)]
        right = 0.85 * right + 0.15 * lp(left, 2500)
    if loop:
        xf = int(0.25 * SR)
        for ch in (left, right):
            ch[:xf] = ch[:xf] * np.linspace(0, 1, xf) + ch[-xf:] * np.linspace(1, 0, xf)
        left, right = left[:-xf], right[:-xf]
    else:
        left, right = reverb(left, verb), reverb(right, verb)
        left, right = fade(left), fade(right)
    st = np.stack([left, right], axis=1)
    st = hp(st.T, 35).T   # no subsonic rumble
    peak = np.max(np.abs(st)) or 1.0
    st *= (10 ** (peak_db / 20)) / peak
    return (np.clip(st, -1, 1) * 32767).astype(np.int16)


# ------------------------------------------------------------------ sounds ---
def smoke_appear():
    d = 2.4
    poof = lp(noise(d), 700) * env(d, 0.03, 0.25) * 0.9
    swirl = bp(noise(d), 300, 1800) * swell(d, 0.9, 1.2, 0.6) * (0.75 + 0.25 * sine(2.3, d))
    air = bp(noise(d), 1500, 4000) * swell(d, 1.1, 1.5, 0.5) * 0.15
    return finish(poof + swirl * 0.7 + air, peak_db=-9)


def lamp_materialize():
    d = 2.4
    out = silence(d)
    for f in (440, 554.4, 659.3, 880):
        glide = f * (1 + 0.03 * t_axis(d) / d)
        out += 0.25 * sine(glide, d, rng.uniform(0, 6)) * swell(d, 1.5, 2.0, 0.6)
    out = lp(out, 4000) + shimmer(d, 1500, 3200, 50, 0.10, rise=True)
    return finish(out, peak_db=-10, verb=0.3)


def lamp_touch():
    d = 0.9
    out = bell(523.3, d, 0.35, 0.01, 0.25) + 0.4 * sine(130.8, d) * env(d, 0.03, 0.35)
    return finish(out, peak_db=-11)


def lamp_shake():
    d = 1.8
    rattle_env = swell(d, 1.5, 1.4, 0.25) * (0.6 + 0.4 * np.abs(sine(np.linspace(14, 22, int(d * SR)), d)))
    metal = sum(a * sine(f, d, rng.uniform(0, 6)) for f, a in ((410, 0.5), (957, 0.25), (1630, 0.1)))
    rattle = (bp(noise(d), 250, 1200) * 0.6 + metal * 0.5) * rattle_env
    return finish(lp(rattle, 2500), peak_db=-11)


def lamp_awaken():
    d = 3.0
    boom = thud(d, 110, 50, 0.015, 0.45) * 1.2
    bloom = chord([220, 277.2, 329.6, 440], d, 0.04, 0.9)
    sparkle = shimmer(d, 1200, 2800, 60, 0.10)
    air = whoosh(d, 300, 2000, 0.05, rising=False) * 0.25
    return finish(boom + bloom * 1.2 + sparkle + air, peak_db=-8, verb=0.3)


def portals_emerge():
    d = 2.4
    out = silence(d)
    for k in range(8):   # one soft whoosh per portal, staggered like the animation (0.1 s)
        w = whoosh(0.8, 300 + 40 * k, 1800 + 120 * k, 0.4, rising=True) * 0.35
        place(out, w, 0.1 * k)
    out += shimmer(d, 1300, 3000, 40, 0.09)
    out += chord([392, 493.9, 587.3], d, 0.6, 0.8) * swell(d, 1.4, 2.0, 0.5) * 0.6
    return finish(out, peak_db=-9, verb=0.25)


def portal_hover():
    d = 0.6
    return finish(bell(659.3, d, 0.3, 0.012, 0.2) + 0.25 * bell(988, d, 0.2, 0.02, 0.1), peak_db=-12)


def portal_select():
    d = 1.2
    out = silence(d)
    for k, f in enumerate((523.3, 659.3, 784, 1046.5)):
        place(out, bell(f, 0.8, 0.35, 0.008, 0.25) * (0.8 if k < 3 else 1.0), 0.07 * k)
    out += shimmer(d, 1500, 3000, 25, 0.07, rise=True)
    return finish(out, peak_db=-9)


def portal_locked():
    d = 0.8
    out = thud(d, 90, 60, 0.012, 0.16)
    for k in range(4):   # muffled little chain clinks
        place(out, lp(bell(rng.uniform(700, 1100), 0.25, 0.06, 0.004, 0.2), 1800) * 0.25, 0.05 + 0.06 * k)
    return finish(out, peak_db=-11)


def portal_coming_soon():
    d = 0.8
    out = place(silence(d), bell(784, 0.6, 0.25, 0.015, 0.15), 0.0)
    place(out, bell(587.3, 0.6, 0.3, 0.015, 0.15) * 0.8, 0.14)
    return finish(lp(out, 2500), peak_db=-13)


def portal_unlock():
    d = 3.4
    out = silence(d)
    out += thud(d, 140, 70, 0.01, 0.12) * 0.6    # the lock gives way
    for k in range(6):   # soft chain links falling away
        place(out, lp(bell(rng.uniform(650, 1000), 0.3, 0.07, 0.004, 0.25), 2000) * 0.18, 0.04 + 0.07 * k)
    place(out, chord([261.6, 329.6, 392, 523.3], 3.0, 0.08, 1.2) * 1.4, 0.15)
    out += shimmer(d, 1200, 3000, 60, 0.09)
    return finish(out, peak_db=-8, verb=0.3)


def transition_whoosh():
    d = 1.6
    rise = whoosh(d, 200, 2500, 0.8, rising=True)
    tone = 0.25 * sine(np.geomspace(110, 220, int(d * SR)), d) * swell(d, 1.3, 2.0, 0.2)
    return finish(rise + tone, peak_db=-10)


def portal_enter():
    d = 1.5
    swirl_rate = np.linspace(3, 12, int(d * SR))
    swirl = bp(noise(d), 250, 1800) * (0.6 + 0.4 * sine(swirl_rate, d)) * swell(d, 1.05, 1.6, 0.15)
    low = 0.3 * sine(np.geomspace(80, 160, int(d * SR)), d) * swell(d, 1.0, 2.0, 0.2)
    pop = place(silence(d), sine(np.geomspace(320, 160, int(0.2 * SR)), 0.2) * env(0.2, 0.006, 0.05) * 0.5, 1.12)
    return finish(swirl + low + lp(pop, 1500), peak_db=-9)


def game_exit():
    d = 1.2
    return finish(whoosh(d, 300, 3000, 0.6, rising=True) + shimmer(d, 1500, 3000, 15, 0.06, rise=True), peak_db=-10)


def return_portals():
    d = 1.4
    out = shimmer(d, 1100, 2600, 35, 0.12) + chord([392, 493.9, 587.3], d, 0.15, 0.6) * 0.6
    return finish(out, peak_db=-11, verb=0.3)


def game_complete():
    d = 1.6
    out = thud(d, 120, 70, 0.008, 0.12) * 0.8
    place(out, bell(784, 1.0, 0.4, 0.008, 0.25), 0.12)
    place(out, bell(1046.5, 1.0, 0.5, 0.008, 0.25), 0.24)
    return finish(out, peak_db=-9)


def ui_hover():
    d = 0.22
    return finish(sine(660, d) * env(d, 0.012, 0.05), peak_db=-18, verb=0.05)


def ui_confirm():
    d = 0.5
    out = bell(880, d, 0.18, 0.008, 0.2)
    place(out, bell(1318.5, 0.4, 0.2, 0.008, 0.2) * 0.8, 0.07)
    return finish(out, peak_db=-12)


def ui_invalid():
    d = 0.5
    out = sine(330, d) * env(d, 0.015, 0.08)
    place(out, sine(262, 0.3) * env(0.3, 0.015, 0.1), 0.13)
    return finish(lp(out, 1500), peak_db=-14)


def rich_serve():
    d = 0.8
    drawer = lp(noise(d), 450) * env(d, 0.006, 0.06) * 0.7
    out = drawer + place(silence(d), bell(1318.5, 0.7, 0.35, 0.006, 0.3) * 0.6, 0.05)
    return finish(out, peak_db=-11)


def rich_coin():
    d = 0.6
    out = silence(d)
    for k in range(3):   # a few coins settling
        f = rng.uniform(1700, 2300)
        c = sum(a * sine(f * r, 0.35, rng.uniform(0, 6)) for r, a in ((1, 1.0), (1.47, 0.4), (2.09, 0.15)))
        place(out, c * env(0.35, 0.003, 0.07) * (1.0 - 0.25 * k), 0.055 * k)
    return finish(lp(out, 5000), peak_db=-12)


def rich_cash():
    d = 0.7
    grains = silence(d)
    for k in range(9):   # paper rustle: short soft noise grains
        g = bp(noise(0.06), 1200, 4500) * env(0.06, 0.008, 0.02)
        place(grains, g * rng.uniform(0.4, 1.0), 0.02 + k * 0.03)
    out = grains * 0.5 + place(silence(d), bell(1567, 0.5, 0.25, 0.006, 0.25) * 0.5, 0.3)
    return finish(out, peak_db=-12)


def rich_wrong():
    d = 0.55
    bonk = sine(np.geomspace(260, 140, int(d * SR)), d) * env(d, 0.008, 0.12)
    wood = 0.3 * sine(520, d) * env(d, 0.004, 0.03)
    return finish(lp(bonk + wood, 1800), peak_db=-11)


def rich_halfway():
    d = 1.0
    out = silence(d)
    for k, f in enumerate((523.3, 659.3, 784, 1046.5)):
        place(out, bell(f, 0.5, 0.18, 0.006, 0.25), 0.08 * k)
    return finish(out, peak_db=-11)


def rich_victory():
    d = 3.8
    out = silence(d)
    for k, f in enumerate((392, 523.3, 659.3, 784)):   # soft brassy arpeggio
        tone = lp(sum(sine(f * h, 0.6) / h for h in range(1, 6)), 1800) * env(0.6, 0.02, 0.3)
        place(out, tone * 0.5, 0.13 * k)
    place(out, chord([523.3, 659.3, 784, 1046.5], 3.0, 0.05, 1.0) * 1.3, 0.55)
    out += shimmer(d, 1700, 2600, 50, 0.07)   # coins raining
    return finish(out, peak_db=-8, verb=0.25)


def cutie_ambience():
    d = 24.25
    t = t_axis(d)
    pad = silence(d)
    for f in (261.6, 329.6, 392, 493.9):   # Cmaj7, slow breathing
        pad += 0.2 * sine(f, d, rng.uniform(0, 6)) * (0.6 + 0.4 * np.sin(2 * np.pi * t / 8 + rng.uniform(0, 6)))
    pad = lp(pad, 1800)
    chimes = silence(d)
    for k in range(18):
        f = rng.choice([1046.5, 1174.7, 1318.5, 1568, 1760])
        place(chimes, bell(f, 1.5, 0.5, 0.02, 0.15) * rng.uniform(0.05, 0.12), rng.uniform(0.5, d - 2))
    air = bp(noise(d), 500, 2500) * 0.02
    return finish(pad + chimes + air, peak_db=-14, loop=True)


def cutie_heart():
    d = 0.45
    bubble = sine(np.geomspace(420, 900, int(0.12 * SR)), 0.12) * env(0.12, 0.006, 0.04)
    out = place(silence(d), bubble, 0) + place(silence(d), bell(1568, 0.35, 0.12, 0.006, 0.15) * 0.3, 0.05)
    return finish(lp(out, 4000), peak_db=-12)


def cutie_golden():
    d = 1.0
    out = silence(d)
    for k, f in enumerate((523.3, 587.3, 659.3, 784, 880, 1046.5, 1174.7, 1318.5)):
        place(out, pluck(f, 0.6) * 0.5, 0.045 * k)
    return finish(out, peak_db=-10, verb=0.3)


def cutie_wrong():
    d = 0.7
    crack = bp(noise(0.08), 1500, 4000) * env(0.08, 0.004, 0.02) * 0.35   # soft, short, filtered
    out = place(silence(d), crack, 0)
    place(out, sine(493.9, 0.3) * env(0.3, 0.015, 0.12) * 0.5, 0.05)
    place(out, sine(415.3, 0.4) * env(0.4, 0.015, 0.18) * 0.5, 0.2)
    return finish(lp(out, 3000), peak_db=-12)


def cutie_milestone():
    d = 1.2
    out = silence(d)
    for k, f in enumerate((659.3, 784, 988)):
        place(out, pluck(f, 0.8) * 0.6, 0.11 * k)
    return finish(out, peak_db=-11, verb=0.3)


def cutie_victory():
    d = 4.2
    out = silence(d)
    for k, f in enumerate((523.3, 659.3, 784, 1046.5, 784, 1046.5, 1318.5)):
        place(out, pluck(f, 1.2) * 0.5, 0.12 * k)
    place(out, chord([349.2, 440, 523.3, 659.3], 3.4, 0.4, 1.4) * 1.2, 0.6)
    return finish(out, peak_db=-8, verb=0.3)


def treat_pickup():
    d = 0.35
    return finish(pluck(659.3, d) + 0.2 * bell(1318.5, d, 0.08, 0.006, 0.1), peak_db=-13)


def treat_place():
    d = 0.7
    scratch = bp(noise(0.16), 1800, 4500) * env(0.16, 0.02, 0.06) * (0.6 + 0.4 * sine(35, 0.16)) * 0.35
    out = place(silence(d), scratch, 0)
    place(out, bell(987.8, 0.55, 0.25, 0.008, 0.25) * 0.7, 0.13)
    return finish(out, peak_db=-11)


def treat_wrong():
    d = 0.65
    fwip = whoosh(0.18, 600, 3000, 0.4, rising=False) * 0.6
    out = place(silence(d), fwip, 0)
    low = (sine(196, 0.45) + sine(207.7, 0.45)) * env(0.45, 0.02, 0.15) * 0.35   # gentle dissonance
    place(out, low, 0.08)
    return finish(lp(out, 2500), peak_db=-12)


def treat_stamp():
    d = 1.3
    out = thud(d, 85, 50, 0.006, 0.12) * 1.2 + lp(noise(d), 900) * env(d, 0.004, 0.035) * 0.4
    place(out, shimmer(1.0, 1300, 2800, 25, 0.12), 0.1)
    return finish(out, peak_db=-8)


def treat_victory():
    d = 3.8
    out = place(silence(d), chord([261.6, 349.2, 392], 1.4, 0.15, 1.0) * 0.9, 0.0)           # sus4
    place(out, chord([261.6, 329.6, 392, 523.3], 3.0, 0.25, 1.5) * 1.2, 0.9)              # resolves
    out += shimmer(d, 1200, 2600, 30, 0.06)
    return finish(out, peak_db=-8, verb=0.35)


def final_cinematic():
    d = 3.6
    boom = sine(np.geomspace(70, 42, int(d * SR)), d) * env(d, 0.04, 0.9)
    rise = whoosh(d, 150, 1500, 0.85, rising=True) * 0.35
    pad = chord([130.8, 196, 261.6], d, 1.2, 1.5) * swell(d, 2.8, 1.5, 0.5) * 0.8
    return finish(boom + rise + pad, peak_db=-8, verb=0.3)


def certificate_stamp():
    d = 1.1
    out = thud(d, 95, 48, 0.006, 0.16) * 1.3 + lp(noise(d), 800) * env(d, 0.004, 0.04) * 0.45
    place(out, shimmer(0.9, 1400, 3000, 30, 0.14), 0.08)
    return finish(out, peak_db=-7)


def confetti():
    d = 2.6
    out = silence(d)
    for k in range(140):   # paper flutter: many tiny, quiet grains thinning out
        at = rng.uniform(0, d * 0.9) ** 1.3 / (d * 0.9) ** 0.3
        g = bp(noise(0.035), 1000, 3200) * env(0.035, 0.006, 0.01)
        place(out, g * rng.uniform(0.1, 0.3), at)
    out += shimmer(d, 1500, 3000, 25, 0.06)
    return finish(lp(out, 4000), peak_db=-13)


def lamp_hum():
    d = 6.25   # 6 s loop + 0.25 s crossfade
    t = t_axis(d)
    hum = 0.6 * sine(110, d) + 0.25 * sine(220.5, d) + 0.08 * sine(330, d)
    hum *= 0.8 + 0.2 * np.sin(2 * np.pi * 0.5 * t)
    sheen = lp(bp(noise(d), 800, 2400) * 0.03, 2500)
    return finish(lp(hum, 900) + sheen, peak_db=-16, loop=True)


def lamp_rub():
    d = 2.25   # 2 s loop + crossfade
    t = t_axis(d)
    stroke = 0.5 + 0.5 * np.abs(np.sin(2 * np.pi * 1.5 * t))   # back-and-forth strokes
    friction = bp(noise(d), 300, 1400) * stroke * 0.7
    warm = 0.25 * sine(196, d) * (0.7 + 0.3 * np.sin(2 * np.pi * 0.5 * t))
    return finish(lp(friction + warm, 1800), peak_db=-14, loop=True)


SOUNDS = {
    "smoke_appear": smoke_appear, "lamp_materialize": lamp_materialize, "lamp_touch": lamp_touch,
    "lamp_shake": lamp_shake, "lamp_awaken": lamp_awaken, "portals_emerge": portals_emerge,
    "lamp_hum": lamp_hum, "lamp_rub": lamp_rub,
    "portal_hover": portal_hover, "portal_select": portal_select, "portal_locked": portal_locked,
    "portal_coming_soon": portal_coming_soon, "portal_unlock": portal_unlock,
    "transition_whoosh": transition_whoosh, "portal_enter": portal_enter, "game_exit": game_exit,
    "return_portals": return_portals, "game_complete": game_complete, "ui_hover": ui_hover,
    "ui_confirm": ui_confirm, "ui_invalid": ui_invalid,
    "rich_serve": rich_serve, "rich_coin": rich_coin, "rich_cash": rich_cash, "rich_wrong": rich_wrong,
    "rich_halfway": rich_halfway, "rich_victory": rich_victory,
    "cutie_ambience": cutie_ambience, "cutie_heart": cutie_heart, "cutie_golden": cutie_golden,
    "cutie_wrong": cutie_wrong, "cutie_milestone": cutie_milestone, "cutie_victory": cutie_victory,
    "treat_pickup": treat_pickup, "treat_place": treat_place, "treat_wrong": treat_wrong,
    "treat_stamp": treat_stamp, "treat_victory": treat_victory, "final_cinematic": final_cinematic,
    "certificate_stamp": certificate_stamp, "confetti": confetti,
    # Deliberately absent: "snap" (no snap click), narrator lines (real recordings only).
}


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    force = "--force-placeholders" in sys.argv
    out_dir = args[0] if args else os.path.join(os.path.dirname(__file__), "..", "assets", "audio")
    ledger_path = os.path.join(out_dir, ".placeholder_sfx")
    ledger = set()
    if os.path.exists(ledger_path):
        ledger = set(open(ledger_path).read().split())
    existing = {f.lower() for f in os.listdir(out_dir)}
    made = 0
    for name, fn in SOUNDS.items():
        taken = f"{name}.wav" in existing or f"{name}.ogg" in existing
        if taken and not (force and name in ledger):
            continue
        wavfile.write(os.path.join(out_dir, f"{name}.wav"), SR, fn())
        ledger.add(name)
        made += 1
        print(f"[sfx] {name}.wav")
        with open(ledger_path, "w") as f:   # after every file, so an interrupted run is still tracked
            f.write("\n".join(sorted(ledger)) + "\n")
    print(f"[sfx] {made} placeholder(s) written, {len(SOUNDS) - made} kept as they were")


if __name__ == "__main__":
    main()
