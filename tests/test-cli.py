#!/usr/bin/env python3
"""Exercise user-visible behavior against fake kernel operations only."""
import os
import errno
from pathlib import Path
import re
import signal
import subprocess
import sys
import tempfile
import time
import unittest

BINARY = sys.argv.pop(1)
FIXED = '02:aa:bb:cc:dd:ee'


class CommandLineTests(unittest.TestCase):
    def run_cli(self, *args, **settings):
        environment = os.environ.copy()
        environment.update(settings)
        return subprocess.run([BINARY, *args], env=environment, text=True,
                              capture_output=True, timeout=20)

    @staticmethod
    def worker_running(pid):
        try:
            state = Path(f'/proc/{pid}/stat').read_text().rsplit(') ', 1)[1].split()[0]
            return state not in ('Z', 'X')
        except (FileNotFoundError, ProcessLookupError):
            return False

    @staticmethod
    def read_events(path):
        return path.read_text() if path.exists() else ''

    def assert_workers_stopped(self, pids):
        deadline = time.monotonic() + 0.5
        while any(self.worker_running(pid) for pid in pids) and time.monotonic() < deadline:
            time.sleep(0.01)
        self.assertFalse([pid for pid in pids if self.worker_running(pid)])

    def clean_test_workers(self, pids):
        # A failing lifecycle regression must not leave its own mock children.
        for pid in pids:
            if self.worker_running(pid):
                try:
                    os.kill(pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass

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
        if os.environ.get('MC_CLI_HAVE_ENUMERATION', '1') == '0':
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('unavailable', result.stderr)
            return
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

    def test_inherited_unrelated_child_does_not_abort_interface_workers(self):
        def inherit_child():
            if os.fork() == 0:
                os._exit(0)
        result = subprocess.run(
            [BINARY, '-m', FIXED, '--jobs=2', 'usb0', 'bnep0'],
            preexec_fn=inherit_child, text=True, capture_output=True, timeout=20)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('2 succeeded, 0 failed', result.stdout)
        self.assertEqual(result.stdout.count('New MAC:       ' + FIXED), 2)

    def test_non_ethernet_and_missing_interfaces_fail(self):
        for name in ('lo', 'missing0'):
            self.assertNotEqual(self.run_cli('-s', name).returncode, 0)

    def test_entropy_not_ready_or_unavailable_never_changes_a_mac(self):
        with tempfile.TemporaryDirectory() as directory:
            events = Path(directory) / 'events'
            for error in (errno.EAGAIN, errno.ENOSYS, errno.EPERM):
                for args in (('-r', 'usb0'), ('-r', '--jobs=2', 'usb0', 'bnep0')):
                    result = self.run_cli(*args, MC_TEST_EVENTS=str(events),
                                          MC_TEST_ENTROPY_ERRNO=str(error))
                    self.assertNotEqual(result.returncode, 0, result.stdout)
                    self.assertNotIn('New MAC:', result.stdout)
                    self.assertFalse(events.exists())
            for args in (('-s', 'usb0'), ('-m', FIXED, 'usb0')):
                result = self.run_cli(*args, MC_TEST_ENTROPY_ERRNO=str(errno.ENOSYS))
                self.assertEqual(result.returncode, 0, result.stderr)

    def test_parallel_random_addresses_are_independent(self):
        names = [f'usb{index}' for index in range(12)]
        result = self.run_cli('-r', '--jobs=4', *names)
        self.assertEqual(result.returncode, 0, result.stderr)
        addresses = re.findall(r'New MAC:\s+([0-9a-f:]{17})', result.stdout)
        self.assertEqual(len(addresses), len(names))
        # This catches an inherited PRNG stream or a shared fixed candidate;
        # it is a smoke check, not a statistical claim about entropy quality.
        self.assertEqual(len(set(addresses)), len(names))
        self.assertTrue(all(int(address[:2], 16) & 3 == 2 for address in addresses))
        self.assertIn('12 succeeded, 0 failed', result.stdout)

    def test_worker_creation_failures_do_not_skip_other_interfaces(self):
        for setting, call in [('MC_TEST_TMPFILE_FAIL_CALL', '1'),
                              ('MC_TEST_TMPFILE_FAIL_CALL', '2'),
                              ('MC_TEST_FORK_FAIL_CALL', '1')]:
            with self.subTest(setting=setting, call=call):
                result = self.run_cli('-m', FIXED, '--jobs=2', 'usb0', 'bnep0', 'eth0',
                                      **{setting: call})
                self.assertNotEqual(result.returncode, 0)
                self.assertIn('2 succeeded, 1 failed', result.stdout)
                self.assertIn('[usb0]', result.stderr)
                self.assertEqual(result.stdout.count('New MAC:       ' + FIXED), 2)

    def test_interrupted_wait_is_retried(self):
        result = self.run_cli('-m', FIXED, '--jobs=2', 'usb0', 'bnep0', 'eth0',
                              MC_TEST_WAIT_INTERRUPTS='3')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('3 succeeded, 0 failed', result.stdout)

    def test_worker_signal_failure_is_reported_and_other_work_continues(self):
        result = self.run_cli('-m', FIXED, '--jobs=2', 'usb0', 'crash0', 'bnep0')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('[crash0]', result.stderr)
        self.assertIn('2 succeeded, 1 failed', result.stdout)
        self.assertEqual(result.stdout.count('New MAC:       ' + FIXED), 2)

    def test_wait_failure_does_not_leave_active_workers_changing_after_return(self):
        with tempfile.TemporaryDirectory() as directory:
            events = Path(directory) / 'events'
            processes = Path(directory) / 'processes'
            result = self.run_cli('-m', FIXED, '--jobs=2',
                                  'usb0', 'bnep0', 'eth0', 'wlan0', 'rndis0',
                                  MC_TEST_WAIT_FAIL_CALL='1', MC_TEST_DELAY_US='1000000',
                                  MC_TEST_EVENTS=str(events), MC_TEST_PROCESS_EVENTS=str(processes))
            pids = [int(line) for line in self.read_events(processes).splitlines()]
            try:
                self.assertNotEqual(result.returncode, 0)
                self.assertIn('0 succeeded, 5 failed', result.stdout)
                self.assertEqual(len(pids), 2)
                self.assert_workers_stopped(pids)
                snapshot = self.read_events(events)
                time.sleep(0.05)
                self.assertEqual(self.read_events(events), snapshot)
                rows = [line.split() for line in snapshot.splitlines()]
                self.assertTrue({row[1] for row in rows} <= {'usb0', 'bnep0'})
            finally:
                self.clean_test_workers(pids)

    def test_parent_termination_stops_workers_without_later_mac_changes(self):
        for parent_signal in (signal.SIGTERM, signal.SIGKILL):
            with self.subTest(signal=parent_signal), tempfile.TemporaryDirectory() as directory:
                events = Path(directory) / 'events'
                processes = Path(directory) / 'processes'
                environment = os.environ.copy()
                environment.update(MC_TEST_DELAY_US='1000000', MC_TEST_EVENTS=str(events),
                                   MC_TEST_PROCESS_EVENTS=str(processes))
                parent = subprocess.Popen(
                    [BINARY, '-m', FIXED, '--jobs=2', 'usb0', 'bnep0', 'eth0'],
                    env=environment, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
                pids = []
                try:
                    deadline = time.monotonic() + 5
                    while self.read_events(events).count('start ') < 2:
                        self.assertIsNone(parent.poll(), 'parent exited before mock workers started')
                        self.assertLess(time.monotonic(), deadline, 'mock workers did not start')
                        time.sleep(0.01)
                    pids = [int(line) for line in self.read_events(processes).splitlines()]
                    self.assertEqual(len(pids), 2)
                    # Signal only the application parent, not its process group.
                    parent.send_signal(parent_signal)
                    parent.communicate(timeout=5)
                    self.assertNotEqual(parent.returncode, 0)
                    self.assert_workers_stopped(pids)
                    snapshot = self.read_events(events)
                    self.assertNotIn('end ', snapshot)
                    time.sleep(0.05)
                    self.assertEqual(self.read_events(events), snapshot)
                finally:
                    if parent.poll() is None:
                        parent.kill()
                        parent.communicate(timeout=5)
                    if not pids:
                        pids = [int(line) for line in self.read_events(processes).splitlines()]
                    self.clean_test_workers(pids)

    def test_output_errors_fail_instead_of_reporting_success(self):
        for args in [('--list=no-such-vendor-xyz',), ('--help',), ('--version',), ('--show', 'usb0')]:
            with self.subTest(args=args), open('/dev/full', 'w') as output:
                result = subprocess.run([BINARY, *args], stdout=output,
                                        stderr=subprocess.PIPE, text=True, timeout=20)
                self.assertNotEqual(result.returncode, 0)

    def test_missing_vendor_database_does_not_block_show_or_random(self):
        for args in [('--show', 'usb0'), ('--random', 'usb0', 'bnep0')]:
            with self.subTest(args=args):
                result = self.run_cli(*args, MC_TEST_NO_VENDOR_DATA='1')
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn('unknown', result.stdout)
                self.assertIn('continuing without the database', result.stderr)

    def test_aliases_for_same_ifindex_are_rejected_before_any_change(self):
        with tempfile.TemporaryDirectory() as directory:
            events = Path(directory) / 'events'
            for jobs in ('1', '2', '32'):
                result = self.run_cli('-r', '--jobs=' + jobs,
                                      'usb0', 'bnep0', 'usbAlias',
                                      MC_TEST_EVENTS=str(events), MC_TEST_SHARED_ALIAS='1')
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertIn('same interface', result.stderr)
                self.assertIn('ifindex 42', result.stderr)
                self.assertNotIn('New MAC:', result.stdout)
                self.assertFalse(events.exists(), 'preflight must reject before the first set')

    def test_failed_identity_target_is_not_retried_or_allowed_to_change(self):
        with tempfile.TemporaryDirectory() as directory:
            for jobs in ('1', '2'):
                events = Path(directory) / ('events-' + jobs)
                # The fake driver permits address calls for indexfail0, but
                # its identity lookup fails. It must stay a failed target.
                result = self.run_cli('-m', FIXED, '--jobs=' + jobs,
                                      'usb0', 'indexfail0', 'bnep0',
                                      MC_TEST_EVENTS=str(events))
                self.assertNotEqual(result.returncode, 0)
                self.assertIn('2 succeeded, 1 failed', result.stdout)
                self.assertIn('[indexfail0]', result.stderr)
                self.assertEqual(result.stdout.count('New MAC:       ' + FIXED), 2)
                self.assertNotIn('indexfail0', events.read_text())
            result = self.run_cli('-m', FIXED, 'missing0', 'missing0x')
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('1 succeeded, 1 failed', result.stdout)

    def test_closed_optional_standard_descriptors_are_safely_reserved(self):
        for closed in ((0,), (2,), (0, 2)):
            for args in (('-s', 'usb0'), ('-s', 'usb0', 'bnep0'),
                         ('-m', FIXED, 'usb0', 'bnep0')):
                with self.subTest(closed=closed, args=args):
                    result = subprocess.run(
                        [BINARY, *args],
                        preexec_fn=lambda: [os.close(fd) for fd in closed],
                        env={**os.environ, 'MC_TEST_MODE': 'no-permanent'},
                        text=True, capture_output=True, timeout=20)
                    self.assertEqual(result.returncode, 0, (result.stdout, result.stderr))
                    self.assertIn('Current MAC:', result.stdout)
                    if len(args) > 2:
                        self.assertIn('2 succeeded, 0 failed', result.stdout)

    def test_closed_stdout_fails_before_any_interface_change(self):
        with tempfile.TemporaryDirectory() as directory:
            events = Path(directory) / 'events'
            for closed in ((1,), (0, 1), (1, 2), (0, 1, 2)):
                for args in (('-m', FIXED, 'usb0'), ('-r', 'usb0', 'bnep0')):
                    with self.subTest(closed=closed, args=args):
                        result = subprocess.run(
                            [BINARY, *args],
                            preexec_fn=lambda: [os.close(fd) for fd in closed],
                            env={**os.environ, 'MC_TEST_EVENTS': str(events)},
                            text=True, capture_output=True, timeout=20)
                        self.assertNotEqual(result.returncode, 0)
                        self.assertFalse(events.exists())

    def test_actions_requiring_vendor_database_fail_when_it_is_missing(self):
        for args in [('--list',), ('-a', 'usb0'), ('-A', 'usb0')]:
            with self.subTest(args=args):
                result = self.run_cli(*args, MC_TEST_NO_VENDOR_DATA='1')
                self.assertNotEqual(result.returncode, 0)
                self.assertNotIn('New MAC:', result.stdout)

    def test_list_keyword_is_accepted_in_both_option_forms(self):
        # A keyword may be attached to either form; "-l keyword" is not one
        # and must keep failing, but rejecting the attached forms was a
        # usability regression.
        for short, long, needle in (('-lAtheros', '--list=Atheros', 'Atheros'),
                                    ('-lRaylink', '--list=Raylink', 'Raylink'),
                                    ('-lSamsung', '--list=Samsung', 'Samsung')):
            with self.subTest(needle=needle):
                short_result = self.run_cli(short)
                long_result = self.run_cli(long)
                self.assertEqual(short_result.returncode, 0, short_result.stderr)
                self.assertEqual(long_result.returncode, 0, long_result.stderr)
                self.assertEqual(short_result.stdout, long_result.stdout)
                self.assertIn(needle, short_result.stdout)
                self.assertIn('Misc MACs:', short_result.stdout)
        # The unfiltered listings still print every vendor and differ from a
        # filtered one.
        unfiltered = self.run_cli('-l')
        alternative = self.run_cli('--list')
        self.assertEqual(unfiltered.returncode, 0, unfiltered.stderr)
        self.assertEqual(alternative.returncode, 0, alternative.stderr)
        self.assertEqual(unfiltered.stdout, alternative.stdout)
        self.assertNotEqual(unfiltered.stdout, self.run_cli("-lAtheros").stdout)
        # A positional keyword is not accepted by either form.
        for args in (('-l', 'atheros'), ('--list', 'atheros')):
            with self.subTest(args=args):
                result = self.run_cli(*args)
                self.assertNotEqual(result.returncode, 0, result.stdout)

    def test_batch_summary_and_exit_status_are_consistent(self):
        with tempfile.TemporaryDirectory() as directory:
            events = Path(directory) / 'events'
            for jobs in ('1', '2', '32'):
                result = self.run_cli('-m', FIXED, '--jobs=' + jobs,
                                      'usb0', 'bnep0', 'eth0',
                                      MC_TEST_EVENTS=str(events))
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn('Summary: 3 succeeded, 0 failed.', result.stdout)
                headings = re.findall(r'^\[[^\]]+\]$', result.stdout, re.M)
                self.assertEqual(len(headings), 3)
                self.assertEqual(result.stdout.count('New MAC:       ' + FIXED), 3)
            for jobs in ('1', '2'):
                result = self.run_cli('-m', FIXED, '--jobs=' + jobs,
                                      'usb0', 'fail0', 'bnep0',
                                      MC_TEST_EVENTS=str(events))
                self.assertNotEqual(result.returncode, 0)
                self.assertIn('Summary: 2 succeeded, 1 failed.', result.stdout)
                self.assertEqual(len(re.findall(r'^\[[^\]]+\]$', result.stdout, re.M)), 3)
                self.assertEqual(result.stdout.count('New MAC:       ' + FIXED), 2)
            # A target whose identity lookup failed is counted as failed too.
            result = self.run_cli('-m', FIXED, '--jobs=2', 'usb0', 'indexfail0',
                                  MC_TEST_EVENTS=str(events))
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('Summary: 1 succeeded, 1 failed.', result.stdout)
            self.assertEqual(re.findall(r'^\[[^\]]+\]$', result.stdout, re.M), ['[usb0]'])
            self.assertEqual(result.stdout.count('New MAC:       ' + FIXED), 1)
            # The single-interface path reports per interface, without a batch
            # summary, and still fails when the change does not succeed.
            result = self.run_cli('-m', FIXED, 'usb0', MC_TEST_EVENTS=str(events))
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertNotIn('Summary:', result.stdout)
            self.assertEqual(result.stdout.count('New MAC:       ' + FIXED), 1)
            result = self.run_cli('-m', FIXED, 'fail0', MC_TEST_EVENTS=str(events))
            self.assertNotEqual(result.returncode, 0)
            self.assertNotIn('Summary:', result.stdout)
            self.assertNotIn('New MAC:', result.stdout)
            self.assertIn('Could not change MAC for fail0', result.stderr)
            result = self.run_cli('-s', 'usb0', MC_TEST_EVENTS=str(events))
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('Current MAC:', result.stdout)

    def test_multicast_and_zero_addresses_are_rejected_before_any_operation(self):
        with tempfile.TemporaryDirectory() as directory:
            events = Path(directory) / 'events'
            for address in ('01:02:03:04:05:06', 'ff:ff:ff:ff:ff:ff',
                            '03:11:22:33:44:55', '00:00:00:00:00:00'):
                for args in (('-m', address, 'usb0'),
                             ('-m', address, '--jobs=2', 'usb0', 'bnep0')):
                    with self.subTest(address=address, args=args):
                        result = self.run_cli(*args, MC_TEST_EVENTS=str(events))
                        self.assertNotEqual(result.returncode, 0, result.stdout)
                        self.assertNotIn('New MAC:', result.stdout)
                        # Option parsing refuses the address; no interface is
                        # even opened, so nothing is read or reported.
                        self.assertNotIn('Current MAC:', result.stdout)
                        self.assertFalse(events.exists())
            # A multicast OUI prefix is refused before any suffix is generated.
            result = self.run_cli('--oui=01:aa:bb', 'usb0', MC_TEST_EVENTS=str(events))
            self.assertNotEqual(result.returncode, 0)
            self.assertNotIn('New MAC:', result.stdout)
            self.assertFalse(events.exists())

    def test_malformed_mac_and_oui_strings_change_nothing(self):
        with tempfile.TemporaryDirectory() as directory:
            events = Path(directory) / 'events'
            for value in ('02:11:22:33:44', '02:11:22:33:44:55:66',
                          '02:11:22:33:44:5g', '2:11:22:33:44:55',
                          '02-11-22-33-44-55', '02:11:22:33:44:', 'garbage'):
                with self.subTest(option='--mac', value=value):
                    result = self.run_cli('-m', value, 'usb0',
                                          MC_TEST_EVENTS=str(events))
                    self.assertNotEqual(result.returncode, 0, result.stdout)
                    self.assertIn('Incorrect format', result.stderr)
                    self.assertNotIn('New MAC:', result.stdout)
                    self.assertFalse(events.exists())
            for value in ('', '00:aa', '00:aa:bb:cc', '0z:aa:bb', 'zz:aa:bb',
                          '00:aa:bb:cc:dd:ee', '01:aa:bb', 'FF:AA:BB'):
                with self.subTest(option='--oui', value=value):
                    result = self.run_cli('--oui=' + value, 'usb0',
                                          MC_TEST_EVENTS=str(events))
                    self.assertNotEqual(result.returncode, 0, result.stdout)
                    self.assertNotIn('New MAC:', result.stdout)
                    self.assertFalse(events.exists())
            # Hexadecimal parsing is case-insensitive; over-rejecting valid
            # input would be just as much a regression.
            result = self.run_cli('-m', '02:AA:BB:CC:DD:EE', 'usb0',
                                  MC_TEST_EVENTS=str(events))
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('New MAC:       02:aa:bb:cc:dd:ee', result.stdout)
            result = self.run_cli('--oui=00:AA:BB', 'usb0', MC_TEST_EVENTS=str(events))
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('New MAC:       00:aa:bb:', result.stdout)

    def test_missing_option_arguments_and_unknown_options_fail(self):
        for args in [('-m',), ('--mac',), ('--oui',), ('-j',), ('--jobs',),
                     ('--all=1',), ('--bogus',), ('--list', 'usb0'), ('-l', 'usb0')]:
            with self.subTest(args=args):
                result = self.run_cli(*args)
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertNotIn('New MAC:', result.stdout)

    def test_invalid_interface_names_are_usage_errors(self):
        for name in ('', '.', '..', 'usb:0', 'usb0/x', 'bad\nname',
                     'x' * 16, 'usb0 usb1'):
            with self.subTest(name=name):
                result = self.run_cli('-s', name)
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertNotIn('Current MAC:', result.stdout)

    def test_too_many_interfaces_is_a_usage_error(self):
        names = ['iface%03d' % index for index in range(300)]
        result = self.run_cli('-s', *names)
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn('Select at most 256 interfaces per invocation.', result.stderr)
        self.assertNotIn('Current MAC:', result.stdout)
        # The documented maximum itself is accepted end to end.
        names = ['iface%03d' % index for index in range(256)]
        result = self.run_cli('-s', '--jobs=4', *names)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('Summary: 256 succeeded, 0 failed.', result.stdout)
        self.assertEqual(result.stdout.count('Current MAC:'), 256)

    def test_permanent_restores_the_hardware_address(self):
        with tempfile.TemporaryDirectory() as directory:
            single = Path(directory) / 'single'
            result = self.run_cli('-p', 'usb0', MC_TEST_EVENTS=str(single))
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('New MAC:       00:11:22:33:44:55', result.stdout)
            self.assertEqual(len(self.read_events(single).splitlines()), 2)
            batch = Path(directory) / 'batch'
            result = self.run_cli('-p', '--jobs=2', 'usb0', 'bnep0',
                                  MC_TEST_EVENTS=str(batch))
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('Summary: 2 succeeded, 0 failed.', result.stdout)
            self.assertEqual(result.stdout.count('New MAC:       00:11:22:33:44:55'), 2)
            self.assertEqual(len(self.read_events(batch).splitlines()), 4)
            # Every target fails, without a write, when the permanent
            # address is unknown.
            unknown = Path(directory) / 'unknown'
            result = self.run_cli('-p', '--jobs=2', 'usb0', 'bnep0',
                                  MC_TEST_EVENTS=str(unknown),
                                  MC_TEST_MODE='no-permanent')
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('Summary: 0 succeeded, 2 failed.', result.stdout)
            # Assert the stable prefix, not the full sentence: the diagnostic
            # is expected to gain interface and errno detail over time.
            self.assertIn('Cannot restore an unavailable permanent MAC address',
                          result.stderr)
            self.assertFalse(unknown.exists())

    def test_show_across_a_batch_changes_nothing(self):
        with tempfile.TemporaryDirectory() as directory:
            events = Path(directory) / 'events'
            for jobs in ('1', '2'):
                result = self.run_cli('-s', '--jobs=' + jobs, 'usb0', 'bnep0', 'eth0',
                                      MC_TEST_EVENTS=str(events))
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn('Summary: 3 succeeded, 0 failed.', result.stdout)
                self.assertEqual(result.stdout.count('Current MAC:'), 3)
                self.assertNotIn('New MAC:', result.stdout)
                self.assertFalse(events.exists())

    def test_alias_pairs_are_rejected_for_every_action_and_job_count(self):
        with tempfile.TemporaryDirectory() as directory:
            events = Path(directory) / 'events'
            for jobs in ('1', '2', '32'):
                for action in (('-m', FIXED), ('-r',), ('-p',), ('-s',)):
                    with self.subTest(jobs=jobs, action=action):
                        result = self.run_cli(*action, '--jobs=' + jobs,
                                              'usb0', 'bnep0', 'usbAlias',
                                              MC_TEST_EVENTS=str(events))
                        self.assertNotEqual(result.returncode, 0, result.stdout)
                        self.assertIn('same interface', result.stderr)
                        self.assertIn('ifindex 42', result.stderr)
                        self.assertNotIn('New MAC:', result.stdout)
                        self.assertFalse(events.exists())

    def test_failed_identity_target_is_rejected_regardless_of_position(self):
        with tempfile.TemporaryDirectory() as directory:
            # Widest job count, failing target in the middle.
            events = Path(directory) / 'events-32'
            result = self.run_cli('-m', FIXED, '--jobs=32',
                                  'usb0', 'indexfail0', 'bnep0',
                                  MC_TEST_EVENTS=str(events))
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('Summary: 2 succeeded, 1 failed.', result.stdout)
            self.assertIn('[indexfail0] Failed interface identity lookup',
                          result.stderr)
            self.assertNotIn('indexfail0', self.read_events(events))
            # Narrow job count, failing target first.
            events = Path(directory) / 'events-1'
            result = self.run_cli('-m', FIXED, '--jobs=1',
                                  'indexfail0', 'usb0',
                                  MC_TEST_EVENTS=str(events))
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('Summary: 1 succeeded, 1 failed.', result.stdout)
            self.assertNotIn('indexfail0', self.read_events(events))
            # A failed lookup is reported, not retried as a later alias, and
            # the batch stops before its first write.
            events = Path(directory) / 'events-mixed'
            result = self.run_cli('-m', FIXED, '--jobs=2',
                                  'indexfail0', 'usb0', 'usbAlias', 'bnep0',
                                  MC_TEST_EVENTS=str(events))
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('same interface', result.stderr)
            self.assertIn('Failed interface identity lookup', result.stderr)
            self.assertNotIn('New MAC:', result.stdout)
            self.assertNotIn('Summary:', result.stdout)
            self.assertFalse(events.exists())


if __name__ == '__main__':
    unittest.main(verbosity=2)
