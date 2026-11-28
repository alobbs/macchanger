# MAC Changer: IEEE OUI "parser"
#
# Authors:
#      Alvaro Lopez Ortega <alvaro@alobbs.com>
#
# Copyright (C) 2002,2003,2013 Alvaro Lopez Ortega
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU General Public License as
# published by the Free Software Foundation; either version 2 of the
# License, or (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program; if not, write to the Free Software
# Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA 02111-1307
# USA
#

"""Regenerate vendor data from the IEEE registry or an explicit local input.

Parsing and validation finish before an atomic replacement of the output.
Importing this module does not access the network or write any files.
"""
import argparse
from http.client import HTTPException
import os
from pathlib import Path
import re
import sys
import tempfile
import unicodedata
from urllib.parse import urlsplit
from urllib.request import HTTPRedirectHandler, build_opener

URL = 'https://standards-oui.ieee.org/oui/oui.txt'
MAX_BYTES = 32 * 1024 * 1024
RECORD = re.compile(r'^[ \t]*([0-9A-Fa-f]{2})-([0-9A-Fa-f]{2})-([0-9A-Fa-f]{2})[ \t]+\(hex\)[ \t]+(.+)$')


class HTTPSOnlyRedirect(HTTPRedirectHandler):
    def redirect_request(self, request, response, code, message, headers, new_url):
        if urlsplit(new_url).scheme != 'https':
            raise ValueError('IEEE registry redirected to an insecure URL')
        return super().redirect_request(request, response, code, message, headers, new_url)


def urlopen(url, timeout):
    return build_opener(HTTPSOnlyRedirect()).open(url, timeout=timeout)


def parse_registry(content):
    entries = {}
    lines = content.split('\n')
    for line_number, line in enumerate(lines, 1):
        # Only LF and CRLF delimit registry records. str.splitlines() also
        # splits C0/NEL/Unicode separators and could hide a vendor suffix from
        # validation, silently accepting a shortened organization name.
        if line_number < len(lines) and line.endswith('\r'):
            line = line[:-1]
        if any((unicodedata.category(char).startswith('C') and char != '\t') or
               char in '\u2028\u2029' for char in line):
            raise ValueError(f'unsafe record separator or control at line {line_number}')
        match = RECORD.fullmatch(line)
        if not match:
            if '(hex)' in line:
                raise ValueError(f'malformed IEEE record at line {line_number}')
            continue
        prefix = ' '.join(part.upper() for part in match.group(1, 2, 3))
        name = match[4]
        if any(unicodedata.category(char).startswith('C') for char in name):
            raise ValueError(f'empty or unsafe vendor name at line {line_number}')
        name = name.strip()
        if not name:
            raise ValueError(f'empty or unsafe vendor name at line {line_number}')
        if len(name.encode('utf-8')) > 4000:
            raise ValueError(f'vendor name is too long at line {line_number}')
        if prefix in entries and entries[prefix] != name:
            raise ValueError(f'conflicting vendor records for {prefix}')
        entries[prefix] = name
    if not entries:
        raise ValueError('input contains no valid IEEE OUI records')
    return ''.join(f'{prefix} {entries[prefix]}\n' for prefix in sorted(entries))


def read_http_registry(source):
    if source.getcode() != 200:
        raise ValueError('expected a complete HTTP 200 registry response')
    lengths = source.headers.get_all('Content-Length', [])
    transfer = source.headers.get_all('Transfer-Encoding', [])
    if lengths and transfer:
        raise ValueError('ambiguous registry response framing')
    expected = None
    if lengths:
        # Identical repeated lengths are permitted by HTTP; conflicting or
        # nondecimal values must never turn a truncated body into a success.
        values = [part.strip() for field in lengths for part in field.split(',')]
        if any(re.fullmatch(r'[0-9]+', value) is None for value in values):
            raise ValueError('invalid registry Content-Length')
        sizes = {int(value) for value in values}
        if len(sizes) != 1:
            raise ValueError('conflicting registry Content-Length values')
        expected = sizes.pop()
        if expected > MAX_BYTES:
            raise ValueError('IEEE registry exceeds the 32 MiB size limit')
    if transfer and (len(transfer) != 1 or transfer[0].strip().lower() != 'chunked' or
                     not source.chunked):
        raise ValueError('unsupported registry Transfer-Encoding')
    try:
        # Supplying an amount to HTTPResponse.read() suppresses its usual
        # Content-Length EOF check. Compare the bounded result explicitly.
        data = source.read(MAX_BYTES + 1)
    except HTTPException as error:
        raise ValueError('incomplete or invalid HTTP registry response') from error
    if expected is not None and len(data) != expected:
        raise ValueError('incomplete registry response body')
    return data


def read_registry(input_path=None):
    if input_path is not None:
        with Path(input_path).open('rb') as source:
            data = source.read(MAX_BYTES + 1)
    else:
        # urlopen verifies HTTPS certificates by default; no custom unverified
        # SSL context, shell command, or downloaded executable is used.
        with urlopen(URL, timeout=30) as source:
            if not source.geturl().startswith('https://'):
                raise ValueError('IEEE registry redirected to an insecure URL')
            data = read_http_registry(source)
    if len(data) > MAX_BYTES:
        raise ValueError('IEEE registry exceeds the 32 MiB size limit')
    return data.decode('utf-8-sig', errors='strict')


def write_atomic(output, text):
    """Replace a file in a directory trusted against other writers.

    Other directory writers can replace the final entry themselves. Protect
    file metadata through the open descriptor so a temporary-name swap cannot
    change permissions on an unrelated symlink target.
    """
    output = Path(output)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode='w', encoding='utf-8', newline='\n',
                                         prefix='.' + output.name + '.',
                                         dir=output.parent, delete=False) as handle:
            temporary = Path(handle.name)
            handle.write(text)
            handle.flush()
            os.fchmod(handle.fileno(), 0o644)
            os.fsync(handle.fileno())
        os.replace(temporary, output)
        temporary = None
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--input', type=Path, help='read this IEEE oui.txt instead of downloading')
    parser.add_argument('--output', type=Path, default=Path('OUI.list'), help='output vendor list (default: OUI.list)')
    args = parser.parse_args(argv)
    try:
        # Preserve the old local oui.txt workflow without performing I/O on import.
        source = args.input
        if source is None and Path('oui.txt').is_file():
            source = Path('oui.txt')
        text = parse_registry(read_registry(source))
        write_atomic(args.output, text)
    except (OSError, UnicodeError, ValueError) as error:
        parser.exit(1, f'Could not update OUI data: {error}\n')
    print(f'Wrote {len(text.splitlines())} vendor records to {args.output}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
