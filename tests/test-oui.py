#!/usr/bin/env python3
"""Verify registry parsing, offline updates and atomic failure behavior."""
import atexit
from contextlib import redirect_stderr
import importlib.util
import io
import os
from http.client import HTTPResponse
from io import BytesIO
from pathlib import Path
import socket
import subprocess
import stat
import sys
import tempfile
import unittest
from unittest.mock import patch
from urllib.error import HTTPError, URLError
from urllib.request import Request

TOOL = Path(__file__).resolve().parents[1] / 'tools' / 'IEEE_OUI.py'
FIXTURES = Path(__file__).resolve().parent / 'vendor-data'
spec = importlib.util.spec_from_file_location('ieee_oui', TOOL)
updater = importlib.util.module_from_spec(spec)
spec.loader.exec_module(updater)

# The corpus committed under tests/vendor-data is the reviewable source of
# truth. The same bytes are repeated below so the suite also passes from a
# distribution tarball that does not install tests/vendor-data yet; the
# corpus test below fails if the two ever drift apart. Values may be text
# (encoded as UTF-8) or bytes.
EMBEDDED_FIXTURES = {
    'registry/oui-control-cr.txt': '00-AA-BB (hex) Visible\rHidden\n',
    'registry/oui-control-esc.txt': '00-AA-BB (hex) Visible\x1b[31mHidden\x1b[0m\n',
    'registry/oui-control-nul.txt': '00-AA-BB (hex) Visible\x00Hidden\n',
    'registry/oui-duplicate-conflict.txt': '00-11-22 (hex) First Vendor\n00-AA-BB (hex) Another Vendor\n00-11-22 (hex) Conflicting Vendor\n',
    'registry/oui-duplicate-same.txt': '00-AA-BB (hex) Repeated Vendor\n00-11-22 (hex) Other Vendor\n00-AA-BB (hex) Repeated Vendor\n',
    'registry/oui-good.txt': '00-aa-BB   (hex)\tCafé Networks\r\n00-11-22\t(hex)\tVendor Name\n  001b.4439? no\n000000     (base 16)\tXEROX CORPORATION\ncompany_id,Organization Name\naa-bb-cc (hex)   Alpha Systems  \nBA-CD-EF (hex) Last Record Without Newline',
    'registry/oui-malformed-joined.txt': '00-AA-BB(hex)Joined Fields\n',
    'registry/oui-malformed-long-prefix.txt': '00-AA-BB-CC (hex) Four Octets\n',
    'registry/oui-malformed-nameless.txt': '00-AA-BB (hex) \n',
    'registry/oui-malformed-nonhex.txt': 'ZZ-AA-BB (hex) Not Hexadecimal\n',
    'registry/oui-malformed-short.txt': '0-BB-CC (hex) One Digit Octet\n',
    'registry/oui-multicast.txt': '00-11-22 (hex) Unicast Vendor\n01-00-5E (hex) IANA IPv4 Multicast\n33-33-00 (hex) IPv6 Multicast\n',
    'registry/oui-overlong-name.txt': '00-AA-BB (hex) VVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVV\n',
    'registry/oui-truncated.txt': '00-aa-BB   (hex)\tCafé Networks\r\n00-11-22\t(hex)\tVendor Name\n  00',
    'registry/oui-utf8.txt': '00-00-01 (hex) Télécom 中文 😀\n00-00-02 (hex) CAFÉ Networks\n00-00-03 (hex) Zhōngguó Diànxìn\n00-00-04 (hex) Ünïcödé Ünïcödé Ünïcödé\n',
    'vendor/installed-conflict.txt': '00 11 22 First Vendor\n00 01 C8 Thomas Conrad Corp.\n00 01 C8 Conrad Corp.\n08 00 30 CERN\n08 00 30 Network Research Corporation\n',
    'vendor/installed-good.txt': '00 AA BB Alpha Systems\r\naa bb cc\tAlpha Systems\n00 11 22 Café 中文 Networks\nBA CD EF Last Record Without Newline',
    'vendor/installed-malformed.txt': '00 11 Vendor Name\n00 11 22 \n00 11 22 VVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVV\n00 11 22 Visible\x1b[31mHidden\n',
    'vendor/installed-multicast.txt': '00 11 22 Unicast Vendor\n11 00 AA Private Group Address\n',
}

SCRATCH = tempfile.TemporaryDirectory(prefix='macchanger-vendor-data.')
atexit.register(SCRATCH.cleanup)


def fixture_bytes(name):
    """Return the bytes of a fixture without any network access."""
    value = EMBEDDED_FIXTURES[name]
    return value.encode('utf-8') if isinstance(value, str) else value


def fixture_text(name):
    """Return the decoded text of a fixture."""
    return fixture_bytes(name).decode('utf-8')


def fixture(name):
    """Return a readable path to a fixture, materializing it when needed."""
    committed = FIXTURES / name
    if committed.is_file():
        return committed
    target = Path(SCRATCH.name) / name
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(fixture_bytes(name))
    return target


def registry_response(body, headers=(), status='200 OK'):
    class Socket:
        def makefile(self, *_args):
            return BytesIO(('HTTP/1.1 ' + status + '\r\n' +
                            ''.join(field + '\r\n' for field in headers) + '\r\n').encode('ascii') + body)
    response = HTTPResponse(Socket())
    response.begin()
    response.geturl = lambda: updater.URL
    return response


def http_error(code, reason):
    """Build the error urllib raises for a non-200 registry response."""
    return HTTPError(updater.URL, code, reason, {}, None)


class RegistryTests(unittest.TestCase):
    def test_legitimate_utf8_is_sorted_and_preserved(self):
        source = '00-AA-BB   (hex)    Caf\u00e9 Networks\n00-11-22 (hex) Vendor Name\n'
        self.assertEqual(updater.parse_registry(source),
                         '00 11 22 Vendor Name\n00 AA BB Caf\u00e9 Networks\n')

    def test_fixture_registry_is_accepted_and_sorted(self):
        source = fixture_text('registry/oui-good.txt')
        self.assertEqual(updater.parse_registry(source),
                         '00 11 22 Vendor Name\n'
                         '00 AA BB Caf\u00e9 Networks\n'
                         'AA BB CC Alpha Systems\n'
                         'BA CD EF Last Record Without Newline\n')

    def test_fixture_utf8_vendor_names_are_retained(self):
        expected = updater.parse_registry(fixture_text('registry/oui-utf8.txt'))
        for name in ('T\u00e9l\u00e9com \u4e2d\u6587 \U0001f600', 'CAF\u00c9 Networks',
                     'Zh\u014dnggu\u00f3 Di\u00e0nx\u00ecn', '\u00dcn\u00efc\u00f6d\u00e9'):
            self.assertIn(name, expected)
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / 'OUI.list'
            result = subprocess.run([sys.executable, str(TOOL), '--input',
                                     str(fixture('registry/oui-utf8.txt')), '--output', str(output)],
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(output.read_text(encoding='utf-8'), expected)
            self.assertEqual(stat.S_IMODE(output.stat().st_mode), 0o644)

    def test_fixture_multicast_candidates_are_rejected_or_kept_on_request(self):
        source = fixture_text('registry/oui-multicast.txt')
        with self.assertRaises(ValueError) as failure:
            updater.parse_registry(source)
        self.assertIn('multicast', str(failure.exception))
        self.assertIn('line 2', str(failure.exception))
        self.assertIn('01 00 5E', str(failure.exception))
        kept = updater.parse_registry(source, keep_multicast=True)
        self.assertEqual(kept, '00 11 22 Unicast Vendor\n'
                               '01 00 5E IANA IPv4 Multicast\n'
                               '33 33 00 IPv6 Multicast\n')
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / 'OUI.list'
            source_file = fixture('registry/oui-multicast.txt')
            strict = subprocess.run([sys.executable, str(TOOL), '--input', str(source_file),
                                     '--output', str(output)], capture_output=True, text=True)
            self.assertNotEqual(strict.returncode, 0)
            self.assertFalse(output.exists())
            relaxed = subprocess.run([sys.executable, str(TOOL), '--keep-multicast', '--input',
                                      str(source_file), '--output', str(output)],
                                     capture_output=True, text=True)
            self.assertEqual(relaxed.returncode, 0, relaxed.stderr)
            self.assertTrue(output.read_text().endswith('33 33 00 IPv6 Multicast\n'))

    def test_fixture_duplicate_records(self):
        self.assertEqual(updater.parse_registry(fixture_text('registry/oui-duplicate-same.txt')),
                         '00 11 22 Other Vendor\n00 AA BB Repeated Vendor\n')
        with self.assertRaises(ValueError) as failure:
            updater.parse_registry(fixture_text('registry/oui-duplicate-conflict.txt'))
        message = str(failure.exception)
        self.assertIn('conflicting vendor records for 00 11 22', message)
        self.assertIn('lines 1 and 3', message)

    def test_fixture_malformed_records_name_the_line_and_reason(self):
        cases = ['registry/oui-malformed-short.txt', 'registry/oui-malformed-long-prefix.txt',
                 'registry/oui-malformed-nonhex.txt', 'registry/oui-malformed-nameless.txt',
                 'registry/oui-malformed-joined.txt', 'registry/oui-overlong-name.txt']
        for name in cases:
            with self.subTest(fixture=name):
                with self.assertRaises(updater.RegistryError) as failure:
                    updater.parse_registry(fixture_text(name))
                message = str(failure.exception)
                self.assertIn('line 1', message)
                self.assertTrue(any(word in message for word in
                                    ('malformed', 'longer than', 'unsafe', 'empty')), message)

    def test_fixture_control_characters_are_rejected_and_keep_the_installed_list(self):
        for name in ('registry/oui-control-nul.txt', 'registry/oui-control-cr.txt',
                     'registry/oui-control-esc.txt'):
            with self.subTest(fixture=name):
                with self.assertRaises(updater.RegistryError) as failure:
                    updater.parse_registry(fixture_text(name))
                self.assertIn('line 1', str(failure.exception))
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / 'OUI.list'
            installed = '00 11 22 Existing Vendor\n'
            output.write_text(installed)
            for name in ('registry/oui-control-nul.txt', 'registry/oui-control-cr.txt',
                         'registry/oui-control-esc.txt'):
                result = subprocess.run([sys.executable, str(TOOL), '--input', str(fixture(name)),
                                         '--output', str(output)], capture_output=True, text=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn('line 1', result.stderr)
                self.assertEqual(output.read_text(), installed)
                self.assertEqual(list(Path(directory).glob('.OUI.list.*')), [])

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
        record = '00-AA-BB\t(hex)\tT\u00e9l\u00e9com \u4e2d\u6587 \U0001f600'
        expected = '00 AA BB T\u00e9l\u00e9com \u4e2d\u6587 \U0001f600\n'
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

    def test_temporary_file_creation_failure_preserves_output(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / 'OUI.list'
            output.write_text('old data\n')
            with patch.object(updater.tempfile, 'NamedTemporaryFile',
                              side_effect=OSError('simulated failure')):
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

    def test_successful_replacement_uses_one_rename_and_normal_permissions(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / 'OUI.list'
            output.write_text('00 11 22 Old Vendor\n')
            before = output.stat().st_ino
            real_replace = os.replace
            replacements = []

            def counted_replace(source, target):
                replacements.append(Path(source).name)
                return real_replace(source, target)

            with patch.object(updater.os, 'replace', side_effect=counted_replace):
                updater.write_atomic(output, '00 AA BB New Vendor\n')
            self.assertTrue(replacements[0].startswith('.OUI.list.'))
            self.assertNotEqual(output.stat().st_ino, before)
            self.assertEqual(stat.S_IMODE(output.stat().st_mode), 0o644)
            self.assertEqual(list(Path(directory).glob('.OUI.list.*')), [])

    def test_bounded_input_and_strict_utf8(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / 'input.txt'
            source.write_bytes(b'bad\xff')
            with self.assertRaises(UnicodeError): updater.read_registry(source)
            self.assertIsInstance(updater.RegistryEncodingError('x'), UnicodeError)
            source.write_bytes(b'x' * 9)
            with patch.object(updater, 'MAX_BYTES', 8):
                with self.assertRaises(ValueError): updater.read_registry(source)

    def test_fixture_file_larger_than_the_limit_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / 'input.txt'
            source.write_bytes(fixture_bytes('registry/oui-good.txt'))
            with patch.object(updater, 'MAX_BYTES', 32):
                with self.assertRaises(ValueError) as failure:
                    updater.read_registry(source)
            self.assertIn('32 MiB', str(failure.exception))
            # The very same file is fine once the bound is not violated.
            self.assertIn('Caf\u00e9 Networks', updater.read_registry(source))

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

    def test_https_redirect_is_still_followed(self):
        request = updater.HTTPSOnlyRedirect().redirect_request(
            Request(updater.URL), None, 302, 'Found', {}, 'https://mirror.example.invalid/oui.txt')
        self.assertEqual(request.full_url, 'https://mirror.example.invalid/oui.txt')

    def test_plain_http_and_other_schemes_are_rejected_before_any_connection(self):
        real_socket = socket.socket

        class NoSocket(socket.socket):
            def __init__(self, *args, **kwargs):
                raise AssertionError('no connection may be attempted')

        for url in ('http://standards-oui.ieee.org/oui/oui.txt', 'ftp://example.invalid/oui.txt',
                    'file:///dev/null'):
            with self.subTest(url=url):
                with patch.object(socket, 'socket', NoSocket):
                    with self.assertRaises(updater.RegistryError) as failure:
                        updater.urlopen(url, 1)
                self.assertIn('not HTTPS', str(failure.exception))
        socket.socket = real_socket

    def test_http_error_status_fails_the_update_explicitly(self):
        for code, reason in ((418, "I'm a teapot"), (503, 'Service Unavailable'), (404, 'Not Found')):
            with self.subTest(code=code):
                with patch.object(updater, 'urlopen', side_effect=http_error(code, reason)):
                    with self.assertRaises(updater.RegistryError) as failure:
                        updater.read_registry()
                message = str(failure.exception)
                self.assertIn(f'HTTP {code}', message)
                self.assertIn('complete 200 response', message)

    def test_http_418_leaves_the_installed_list_untouched(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / 'OUI.list'
            installed = '00 11 22 Existing Vendor\n00 11 33 Another Vendor\n'
            output.write_text(installed)
            with patch.object(updater, 'urlopen', side_effect=http_error(418, "I'm a teapot")), \
                 patch.object(updater.Path, 'is_file', return_value=False):
                with self.assertRaises(SystemExit) as failure:
                    with redirect_stderr(io.StringIO()) as reported:
                        updater.main(['--output', str(output)])
            self.assertEqual(failure.exception.code, 1)
            self.assertIn('HTTP 418', reported.getvalue())
            self.assertEqual(output.read_text(), installed)
            self.assertEqual(list(Path(directory).glob('.OUI.list.*')), [])

    def test_transport_errors_are_reported_without_touching_the_output(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / 'OUI.list'
            output.write_text('00 11 22 Existing Vendor\n')
            for error in (URLError('connection refused'), OSError('socket closed')):
                with self.subTest(error=str(error)):
                    with patch.object(updater, 'urlopen', side_effect=error), \
                         patch.object(updater.Path, 'is_file', return_value=False):
                        with self.assertRaises(SystemExit):
                            with redirect_stderr(io.StringIO()):
                                updater.main(['--output', str(output)])
                    self.assertEqual(output.read_text(), '00 11 22 Existing Vendor\n')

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
                    with redirect_stderr(io.StringIO()):
                        updater.main(['--output', str(target)])
            self.assertEqual(failure.exception.code, 1)
            self.assertEqual(target.read_text(), original)
            self.assertEqual(list(Path(directory).glob('.OUI.list.*')), [])

    def test_fixture_truncated_download_is_rejected_by_its_framing(self):
        body = fixture_bytes('registry/oui-truncated.txt')
        advertised = len(fixture_bytes('registry/oui-good.txt'))
        self.assertLess(len(body), advertised)
        response = registry_response(body, ['Content-Length: ' + str(advertised)])
        with patch.object(updater, 'urlopen', return_value=response):
            with self.assertRaises(updater.RegistryError) as failure:
                updater.read_registry()
        self.assertIn('incomplete registry response body', str(failure.exception))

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
            (['Content-Encoding: gzip'], '200 OK'),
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

    def test_chunked_body_past_the_limit_is_rejected(self):
        chunk = b'00-AA-BB (hex) Example Vendor\n' * 8
        body = (f'{len(chunk):x}\r\n'.encode() + chunk + b'\r\n0\r\n\r\n')
        with patch.object(updater, 'MAX_BYTES', 32), \
             patch.object(updater, 'urlopen', return_value=registry_response(body, ['Transfer-Encoding: chunked'])):
            with self.assertRaises(ValueError): updater.read_registry()

    def test_truncated_chunked_body_is_reported_as_validation_failure(self):
        for body in (b'100\r\nshort', b'3\r\nabc\r\n'):
            with patch.object(updater, 'urlopen', return_value=registry_response(body, ['Transfer-Encoding: chunked'])):
                with self.assertRaises(ValueError): updater.read_registry()

    def test_import_and_validation_need_no_network(self):
        spec = importlib.util.spec_from_file_location('ieee_oui_offline', TOOL)
        module = importlib.util.module_from_spec(spec)
        real_socket = socket.socket

        class NoSocket(socket.socket):
            def __init__(self, *args, **kwargs):
                raise AssertionError('importing or validating must not open sockets')

        with patch.object(socket, 'socket', NoSocket):
            spec.loader.exec_module(module)
            self.assertEqual(module.parse_registry('00-11-22 (hex) Vendor\n'), '00 11 22 Vendor\n')
            self.assertEqual(module.parse_vendor_list('00 11 22 Vendor\n'), '00 11 22 Vendor\n')
            self.assertEqual(module.RegistryError('bad').args, ('bad',))
            self.assertTrue(issubclass(module.RegistryError, ValueError))
        socket.socket = real_socket


class VendorListTests(unittest.TestCase):
    def test_fixture_installed_list_is_normalized_and_sorted(self):
        warnings = []
        text = updater.parse_vendor_list(fixture_text('vendor/installed-good.txt'),
                                         report=warnings.append)
        self.assertEqual(warnings, [])
        self.assertEqual(text, '00 11 22 Caf\u00e9 \u4e2d\u6587 Networks\n'
                               '00 AA BB Alpha Systems\n'
                               'AA BB CC Alpha Systems\n'
                               'BA CD EF Last Record Without Newline\n')

    def test_fixture_installed_malformed_records_name_the_line(self):
        with self.assertRaises(updater.RegistryError) as failure:
            updater.parse_vendor_list(fixture_text('vendor/installed-malformed.txt'))
        self.assertIn('line 1', str(failure.exception))
        self.assertIn('malformed vendor record', str(failure.exception))

    def test_fixture_group_address_is_reported_or_rejected(self):
        source = fixture_text('vendor/installed-multicast.txt')
        warnings = []
        self.assertEqual(updater.parse_vendor_list(source, report=warnings.append),
                         '00 11 22 Unicast Vendor\n11 00 AA Private Group Address\n')
        self.assertEqual(len(warnings), 1)
        self.assertIn('11 00 AA', warnings[0])
        self.assertIn('line 2', warnings[0])
        with self.assertRaises(updater.RegistryError) as failure:
            updater.parse_vendor_list(source, strict=True)
        self.assertIn('11 00 AA', str(failure.exception))

    def test_fixture_conflicting_records_are_reported_or_rejected(self):
        source = fixture_text('vendor/installed-conflict.txt')
        warnings = []
        text = updater.parse_vendor_list(source, report=warnings.append)
        self.assertEqual(text, '00 01 C8 Conrad Corp.\n'
                              '00 01 C8 Thomas Conrad Corp.\n'
                              '00 11 22 First Vendor\n'
                              '08 00 30 CERN\n'
                              '08 00 30 Network Research Corporation\n')
        self.assertEqual(len(warnings), 2)
        self.assertIn('lines 2 and 3', warnings[0])
        with self.assertRaises(updater.RegistryError) as failure:
            updater.parse_vendor_list(source, strict=True)
        self.assertIn('lines 2 and 3', str(failure.exception))

    def test_installed_list_controls_and_overlong_records_are_rejected(self):
        cases = [('00 11 22 Visible\x00Hidden\n', 'unsafe character'),
                 ('00 11 22 Visible\rHidden\n', 'unsafe character'),
                 ('00 11 22 Visible\x1b[31mHidden\n', 'unsafe character'),
                 ('00 11 22 \n', 'empty vendor record name'),
                 ('00 11 22 ' + 'V' * 4100 + '\n', 'longer than'),
                 ('\n00 11 22 Vendor Name\n', 'malformed vendor record')]
        for source, reason in cases:
            with self.subTest(source=source[:24]):
                with self.assertRaises(updater.RegistryError) as failure:
                    updater.parse_vendor_list(source)
                self.assertIn(reason, str(failure.exception))

    def test_installed_list_tabs_become_spaces_and_case_is_normalized(self):
        self.assertEqual(updater.parse_vendor_list('AA BB CC\tVendor Name\n'), 'AA BB CC Vendor Name\n')
        self.assertEqual(updater.parse_vendor_list('aa bb cc   Vendor Name  \n'),
                         'AA BB CC Vendor Name\n')
        self.assertEqual(updater.parse_vendor_list('AA BB CC Vendor\nAA BB CC Vendor\n'),
                         'AA BB CC Vendor\n')

    def test_check_mode_validates_without_network_or_writes(self):
        with tempfile.TemporaryDirectory() as directory:
            listing = fixture('vendor/installed-good.txt')
            output = Path(directory) / 'OUI.list'
            result = subprocess.run([sys.executable, str(TOOL), '--check', str(listing)],
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('Checked 4 vendor records', result.stdout)
            self.assertEqual(result.stderr, '')
            self.assertFalse(output.exists())
            self.assertEqual(sorted(path.name for path in Path(directory).iterdir()), [])

    def test_shipped_vendor_lists_pass_the_offline_check(self):
        repository = Path(__file__).resolve().parents[1]
        for name in ('OUI.list', 'wireless.list'):
            with self.subTest(list=name):
                result = subprocess.run([sys.executable, str(TOOL), '--check',
                                         str(repository / 'data' / name)],
                                        capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn('Checked ', result.stdout)
                self.assertGreater(int(result.stdout.split()[1]), 0)


class FixtureCorpusTests(unittest.TestCase):
    def test_committed_fixtures_match_the_embedded_corpus(self):
        if not FIXTURES.is_dir():
            # Distributed builds may not install tests/vendor-data yet; the
            # rest of the suite then runs on the embedded corpus itself.
            self.skipTest('tests/vendor-data is not installed')
        present = {str(path.relative_to(FIXTURES))
                   for path in FIXTURES.glob('registry/*') if path.is_file()}
        present |= {str(path.relative_to(FIXTURES))
                    for path in FIXTURES.glob('vendor/*') if path.is_file()}
        self.assertEqual(present, set(EMBEDDED_FIXTURES), 'fixture files and corpus disagree')
        for name in sorted(present):
            self.assertEqual((FIXTURES / name).read_bytes(), fixture_bytes(name), name)

    def test_fixture_directory_is_never_searched_outside_the_repository(self):
        self.assertTrue(str(FIXTURES).startswith(str(Path(__file__).resolve().parents[1])))
        self.assertFalse(FIXTURES.is_symlink())

    def test_every_fixture_can_be_materialized_on_demand(self):
        # The corpus is read from tests/vendor-data when it is installed and
        # from the embedded copy otherwise; both must be readable and match.
        for name in sorted(EMBEDDED_FIXTURES):
            with self.subTest(fixture=name):
                self.assertEqual(fixture(name).read_bytes(), fixture_bytes(name))
                self.assertTrue(fixture(name).is_file())


if __name__ == '__main__':
    unittest.main(verbosity=2)
