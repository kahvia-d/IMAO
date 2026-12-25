"""Offline tests for the visual pitch experiment. No gameplay files required."""

import math
import unittest

import cv2
import numpy as np

from visual_pitch import Tracker, PositionGuard, estimate, extract_strip


class VisualPitchTests(unittest.TestCase):
    def test_known_angles_with_foreground_motion(self):
        f = 640 / math.tan(math.radians(37))
        center = np.array([429.5, 299.5])
        rng = np.random.default_rng(581)
        bearings = rng.uniform(-18, 18, 120)
        elevations = rng.uniform(7, 10, 120)

        def view(yaw, pitch):
            r = np.deg2rad(bearings - yaw)
            h = np.deg2rad(elevations)
            p = math.radians(pitch)
            east, forward, up = np.sin(r) * np.cos(h), np.cos(r) * np.cos(h), np.sin(h)
            depth = forward * math.cos(p) + up * math.sin(p)
            vertical = up * math.cos(p) - forward * math.sin(p)
            return center + f * np.column_stack((east / depth, -vertical / depth))

        for yaw, pitch in [(3, -7.5), (-4, -6), (1, -10)]:
            pairs = np.hstack((view(0, -7.5), view(yaw, pitch)))
            pairs[:35, 2:] += rng.uniform(-45, 45, (35, 2))
            result = estimate(pairs, -7.5, f, center)
            self.assertAlmostEqual(result.pitch, pitch, places=5)
            self.assertAlmostEqual(result.yaw_delta, yaw, places=5)

    def test_occlusion_and_expiry(self):
        tracker = Tracker()
        pattern = np.random.default_rng(73).integers(0, 255, (97, 890), dtype=np.uint8)
        motion = cv2.warpAffine(pattern, np.float32([[1, 0, 1], [0, 1, 2]]), (890, 97))
        tracker.push(pattern, 0)
        self.assertIsNone(tracker.push(np.zeros_like(pattern), 0.04))
        got = tracker.push(motion, 0.12)
        self.assertGreater(got.pitch, -7.5)
        self.assertIsNone(tracker.push(motion, 1.5))
        self.assertIsNone(tracker.push(pattern, 1.55))

    def test_inadequate_evidence(self):
        p = np.tile([350.0, 130.0, 351.0, 135.0], (90, 1))
        self.assertIsNone(estimate(p, -7.5, 850, [429.5, 299.5]))
        with self.assertRaises(ValueError):
            extract_strip(np.zeros((900, 1200, 3), np.uint8))
        frame = np.zeros((1440, 2560, 3), np.uint8)
        frame[314:, :] = 255
        frame[:, :420] = 255
        self.assertFalse(extract_strip(frame).any())

    def test_separated_digit_drops_cannot_confirm_each_other(self):
        guard = PositionGuard()
        missing_digit = (1658, -5068, 344)
        player = (11658, -5068, 344)
        for i, sample in enumerate([missing_digit, player, None, missing_digit, None, player]):
            if sample:
                self.assertIsNone(guard.observe(i * 0.15, sample, 0.99))
        self.assertEqual(guard.observe(0.9, player, 0.99), player)

    def test_stationary_readout_cadence(self):
        position = (11659, -5076, 344)
        guard = PositionGuard()
        self.assertIsNone(guard.observe(0, position, 1))
        self.assertEqual(guard.observe(0.278, position, 1), position)
        self.assertEqual(guard.read(0.62), position)
        self.assertIsNone(guard.read(0.69))
        self.assertEqual(guard.observe(0.70, (11660, -5076, 344), 1), (11660, -5076, 344))
        self.assertIsNone(guard.read(0.92))

    def test_walking_jump_does_not_become_a_reference(self):
        guard = PositionGuard()
        self.assertIsNone(guard.observe(0, (11663, -5088, 345), 0.99))
        self.assertIsNotNone(guard.observe(0.15, (11663, -5089, 345), 0.99))
        self.assertIsNone(guard.observe(0.30, (11664, -5080, 345), 0.91))
        self.assertEqual(guard.read(0.31), (11663, -5089, 345))
        self.assertEqual(guard.observe(0.45, (11664, -5090, 345), 0.99), (11664, -5090, 345))
        self.assertIsNone(guard.observe(0.50, (11665, -5091, 345), 0.2))
        self.assertIsNone(guard.read(0.70))
        self.assertIsNone(guard.observe(1.3, (12000, 1600, 10), 0.99))
        self.assertIsNone(guard.read(1.3))


if __name__ == "__main__":
    unittest.main()
