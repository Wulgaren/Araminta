#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""tools/ear_compare.py names a known change made to a synthetic note.

  build/ear-venv/bin/python tests/ear_compare_test.py        (needs build/ear-venv, so tests/run_tests.sh leaves it out)
"""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np
import soundfile

TOOL = Path(__file__).resolve().parents[1] / "tools" / "ear_compare.py"
SR = 44100


def note(f0=220.0, decay=0.5, h3_db=0.0, attack=0.005, gain=0.3, lead=0.0, secs=2.0):
    t = np.arange(int(SR * secs)) / SR
    x = sum(10 ** (h3_db / 20 if k == 3 else 0) / k * np.sin(2 * np.pi * k * f0 * t) for k in range(1, 9))
    x = gain * x * np.exp(-t / decay) * np.minimum(1, t / attack)
    return np.concatenate([np.zeros(int(lead * SR)), x])


class EarCompare(unittest.TestCase):
    def run_tool(self, *clips, ok=True):
        with tempfile.TemporaryDirectory() as d:
            paths = []
            for i, x in enumerate(clips):
                paths.append(Path(d) / f"c{i}.wav")
                soundfile.write(paths[-1], x, SR, subtype="PCM_24")
            png = Path(d) / "out.png"
            r = subprocess.run([sys.executable, TOOL, *paths, "--png", png, "--top", "99"],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode == 0, ok, r.stderr)
            self.assertEqual(png.exists(), ok)
            return r.stdout if ok else r.stderr

    def test_level_and_leading_silence_do_not_count(self):
        out = self.run_tool(note(), note(gain=0.1, lead=0.25))
        self.assertIn("nothing over the just-audible limits", out)
        self.assertIn("turned up 9.5 dB", out)

    def test_quiet_harmonic(self):
        self.assertRegex(self.run_tool(note(), note(h3_db=-6)), r"harmonic 3 \(660 Hz\): ours is 5\.\d dB quieter")

    def test_pitch(self):
        self.assertIn("ours is 20 cents sharp", self.run_tool(note(), note(f0=220 * 2 ** (20 / 1200))))

    def test_short_decay(self):
        self.assertRegex(self.run_tool(note(), note(decay=0.25)),
                         r"decay by 20 dB: ours takes 0\.5\d s, the reference 1\.1\d s")

    def test_slow_attack(self):
        self.assertIn("attack: ours peaks at", self.run_tool(note(), note(attack=0.08)))

    def test_click(self):
        x = note()
        x[SR:] += 0.05 * np.exp(-np.arange(len(x) - SR) / 2000)
        self.assertRegex(self.run_tool(note(), x), r"ours 1, reference 0 \(ours at s: (0\.99|1\.00)")

    def test_noise_between_harmonics(self):
        noise = np.random.default_rng(1).normal(0, 0.01, 2 * SR)
        self.assertIn("power between the harmonics", self.run_tool(note(), note() + noise))

    def test_ranks_the_closest_first(self):
        out = self.run_tool(note(), note(decay=0.1), note(decay=0.45), note(decay=0.3))
        self.assertEqual([line[-6:] for line in out.splitlines()[:3]], ["c2.wav", "c3.wav", "c1.wav"])

    def test_silence_is_an_error(self):
        self.assertIn("silent", self.run_tool(note(), np.zeros(SR), ok=False))


if __name__ == "__main__":
    unittest.main()
