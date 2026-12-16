"""Stdlib unittest suite for the offline blue-noise prototype.

No third-party test runner: `python3 -m unittest discover -s gyrfalcon/tools/blue_noise -v`.
"""

from __future__ import annotations

import contextlib
import io
import json
import re
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import generate_blue_noise as gen  # noqa: E402  (local module, stdlib only)


class BlueNoiseTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.artifacts, cls.timing = gen.generate()
        cls.header = (gen.OUT_DIR / gen.HEADER_NAME).read_bytes()
        cls.metrics_bytes = (gen.OUT_DIR / gen.METRICS_NAME).read_bytes()
        cls.metrics = json.loads(cls.metrics_bytes.decode("ascii"))

    def test_committed_files_match_regeneration(self) -> None:
        self.assertEqual(self.header, self.artifacts.header)
        self.assertEqual(self.metrics_bytes, self.artifacts.metrics)
        self.assertEqual(gen.check_artifacts(self.header, self.metrics_bytes,
                                             self.artifacts), [])

    def test_cli_help_declares_only_real_flags(self) -> None:
        stdout = io.StringIO()
        with contextlib.redirect_stdout(stdout):
            with self.assertRaises(SystemExit) as caught:
                gen.main(["--help"])
        self.assertEqual(caught.exception.code, 0)
        flags = set(re.findall(r"--[a-z][a-z-]*", stdout.getvalue()))
        self.assertEqual(flags, {"--check", "--write", "--help"})

    def test_cli_check_passes_without_writing(self) -> None:
        before = (self.header, self.metrics_bytes)
        stdout, stderr = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            code = gen.main(["--check"])
        self.assertEqual(code, 0, stderr.getvalue())
        self.assertIn("CHECK OK", stdout.getvalue())
        self.assertEqual(before, ((gen.OUT_DIR / gen.HEADER_NAME).read_bytes(),
                                  (gen.OUT_DIR / gen.METRICS_NAME).read_bytes()))

    def test_no_duplicate_ranks_and_exact_histogram(self) -> None:
        values = gen.parse_header(self.header)
        self.assertEqual(len(values), gen.CELLS)
        self.assertEqual(len(set(values)), 256)
        self.assertTrue(all(values.count(v) == 4 for v in range(256)))
        self.assertEqual(gen.histogram_cdf_error(bytes(values)), 0.0)
        self.assertEqual(self.metrics["unique_ranks"], gen.CELLS)

    def test_quality_gates(self) -> None:
        low, flat = gen.compute_metrics([b / 255.0 for b in self.artifacts.pattern])
        self.assertLess(low, gen.LOW_FREQUENCY_ENERGY_MAX)
        self.assertGreaterEqual(flat, gen.SPECTRUM_FLATNESS_MIN)
        self.assertEqual(gen.validate_header(self.header), [])
        self.assertEqual(gen.validate_metrics(self.metrics, self.artifacts.pattern), [])

    def test_refinement_improves_seed_metrics(self) -> None:
        self.assertLess(self.metrics["low_frequency_energy"],
                        self.metrics["seed_low_frequency_energy"])
        self.assertGreater(self.metrics["spectrum_flatness"],
                           self.metrics["seed_spectrum_flatness"])
        self.assertEqual(self.metrics["iterations"], gen.ITERATIONS)

    def test_provenance_digests(self) -> None:
        self.assertRegex(self.header.decode("ascii"), rf"generator_sha256={gen.generator_sha256()}")
        self.assertRegex(self.header.decode("ascii"), rf"parameter_sha256={gen.parameter_sha256()}")
        self.assertRegex(self.header.decode("ascii"),
                         rf"pattern_sha256={gen.sha256(self.artifacts.pattern)}")
        self.assertEqual(self.metrics["header_sha256"], gen.sha256(self.header))
        self.assertEqual(self.metrics["pattern_sha256"], gen.sha256(bytes(gen.parse_header(self.header))))

    def test_deterministic_bytes_for_same_seed(self) -> None:
        second, _ = gen.generate()
        self.assertEqual(second.header, self.header)
        self.assertEqual(second.metrics, self.metrics_bytes)

    def test_negative_control_corrupted_header_byte(self) -> None:
        match = re.search(rb"0x([0-9a-f]{2})", self.header)
        self.assertIsNotNone(match)
        original = match.group(1)
        replacement = b"00" if original != b"00" else b"ff"
        corrupted = self.header[:match.start(1)] + replacement + self.header[match.end(1):]
        errors = gen.check_artifacts(corrupted, self.metrics_bytes, self.artifacts)
        self.assertTrue(errors)
        self.assertTrue(any("header bytes differ" in error for error in errors))
        self.assertTrue(any("pattern_sha256" in error for error in errors))

    def test_negative_control_histogram_outlier(self) -> None:
        values = bytearray(gen.parse_header(self.header))
        zero = values.index(0)
        values[zero] = 1  # bucket 0 -> 3 samples, bucket 1 -> 5 samples
        outlier_header = gen.render_header(bytes(values), self.artifacts.generator_sha256,
                                           self.artifacts.parameter_sha256)
        errors = gen.validate_header(outlier_header)
        self.assertTrue(any("histogram" in error for error in errors), errors)

        outlier_metrics = dict(self.metrics)
        outlier_metrics["histogram_cdf_error"] = 0.25
        metric_errors = gen.validate_metrics(outlier_metrics, self.artifacts.pattern)
        self.assertTrue(any("histogram_cdf_error" in error for error in metric_errors))

        check_errors = gen.check_artifacts(outlier_header, self.metrics_bytes, self.artifacts)
        self.assertTrue(check_errors)

    def test_negative_control_low_frequency_outlier(self) -> None:
        outlier_metrics = dict(self.metrics)
        outlier_metrics["low_frequency_energy"] = 0.5
        errors = gen.validate_metrics(outlier_metrics, self.artifacts.pattern)
        self.assertTrue(any("low-frequency" in error for error in errors), errors)


if __name__ == "__main__":
    unittest.main()
