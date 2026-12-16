#!/usr/bin/env python3
"""Deterministic dataset for the g3 visual fixture (lpf_vis.dat).

A lossless 7th-order Butterworth LPF (fc = 480 MHz) sampled on the run grid
(100..1000 MHz, 91 points) in the exact Qucs dataset spelling the AltAWR
bridge writes: signed 17-digit scientific reals, complex samples as
"re+jmag" with the unsigned magnitude after the 'j'.
"""
import math

N_POINTS = 91
F_START = 1e8
F_STOP = 1e9
FC = 480e6
ORDER = 7


def num(value: float) -> str:
    sign = '+' if value >= 0 else '-'
    return f"{sign}{abs(value):.17e}"


def mag(value: float) -> str:
    return f"{abs(value):.17e}"


def s21(f: float) -> complex:
    m = 1.0 / math.sqrt(1.0 + (f / FC) ** (2 * ORDER))
    phase = -ORDER * math.atan(f / FC)
    return m * (math.cos(phase) + 1j * math.sin(phase))


def s11(f: float) -> complex:
    m21 = abs(s21(f))
    m = math.sqrt(max(0.0, 1.0 - m21 * m21))
    phase = math.atan(3.0 * (f / FC) ** ORDER) - ORDER * math.atan(f / FC)
    return m * (math.cos(phase) + 1j * math.sin(phase))


def main() -> None:
    freqs = [F_START + (F_STOP - F_START) * i / (N_POINTS - 1)
             for i in range(N_POINTS)]
    out = ["<Qucs Dataset 0.0.18>", f"<indep frequency {N_POINTS}>"]
    out += ["  " + num(f) for f in freqs]
    out.append("</indep>")
    for name, fn in (("S[1,1]", s11), ("S[2,1]", s21)):
        out.append(f"<dep {name} frequency>")
        for f in freqs:
            value = fn(f)
            sign = '-' if value.imag < 0 else '+'
            out.append("  " + num(value.real) + sign + "j" + mag(value.imag))
        out.append("</dep>")
    with open("/tmp/qucs_s-g3-smoke/lpf_vis.dat", "w") as stream:
        stream.write("\n".join(out) + "\n")
    print("dataset written")


if __name__ == "__main__":
    main()
