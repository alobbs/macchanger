#!/usr/bin/env python3
"""Verify registry parsing, offline updates and atomic failure behavior."""
import importlib.util
import os
from http.client import HTTPResponse
from io import BytesIO
from pathlib import Path
import subprocess
import stat
import sys
import tempfile
import unittest
from unittest.mock import patch
from urllib.request import Request

TOOL = Path(__file__).resolve().parents[1] / 'tools' / 'IEEE_OUI.py'
spec = importlib.util.spec_from_file_location('ieee_oui', TOOL)
updater = importlib.util.module_from_spec(spec)
spec.loader.exec_module(updater)


def registry_response(body, headers=(), status='200 OK'):
    class Socket:
        def makefile(self, *_args):
            return BytesIO(('HTTP/1.1 ' + status + '\r\n' +
                            ''.join(field + '\r\n' for field in headers) + '\r\n').encode('ascii') + body)
    response = HTTPResponse(Socket())
    response.begin()
    response.geturl = lambda: updater.URL
    return response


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

    def test_record_separators_and_controls_never_shorten_vendor_names(self):
        separators = ['\r', '\x1c', '\x1d', '\x1e', '\x85', '\u2028', '\u2029',
                      '\x00', '\x0b', '\x0c', '\x1b', '\x7f', '\u202e']
        for separator in separators:
            for suffix in ('Hidden Vendor', ''):
                with self.subTest(separator=repr(separator), suffix=suffix):
                    # A trailing CR is only valid as part of CRLF; embed the
                    # test separator before a space to keep it in the field.
                    source = '00-AA-BB (hex) Visible Vendor' + separator + ' ' + suffix + '\n'
                    with self.assertRaises(ValueError): updater.parse_registry(source)
        for source in ('00-AA-BB (hex) Name\r', '00-AA-BB (hex) Name\t\n'):
            with self.assertRaises(ValueError): updater.parse_registry(source)

    def test_rejected_record_controls_preserve_existing_output(self):
        separators = ['\r', '\x1c', '\x1d', '\x1e', '\x85', '\u2028', '\u2029',
                      '\x00', '\x0b', '\x0c', '\x1b', '\x7f', '\u202e']
        with tempfile.TemporaryDirectory() as directory:
            source, output = Path(directory) / 'input.txt', Path(directory) / 'OUI.list'
            original = '00 11 22 Existing Vendor\n'
            command = [sys.executable, str(TOOL), '--input', str(source), '--output', str(output)]
            for separator in separators:
                with self.subTest(separator=repr(separator)):
                    output.write_text(original)
                    source.write_bytes(('00-AA-BB (hex) Visible' + separator + 'Hidden\n').encode())
                    result = subprocess.run(command, capture_output=True, text=True)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertEqual(output.read_text(), original)
                    self.assertEqual(list(Path(directory).glob('.OUI.list.*')), [])

    def test_lf_crlf_no_final_newline_and_legitimate_unicode(self):
        record = '00-AA-BB\t(hex)\tTélécom 中文 😀'
        expected = '00 AA BB Télécom 中文 😀\n'
        for ending in ('\n', '\r\n', ''):
            self.assertEqual(updater.parse_registry(record + ending), expected)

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

    def test_temporary_name_swap_cannot_chmod_a_symlink_target(self):
        with tempfile.TemporaryDirectory() as directory:
            output, victim = Path(directory) / 'OUI.list', Path(directory) / 'private-file'
            victim.write_text('private data\n')
            victim.chmod(0o600)
            real_fchmod = os.fchmod

            def replace_temporary_name(fd, mode):
                temporary, = Path(directory).glob('.OUI.list.*')
                temporary.unlink()
                temporary.symlink_to(victim)
                real_fchmod(fd, mode)

            with patch.object(updater.os, 'fchmod', side_effect=replace_temporary_name):
                updater.write_atomic(output, '00 AA BB Vendor\n')
            self.assertEqual(stat.S_IMODE(victim.stat().st_mode), 0o600)
            self.assertEqual(victim.read_text(), 'private data\n')
            # A hostile directory writer can still replace the final entry;
            # that trust boundary is separate from arbitrary-path chmod.
            self.assertTrue(output.is_symlink())

    def test_metadata_and_sync_errors_preserve_existing_output(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / 'OUI.list'
            for operation in ('fchmod', 'fsync'):
                with self.subTest(operation=operation):
                    output.write_text('old data\n')
                    with patch.object(updater.os, operation, side_effect=OSError('simulated failure')):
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

    def test_complete_fixed_length_chunked_and_unframed_bodies(self):
        body = b'00-AA-BB (hex) Example Vendor\n'
        cases = [
            (body, []),
            (body, ['Content-Length: ' + str(len(body))]),
            (body, ['Content-Length: ' + str(len(body)), 'Content-Length: ' + str(len(body))]),
            (body, ['Content-Length: ' + str(len(body)) + ', ' + str(len(body))]),
            (f'{len(body):x}\r\n'.encode() + body + b'\r\n0\r\n\r\n', ['Transfer-Encoding: chunked']),
        ]
        for encoded, headers in cases:
            with self.subTest(headers=headers):
                with patch.object(updater, 'urlopen', return_value=registry_response(encoded, headers)):
                    self.assertEqual(updater.read_registry(), body.decode())

    def test_truncated_advertised_body_does_not_replace_working_data(self):
        # HTTPResponse.read(amount) returns this valid prefix without raising
        # IncompleteRead. Its framing must be checked before atomic replacement.
        body = b'00-AA-BB (hex) Partial Registry\n'
        with tempfile.TemporaryDirectory() as directory:
            target = Path(directory) / 'OUI.list'
            original = '00 11 22 Existing Vendor\n00 11 33 Another Vendor\n'
            target.write_text(original)
            response = registry_response(body, ['Content-Length: 9999'])
            with patch.object(updater, 'urlopen', return_value=response), \
                 patch.object(updater.Path, 'is_file', return_value=False):
                with self.assertRaises(SystemExit) as failure:
                    updater.main(['--output', str(target)])
            self.assertEqual(failure.exception.code, 1)
            self.assertEqual(target.read_text(), original)
            self.assertEqual(list(Path(directory).glob('.OUI.list.*')), [])

    def test_invalid_framing_and_partial_content_fail(self):
        body = b'00-AA-BB (hex) Example Vendor\n'
        cases = [
            (['Content-Length: -1'], '200 OK'),
            (['Content-Length: not-a-number'], '200 OK'),
            (['Content-Length: 3, 4'], '200 OK'),
            (['Content-Length: 3', 'Content-Length: 4'], '200 OK'),
            (['Content-Length: 3', 'Transfer-Encoding: chunked'], '200 OK'),
            (['Transfer-Encoding: gzip'], '200 OK'),
            (['Transfer-Encoding: chunked '], '200 OK'),
            (['Content-Length: ' + str(len(body)), 'Content-Range: bytes 0-28/9999'], '206 Partial Content'),
        ]
        for headers, status in cases:
            with self.subTest(headers=headers, status=status):
                with patch.object(updater, 'urlopen', return_value=registry_response(body, headers, status)):
                    with self.assertRaises(ValueError): updater.read_registry()

    def test_advertised_oversize_is_rejected_before_body_read(self):
        response = registry_response(b'', ['Content-Length: ' + str(updater.MAX_BYTES + 1)])
        with patch.object(updater, 'urlopen', return_value=response), \
             patch.object(response, 'read', side_effect=AssertionError('body should not be read')):
            with self.assertRaises(ValueError): updater.read_registry()

    def test_truncated_chunked_body_is_reported_as_validation_failure(self):
        for body in (b'100\r\nshort', b'3\r\nabc\r\n'):
            with patch.object(updater, 'urlopen', return_value=registry_response(body, ['Transfer-Encoding: chunked'])):
                with self.assertRaises(ValueError): updater.read_registry()


if __name__ == '__main__':
    unittest.main(verbosity=2)
