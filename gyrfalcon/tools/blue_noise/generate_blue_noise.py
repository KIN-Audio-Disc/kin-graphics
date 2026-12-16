#!/usr/bin/env python3
"""Offline, deterministic blue-noise threshold-map generator (prototype).

PROTOTYPE / HONEST SCOPE
------------------------
This is a *prototype*, not the full JAX SOTA optimizer from Bart Wronski's
2020-04-26 write-up.  There is no numpy/scipy/jax/torch on this host, so
everything here is pure Python stdlib:

  * a toroidal void-and-cluster generator supplies the seed ranking;
  * a *bounded* refinement pass uses direct DFT sums for a small set of
    low-frequency modes plus a sorted-value (histogram) loss, with explicit
    analytic gradients hand-written below -- no claimed autodiff framework;
  * the result is rank-snapped to an exact 256-entry uniform histogram and
    emitted as a C header.

Runtime on the device stays a threshold lookup + add: this program never runs
on the device and the emitted table is tiny (1024 bytes).  The generator is
offline tooling only; it is not linked into firmware and changes no ABI.

Usage: python3 generate_blue_noise.py [--check | --write]
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import random
import re
import sys
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, Iterable, List, Sequence, Tuple

# ---------------------------------------------------------------------------
# Fixed parameters.  No flags beyond --check/--write/--help: determinism is a
# property of these constants, not of CLI state.
# ---------------------------------------------------------------------------
SIZE = 32
SEED = 20260426  # date of the referenced Wronski article
CELLS = SIZE * SIZE
ITERATIONS = 24  # bounded refinement step count (reported in metrics)
GAUSSIAN_SIGMA = 1.5
GAUSSIAN_RADIUS = 5  # 3.33 sigma, and < SIZE/2 so no kernel wrap collision

# Refinement weights (explicit loss: hist + low-frequency + spectrum spread).
W_HIST = 1.0
W_LOW = 1.0
W_UNIFORM = 0.10
LEARNING_RATE = 0.08
UNIFORM_EPS = 1e-6

# Asserted quality gates, also re-checked by --check and the unit tests.
LOW_FREQUENCY_ENERGY_MAX = 0.05  # fraction of AC power in the 8 lowest modes
SPECTRUM_FLATNESS_MIN = 0.35  # geometric/arithmetic power mean, radii 2..10

OUT_DIR = Path(__file__).resolve().parent / "out"
HEADER_NAME = "blue_noise_32x32.h"
METRICS_NAME = "blue_noise_32x32.metrics.json"
HEADER_GUARD = "GYRFALCON_TOOLS_BLUE_NOISE_32X32_H"

PARAMS: Dict[str, object] = {
    "algorithm": "void_and_cluster+bounded_direct_dft_sort",
    "size": SIZE,
    "seed": SEED,
    "iterations": ITERATIONS,
    "gaussian_sigma": GAUSSIAN_SIGMA,
    "gaussian_radius": GAUSSIAN_RADIUS,
    "w_hist": W_HIST,
    "w_low": W_LOW,
    "w_uniform": W_UNIFORM,
    "learning_rate": LEARNING_RATE,
    "uniform_eps": UNIFORM_EPS,
}


@dataclass(frozen=True)
class Timing:
    seed_s: float
    refine_s: float
    metrics_s: float

    def render(self) -> str:
        total = self.seed_s + self.refine_s + self.metrics_s
        return (
            f"timings: void_and_cluster={self.seed_s:.3f}s "
            f"refine={self.refine_s:.3f}s metrics={self.metrics_s:.3f}s "
            f"total={total:.3f}s"
        )


@dataclass(frozen=True)
class Artifacts:
    pattern: bytes  # 1024 threshold bytes
    header: bytes
    metrics: bytes
    metrics_obj: dict
    generator_sha256: str
    parameter_sha256: str


def canonical_json(obj: object) -> bytes:
    return json.dumps(obj, sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode("ascii")


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def generator_sha256() -> str:
    """Hash the generator source itself -- provenance embedded in the header."""
    return sha256(Path(__file__).resolve().read_bytes())


def parameter_sha256() -> str:
    return sha256(canonical_json(PARAMS))


# ---------------------------------------------------------------------------
# 1. Void-and-cluster seed (toroidal Gaussian energy, incremental updates).
# ---------------------------------------------------------------------------
def gaussian_offsets() -> List[Tuple[int, int, float]]:
    weights = [math.exp(-(d * d) / (2.0 * GAUSSIAN_SIGMA * GAUSSIAN_SIGMA))
               for d in range(-GAUSSIAN_RADIUS, GAUSSIAN_RADIUS + 1)]
    normalizer = sum(weights) ** 2
    offsets = []
    for dy in range(-GAUSSIAN_RADIUS, GAUSSIAN_RADIUS + 1):
        for dx in range(-GAUSSIAN_RADIUS, GAUSSIAN_RADIUS + 1):
            offsets.append((dy, dx, weights[dy + GAUSSIAN_RADIUS] *
                            weights[dx + GAUSSIAN_RADIUS] / normalizer))
    return offsets


def void_and_cluster(seed: int = SEED) -> List[int]:
    """Return the 1024 positions in void-and-cluster rank order.

    First half: add a 1 at the largest void (minimum filtered energy).
    Second half: add a 1 at the tightest remaining cluster (maximum energy).
    The energy field is maintained incrementally; every choice is broken by
    lowest index so the same seed always yields the same bytes.
    """
    offsets = gaussian_offsets()
    rng = random.Random(seed)
    energy = [0.0] * CELLS
    occupied = bytearray(CELLS)
    order: List[int] = []

    def add(position: int) -> None:
        py, px = divmod(position, SIZE)
        for dy, dx, w in offsets:
            y = (py + dy) % SIZE
            x = (px + dx) % SIZE
            energy[y * SIZE + x] += w

    first = rng.randrange(CELLS)
    occupied[first] = 1
    add(first)
    order.append(first)

    for step in range(1, CELLS):
        best_value = 0.0
        best_index = -1
        want_minimum = step < CELLS // 2
        for index in range(CELLS):
            if occupied[index]:
                continue
            value = energy[index]
            if best_index < 0:
                best_value, best_index = value, index
            elif (value < best_value) if want_minimum else (value > best_value):
                best_value, best_index = value, index
        occupied[best_index] = 1
        add(best_index)
        order.append(best_index)
    return order


# ---------------------------------------------------------------------------
# 2. Bounded refinement: direct low-frequency DFT + sorted-histogram loss.
# ---------------------------------------------------------------------------
def mode_coefficients(mode: Tuple[int, int]) -> List[complex]:
    kx, ky = mode
    table = []
    for y in range(SIZE):
        for x in range(SIZE):
            phase = -2.0 * math.pi * (kx * x + ky * y) / SIZE
            table.append(complex(math.cos(phase), math.sin(phase)))
    return table


def low_modes() -> List[Tuple[int, int]]:
    return [(kx, ky) for kx in (-1, 0, 1) for ky in (-1, 0, 1)
            if (kx, ky) != (0, 0)]


def mid_modes() -> List[Tuple[int, int]]:
    modes = []
    for kx in range(-3, 4):
        for ky in range(-3, 4):
            if (kx, ky) == (0, 0):
                continue
            if abs(kx) <= 1 and abs(ky) <= 1:
                continue
            modes.append((kx, ky))
    return modes


def refine(values: List[float]) -> None:
    """In-place gradient descent; gradients below are derived by hand.

    L = W_HIST * mean_i (x[order[i]] - i/M)^2
      + W_LOW  * sum_{k in low} |F_k|^2 / M
      + W_UNIF * var_k(P_k) / (mean_k(P_k)^2 + eps)

    F_k = sum_p x[p] * exp(-2j*pi*k.p/N),  P_k = |F_k|^2 / M.
    The sort contributes only a permutation routing of gradients (the
    ordering itself is treated as a constant, as in the referenced method).
    d|F|^2/dx[p] = 2 * Re(conj(F) * coef_k[p]).
    """
    tables = [(mode, mode_coefficients(mode)) for mode in low_modes() + mid_modes()]
    n_low = len(low_modes())
    k_mid = len(tables) - n_low
    for _ in range(ITERATIONS):
        order = sorted(range(CELLS), key=values.__getitem__)
        grad = [0.0] * CELLS

        # Sorted-value / histogram term.
        for rank, position in enumerate(order):
            grad[position] += W_HIST * 2.0 * (values[position] - rank / CELLS) / CELLS

        # Fourier terms.  F and P are recomputed each bounded step.
        powers: List[float] = []
        fouriers: List[complex] = []
        for mode_index, (mode, coefficients) in enumerate(tables):
            f = 0j
            for p in range(CELLS):
                f += values[p] * coefficients[p]
            fouriers.append(f)
            power = (f.real * f.real + f.imag * f.imag) / CELLS
            powers.append(power)
            if mode_index < n_low:
                factor = W_LOW * 2.0 / CELLS
                conjugate = complex(f.real, -f.imag)
                for p in range(CELLS):
                    grad[p] += factor * (conjugate * coefficients[p]).real
            # Spectrum-uniform term needs the mean power first (below).

        mid_powers = powers[n_low:]
        mean_power = sum(mid_powers) / k_mid
        denominator = mean_power * mean_power + UNIFORM_EPS
        for mode_index, power in enumerate(mid_powers):
            # d(var/mean^2)/dP_k = 2(P_k-mean)/(K*denom); dP_k/dx = 2/M*Re(.)
            scale = W_UNIFORM * 4.0 * (power - mean_power) / (k_mid * denominator * CELLS)
            _, coefficients = tables[n_low + mode_index]
            f = fouriers[n_low + mode_index]
            conjugate = complex(f.real, -f.imag)
            for p in range(CELLS):
                grad[p] += scale * (conjugate * coefficients[p]).real

        for p in range(CELLS):
            updated = values[p] - LEARNING_RATE * grad[p]
            values[p] = 0.0 if updated < 0.0 else (1.0 if updated > 1.0 else updated)


def snap_ranks(values: Sequence[float]) -> bytes:
    """Rank-preserving byte snap: no duplicate ranks, exact 0..255 coverage."""
    order = sorted(range(CELLS), key=values.__getitem__)
    result = bytearray(CELLS)
    for rank, position in enumerate(order):
        result[position] = rank * 256 // CELLS  # each byte value occurs 4x
    return bytes(result)


# ---------------------------------------------------------------------------
# 3. Metrics: separable direct DFT (stdlib only), histogram and flatness.
# ---------------------------------------------------------------------------
def full_spectrum(values: Sequence[float]) -> List[List[complex]]:
    """32x32 DFT via two separable passes, O(2*N^3) with cached twiddles."""
    twiddle = [[complex(math.cos(-2.0 * math.pi * k * n / SIZE),
                        math.sin(-2.0 * math.pi * k * n / SIZE))
                for n in range(SIZE)] for k in range(SIZE)]
    rows = []
    for y in range(SIZE):
        base = y * SIZE
        rows.append([sum(values[base + x] * twiddle[k][x] for x in range(SIZE))
                     for k in range(SIZE)])
    spectrum = []
    for ky in range(SIZE):
        spectrum.append([sum(rows[y][kx] * twiddle[ky][y] for y in range(SIZE))
                         for kx in range(SIZE)])
    return spectrum


def spectrum_power(values: Sequence[float]) -> Dict[Tuple[int, int], float]:
    """Power normalized so that sum(P) = mean(value^2) (Parseval)."""
    spectrum = full_spectrum(values)
    shifted = {}
    for ky in range(SIZE):
        signed_y = ky if ky <= SIZE // 2 else ky - SIZE
        for kx in range(SIZE):
            signed_x = kx if kx <= SIZE // 2 else kx - SIZE
            z = spectrum[ky][kx]
            shifted[(signed_x, signed_y)] = (z.real * z.real + z.imag * z.imag) / CELLS
    return shifted


def low_frequency_energy(power: Dict[Tuple[int, int], float]) -> float:
    denominator = sum(p for k, p in power.items() if k != (0, 0))
    if denominator <= 0.0:
        return 1.0
    numerator = sum(p for k, p in power.items()
                    if k in ((1, 0), (-1, 0), (0, 1), (0, -1),
                             (1, 1), (1, -1), (-1, 1), (-1, -1)))
    return numerator / denominator


def spectrum_flatness(power: Dict[Tuple[int, int], float]) -> float:
    band = [p for (kx, ky), p in power.items()
            if 4 <= kx * kx + ky * ky <= 100]
    arithmetic = sum(band) / len(band)
    geometric = math.exp(sum(math.log(p) for p in band) / len(band))
    return geometric / arithmetic if arithmetic > 0.0 else 0.0


def histogram_cdf_error(pattern: bytes) -> float:
    counts = [0] * 256
    for byte in pattern:
        counts[byte] += 1
    cumulative = 0
    error = 0.0
    for value in range(256):
        cumulative += counts[value]
        error = max(error, abs(cumulative / CELLS - (value + 1) / 256.0))
    return error


def compute_metrics(pattern: bytes) -> Tuple[float, float]:
    normalized = [b / 255.0 for b in pattern]
    power = spectrum_power(normalized)
    return low_frequency_energy(power), spectrum_flatness(power)


# ---------------------------------------------------------------------------
# 4. Artifact construction and validation.
# ---------------------------------------------------------------------------
BYTE_TOKEN = re.compile(r"0x([0-9A-Fa-f]{2})")


def render_header(pattern: bytes, generator_hash: str, parameter_hash: str) -> bytes:
    lines: List[str] = []
    lines.append("/* Generated file -- DO NOT EDIT. Regenerate with:")
    lines.append(" *   python3 gyrfalcon/tools/blue_noise/generate_blue_noise.py --write")
    lines.append(" *")
    lines.append(" * Prototype offline blue-noise generator (pure Python stdlib).")
    lines.append(" * This is NOT the full JAX SOTA optimizer; runtime on device is only")
    lines.append(" * a threshold lookup + add (this tool never runs on the device).")
    lines.append(f" * seed={SEED} tile={SIZE}x{SIZE} iterations={ITERATIONS}")
    lines.append(f" * generator_sha256={generator_hash}")
    lines.append(f" * parameter_sha256={parameter_hash}")
    lines.append(f" * pattern_sha256={sha256(pattern)}")
    lines.append(" */")
    lines.append(f"#ifndef {HEADER_GUARD}")
    lines.append(f"#define {HEADER_GUARD}")
    lines.append("")
    lines.append(f"#define GYRFALCON_BLUE_NOISE_32X32_SIZE {SIZE}")
    lines.append(f"static const unsigned char g_gyrfalcon_blue_noise_32x32[{CELLS}] = {{")
    for row in range(0, CELLS, 16):
        chunk = ", ".join(f"0x{byte:02x}" for byte in pattern[row:row + 16])
        lines.append(f"    {chunk},")
    lines.append("};")
    lines.append("")
    lines.append(f"#endif /* {HEADER_GUARD} */")
    lines.append("")
    return "\n".join(lines).encode("ascii")


def parse_header(header_bytes: bytes) -> List[int]:
    text = header_bytes.decode("ascii")
    values = [int(token, 16) for token in BYTE_TOKEN.findall(text)]
    return values


def validate_header(header_bytes: bytes,
                    expected_generator: str | None = None,
                    expected_parameters: str | None = None) -> List[str]:
    """Independent structural/hash check of a header (no regeneration needed)."""
    errors: List[str] = []
    try:
        text = header_bytes.decode("ascii")
    except UnicodeDecodeError:
        return ["header is not ASCII"]
    values = parse_header(header_bytes)
    if len(values) != CELLS:
        errors.append(f"header has {len(values)} bytes, expected {CELLS}")
    if any(not 0 <= value <= 255 for value in values):
        errors.append("header contains an out-of-range byte")
    if len(values) == CELLS:
        counts = [0] * 256
        for value in values:
            counts[value] += 1
        if any(count != 4 for count in counts):
            bad = sum(1 for count in counts if count != 4)
            errors.append(f"histogram is not uniform: {bad}/256 buckets != 4")
        if histogram_cdf_error(bytes(values)) > 1e-12:
            errors.append("histogram CDF error is non-zero")
        low, flat = compute_metrics(bytes(values))
        if low >= LOW_FREQUENCY_ENERGY_MAX:
            errors.append(f"low-frequency energy {low:.6f} >= {LOW_FREQUENCY_ENERGY_MAX}")
        if flat < SPECTRUM_FLATNESS_MIN:
            errors.append(f"spectrum flatness {flat:.6f} < {SPECTRUM_FLATNESS_MIN}")
        match = re.search(r"pattern_sha256=([0-9a-f]{64})", text)
        if match is None:
            errors.append("header has no pattern_sha256 provenance")
        elif match.group(1) != sha256(bytes(values)):
            errors.append("header pattern_sha256 does not match its byte array")
    match = re.search(r"generator_sha256=([0-9a-f]{64})", text)
    if match is None:
        errors.append("header has no generator_sha256 provenance")
    elif expected_generator is not None and match.group(1) != expected_generator:
        errors.append("header generator_sha256 drifted from the generator source")
    match = re.search(r"parameter_sha256=([0-9a-f]{64})", text)
    if match is None:
        errors.append("header has no parameter_sha256 provenance")
    elif expected_parameters is not None and match.group(1) != expected_parameters:
        errors.append("header parameter_sha256 drifted from the parameters")
    return errors


def validate_metrics(metrics_obj: object, pattern: bytes) -> List[str]:
    errors: List[str] = []
    if not isinstance(metrics_obj, dict):
        return ["metrics is not a JSON object"]
    required = ("tile_size", "seed", "iterations", "histogram_cdf_error",
                "low_frequency_energy", "spectrum_flatness", "pattern_sha256")
    for key in required:
        if key not in metrics_obj:
            errors.append(f"metrics missing {key}")
    if errors:
        return errors
    if metrics_obj["tile_size"] != [SIZE, SIZE]:
        errors.append("metrics tile_size mismatch")
    if metrics_obj["seed"] != SEED:
        errors.append("metrics seed mismatch")
    if metrics_obj["iterations"] != ITERATIONS:
        errors.append("metrics iteration count mismatch")
    if metrics_obj["pattern_sha256"] != sha256(pattern):
        errors.append("metrics pattern_sha256 does not match the header bytes")
    if float(metrics_obj["histogram_cdf_error"]) > 1e-12:
        errors.append("metrics histogram_cdf_error is non-zero")
    low = float(metrics_obj["low_frequency_energy"])
    if not 0.0 <= low < LOW_FREQUENCY_ENERGY_MAX:
        errors.append(f"metrics low-frequency energy {low:.6f} out of range")
    flat = float(metrics_obj["spectrum_flatness"])
    if flat < SPECTRUM_FLATNESS_MIN:
        errors.append(f"metrics spectrum flatness {flat:.6f} too low")
    return errors


def generate() -> Tuple[Artifacts, Timing]:
    t0 = time.perf_counter()
    order = void_and_cluster(SEED)
    t1 = time.perf_counter()
    seed_values = [0.0] * CELLS
    for rank, position in enumerate(order):
        seed_values[position] = rank / CELLS
    values = list(seed_values)
    refine(values)
    pattern = snap_ranks(values)
    t2 = time.perf_counter()

    seed_low, seed_flat = compute_metrics(seed_values)
    low, flat = compute_metrics(pattern)
    cdf_error = histogram_cdf_error(pattern)
    t3 = time.perf_counter()

    generator_hash, parameter_hash = generator_sha256(), parameter_sha256()
    header = render_header(pattern, generator_hash, parameter_hash)
    metrics_obj = {
        "algorithm": ("prototype: void-and-cluster + bounded direct-DFT/sort "
                      "refinement; not full JAX SOTA"),
        "tile_size": [SIZE, SIZE],
        "seed": SEED,
        "iterations": ITERATIONS,
        "histogram_cdf_error": round(cdf_error, 12),
        "low_frequency_energy": round(low, 12),
        "low_frequency_energy_max": LOW_FREQUENCY_ENERGY_MAX,
        "seed_low_frequency_energy": round(seed_low, 12),
        "spectrum_flatness": round(flat, 12),
        "spectrum_flatness_min": SPECTRUM_FLATNESS_MIN,
        "seed_spectrum_flatness": round(seed_flat, 12),
        "unique_ranks": len(set(order)),
        "pattern_sha256": sha256(pattern),
        "generator_sha256": generator_hash,
        "parameter_sha256": parameter_hash,
        "header_sha256": sha256(header),
    }
    metrics = (json.dumps(metrics_obj, sort_keys=True, indent=2) + "\n").encode("ascii")
    artifacts = Artifacts(pattern, header, metrics, metrics_obj,
                          generator_hash, parameter_hash)
    timing = Timing(t1 - t0, t2 - t1, t3 - t2)
    return artifacts, timing


def check_artifacts(header_bytes: bytes, metrics_bytes: bytes,
                    expected: Artifacts) -> List[str]:
    """Fail on any drift from freshly generated bytes, or any invariant break."""
    errors: List[str] = []
    if header_bytes != expected.header:
        errors.append("header bytes differ from regenerated output")
    if metrics_bytes != expected.metrics:
        errors.append("metrics bytes differ from regenerated output")
    errors.extend(validate_header(header_bytes, expected.generator_sha256,
                                  expected.parameter_sha256))
    try:
        metrics_obj = json.loads(metrics_bytes.decode("ascii"))
    except (UnicodeDecodeError, ValueError):
        errors.append("metrics is not valid ASCII JSON")
    else:
        errors.extend(validate_metrics(metrics_obj, expected.pattern))
    return errors


def do_check(out_dir: Path = OUT_DIR) -> int:
    artifacts, timing = generate()
    header_path = out_dir / HEADER_NAME
    metrics_path = out_dir / METRICS_NAME
    missing = [str(path) for path in (header_path, metrics_path) if not path.exists()]
    if missing:
        print("CHECK FAILED: missing " + ", ".join(missing), file=sys.stderr)
        return 1
    errors = check_artifacts(header_path.read_bytes(), metrics_path.read_bytes(), artifacts)
    print(timing.render())
    print(f"pattern_sha256={artifacts.metrics_obj['pattern_sha256']} "
          f"low_frequency_energy={artifacts.metrics_obj['low_frequency_energy']} "
          f"spectrum_flatness={artifacts.metrics_obj['spectrum_flatness']} "
          f"histogram_cdf_error={artifacts.metrics_obj['histogram_cdf_error']}")
    if errors:
        for error in errors:
            print(f"CHECK FAILED: {error}", file=sys.stderr)
        return 1
    print(f"CHECK OK: {header_path} and {metrics_path} match regenerated bytes")
    return 0


def do_write(out_dir: Path = OUT_DIR) -> int:
    artifacts, timing = generate()
    out_dir.mkdir(parents=True, exist_ok=True)
    header_path = out_dir / HEADER_NAME
    metrics_path = out_dir / METRICS_NAME
    header_path.write_bytes(artifacts.header)
    metrics_path.write_bytes(artifacts.metrics)
    print(timing.render())
    print(f"WROTE {header_path} sha256={sha256(artifacts.header)}")
    print(f"WROTE {metrics_path} sha256={sha256(artifacts.metrics)}")
    print(json.dumps(artifacts.metrics_obj, sort_keys=True, indent=2))
    return 0


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Generate and verify an offline 32x32 blue-noise threshold map (prototype).")
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--check", action="store_true",
                       help="regenerate in memory and fail on header/metrics drift (default)")
    group.add_argument("--write", action="store_true",
                       help="regenerate the committed header and metrics JSON")
    args = parser.parse_args(argv)
    if args.write:
        return do_write()
    return do_check()


if __name__ == "__main__":
    raise SystemExit(main())
