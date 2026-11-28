#!/usr/bin/env python3
"""Exercise user-visible behavior against fake kernel operations only."""
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import tempfile
import unittest

BINARY = sys.argv.pop(1)
FIXED = '02:aa:bb:cc:dd:ee'


class CommandLineTests(unittest.TestCase):
    def run_cli(self, *args, **settings):
        environment = os.environ.copy()
        environment.update(settings)
        return subprocess.run([BINARY, *args], env=environment, text=True,
                              capture_output=True, timeout=20)

    def test_help_and_version_succeed(self):
        for flag in ('-h', '--help', '-V', '--version'):
            result = self.run_cli(flag)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_invalid_usage_is_failure(self):
        for args in [(), ('-z',), ('-s',), ('-r',), ('-m',),
                     ('-r', '-p', 'usb0'), ('--all', 'usb0'),
                     ('-r', 'usb0', 'usb0'), ('-s', 'x' * 16),
                     ('-s', 'bad\nname'), ('-s', '00:11:22:33:44:55')]:
            with self.subTest(args=args):
                self.assertNotEqual(self.run_cli(*args).returncode, 0)

    def test_jobs_are_bounded(self):
        for value in ('0', '-1', '+2', '33', '99999999999999999', '2x', ''):
            self.assertNotEqual(self.run_cli('--jobs=' + value, '-s', 'usb0').returncode, 0)

    def test_show_is_default_and_does_not_set(self):
        with tempfile.TemporaryDirectory() as directory:
            events = str(Path(directory) / 'events')
            for args in [('usb0',), ('-s', 'bnep0')]:
                result = self.run_cli(*args, MC_TEST_EVENTS=events)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn('Current MAC:   02:11:22:33:44:55', result.stdout)
                self.assertNotIn('New MAC:', result.stdout)
            self.assertFalse(Path(events).exists())

    def test_usb_and_bluetooth_pan_changes(self):
        result = self.run_cli('-m', FIXED, 'usb0', 'bnep0')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('[usb0]', result.stdout)
        self.assertIn('[bnep0]', result.stdout)
        self.assertEqual(result.stdout.count('New MAC:       ' + FIXED), 2)
        self.assertIn('2 succeeded, 0 failed', result.stdout)

    def test_silent_driver_failures_are_errors(self):
        for mode in ('ignored', 'altered', 'read-failure'):
            result = self.run_cli('-m', FIXED, 'usb0', MC_TEST_MODE=mode)
            self.assertNotEqual(result.returncode, 0, (mode, result.stdout, result.stderr))

    def test_unavailable_permanent_address_is_not_fabricated(self):
        result = self.run_cli('-s', 'usb0', MC_TEST_MODE='no-permanent')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('Permanent MAC: unknown', result.stdout)
        result = self.run_cli('-p', 'usb0', MC_TEST_MODE='no-permanent')
        self.assertNotEqual(result.returncode, 0)
        self.assertNotIn('New MAC:', result.stdout)

    def test_idempotent_explicit_address_is_success(self):
        result = self.run_cli('-m', '02:11:22:33:44:55', 'usb0')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('already set', result.stdout)

    def test_strict_address_validation(self):
        for address in ('gg:11:22:33:44:55', '02:1z:22:33:44:55',
                        '02:+1:22:33:44:55', '03:11:22:33:44:55',
                        '00:00:00:00:00:00', 'ff:ff:ff:ff:ff:ff'):
            self.assertNotEqual(self.run_cli('-m', address, 'usb0').returncode, 0)

    def test_ending_preserves_locally_administered_prefix(self):
        result = self.run_cli('-e', 'usb0')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('New MAC:       02:11:22:', result.stdout)

    def test_explicit_oui(self):
        result = self.run_cli('--oui=00:aa:bb', 'usb0')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('New MAC:       00:aa:bb:', result.stdout)
        for prefix in ('01:aa:bb', 'zz:aa:bb', '00:aa'):
            self.assertNotEqual(self.run_cli('--oui=' + prefix, 'usb0').returncode, 0)

    def test_random_is_local_unicast(self):
        result = self.run_cli('-r', 'usb0')
        self.assertEqual(result.returncode, 0, result.stderr)
        match = re.search(r'New MAC:\s+([0-9a-f]{2}):', result.stdout)
        self.assertIsNotNone(match, result.stdout)
        self.assertEqual(int(match[1], 16) & 3, 2)

    def test_bia_is_global_unicast(self):
        result = self.run_cli('-rb', 'usb0')
        self.assertEqual(result.returncode, 0, result.stderr)
        match = re.search(r'New MAC:\s+([0-9a-f]{2}):', result.stdout)
        self.assertIsNotNone(match, result.stdout)
        self.assertEqual(int(match[1], 16) & 3, 0)

    def test_all_filters_loopback_and_deduplicates(self):
        result = self.run_cli('-m', FIXED, '--all')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('2 succeeded, 0 failed', result.stdout)
        self.assertEqual(result.stdout.count('[usb0]'), 1)
        self.assertEqual(result.stdout.count('[bnep0]'), 1)
        self.assertNotIn('[lo]', result.stdout)

    def test_independent_failures_are_aggregated(self):
        for jobs in ('1', '2'):
            result = self.run_cli('-m', FIXED, '--jobs=' + jobs, 'usb0', 'fail0', 'bnep0')
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('2 succeeded, 1 failed', result.stdout)
            self.assertIn('[fail0]', result.stderr)
            self.assertEqual(result.stdout.count('New MAC:       ' + FIXED), 2)

    def test_parallelism_overlaps_and_obeys_bound(self):
        with tempfile.TemporaryDirectory() as directory:
            for jobs in (1, 2):
                events = Path(directory) / f'events-{jobs}'
                result = self.run_cli('-m', FIXED, '--jobs=' + str(jobs),
                                      'usb0', 'bnep0', 'eth0', 'wlan0',
                                      MC_TEST_EVENTS=str(events), MC_TEST_DELAY_US='100000')
                self.assertEqual(result.returncode, 0, result.stderr)
                rows = [line.split() for line in events.read_text().splitlines()]
                self.assertEqual(len(rows), 8)
                active = peak = 0
                for operation, _name, _pid, _time in rows:
                    active += 1 if operation == 'start' else -1
                    self.assertGreaterEqual(active, 0)
                    peak = max(peak, active)
                self.assertEqual(active, 0)
                self.assertEqual(peak, jobs)

    def test_parallel_workers_remain_waitable_with_inherited_sigchld_ignore(self):
        result = subprocess.run(
            [BINARY, '-m', FIXED, '--jobs=2', 'usb0', 'bnep0', 'eth0', 'wlan0', 'rndis0'],
            preexec_fn=lambda: signal.signal(signal.SIGCHLD, signal.SIG_IGN),
            text=True, capture_output=True, timeout=20)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('5 succeeded, 0 failed', result.stdout)
        self.assertEqual(result.stdout.count('New MAC:       ' + FIXED), 5)

    def test_non_ethernet_and_missing_interfaces_fail(self):
        for name in ('lo', 'missing0'):
            self.assertNotEqual(self.run_cli('-s', name).returncode, 0)


if __name__ == '__main__':
    unittest.main(verbosity=2)
