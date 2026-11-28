#!/usr/bin/env python3
"""Verify registry parsing, offline updates and atomic failure behavior."""
import importlib.util
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
from urllib.request import Request

TOOL = Path(__file__).resolve().parents[1] / 'tools' / 'IEEE_OUI.py'
spec = importlib.util.spec_from_file_location('ieee_oui', TOOL)
updater = importlib.util.module_from_spec(spec)
spec.loader.exec_module(updater)


class RegistryTests(unittest.TestCase):
    def test_legitimate_utf8_is_sorted_and_preserved(self):
        source = '00-AA-BB   (hex)    Caf\u00e9 Networks\n00-11-22 (hex) Vendor Name\n'
        self.assertEqual(updater.parse_registry(source),
                         '00 11 22 Vendor Name\n00 AA BB Caf\u00e9 Networks\n')

    def test_malformed_and_unsafe_data_fail(self):
        for source in ('', 'not a registry', 'ZZ-AA-BB (hex) Name\n',
                       '00-AA-BB (hex) Name\x1b[31m\n',
                       '00-AA-BB (hex) Name\x00\n',
                       '00-AA-BB (hex) Name\u202e\n',
                       '00-AA-BB (hex) One\n00-AA-BB (hex) Two\n'):
            with self.subTest(source=source):
                with self.assertRaises(ValueError): updater.parse_registry(source)

    def test_same_duplicate_is_deduplicated(self):
        source = '00-AA-BB (hex) Name\n' * 2
        self.assertEqual(updater.parse_registry(source), '00 AA BB Name\n')

    def test_offline_update_and_failure_preserves_existing_file(self):
        with tempfile.TemporaryDirectory() as directory:
            source, output = Path(directory) / 'input.txt', Path(directory) / 'OUI.list'
            source.write_text('00-AA-BB (hex) Name\n')
            command = [sys.executable, str(TOOL), '--input', str(source), '--output', str(output)]
            success = subprocess.run(command, capture_output=True, text=True)
            self.assertEqual(success.returncode, 0, success.stderr)
            self.assertEqual(output.read_text(), '00 AA BB Name\n')
            source.write_text('invalid registry')
            failure = subprocess.run(command, capture_output=True, text=True)
            self.assertNotEqual(failure.returncode, 0)
            self.assertEqual(output.read_text(), '00 AA BB Name\n')
            self.assertEqual(list(Path(directory).glob('.OUI.list.*')), [])

    def test_replace_failure_cleans_temporary_output(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / 'OUI.list'
            output.write_text('old data\n')
            with patch.object(updater.os, 'replace', side_effect=OSError('simulated failure')):
                with self.assertRaises(OSError): updater.write_atomic(output, 'new data\n')
            self.assertEqual(output.read_text(), 'old data\n')
            self.assertEqual(list(Path(directory).glob('.OUI.list.*')), [])

    def test_bounded_input_and_strict_utf8(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / 'input.txt'
            source.write_bytes(b'bad\xff')
            with self.assertRaises(UnicodeError): updater.read_registry(source)
            source.write_bytes(b'x' * 9)
            with patch.object(updater, 'MAX_BYTES', 8):
                with self.assertRaises(ValueError): updater.read_registry(source)

    def test_https_is_required_after_redirect(self):
        class Response:
            def __enter__(self): return self
            def __exit__(self, *_args): return False
            def geturl(self): return 'http://untrusted.example/oui.txt'
        with patch.object(updater, 'urlopen', return_value=Response()):
            with self.assertRaises(ValueError): updater.read_registry()

    def test_insecure_redirect_is_rejected_before_request(self):
        with self.assertRaises(ValueError):
            updater.HTTPSOnlyRedirect().redirect_request(
                Request(updater.URL), None, 302, 'Found', {}, 'http://untrusted.example/registry')


if __name__ == '__main__':
    unittest.main(verbosity=2)
