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

Validation is deliberately separate from transport and output so it can be
imported and exercised offline against synthetic fixtures: importing this
module performs no network access, runs no command and writes no file.

Records are rejected with an error naming the offending line number and the
reason, and an installed list is only ever replaced by a fully validated one
written through a temporary file and ``os.replace``.
"""
import argparse
from http.client import HTTPException
import os
from pathlib import Path
import re
import sys
import tempfile
import unicodedata
from urllib.error import HTTPError, URLError
from urllib.parse import urlsplit
from urllib.request import HTTPRedirectHandler, build_opener

URL = 'https://standards-oui.ieee.org/oui/oui.txt'
MAX_BYTES = 32 * 1024 * 1024
MAX_NAME_BYTES = 4000
MAX_LIST_LINE = 4095  # matches the bounded reader in src/maclist.c
TIMEOUT = 30
RECORD = re.compile(r'^[ \t]*([0-9A-Fa-f]{2})-([0-9A-Fa-f]{2})-([0-9A-Fa-f]{2})[ \t]+\(hex\)[ \t]+(.+)$')
LIST_RECORD = re.compile(r'^([0-9A-Fa-f]{2})[ \t]([0-9A-Fa-f]{2})[ \t]([0-9A-Fa-f]{2})[ \t]+(.*)$')
# Line and paragraph separators split more lines than str.split('\n') does and
# could hide a vendor suffix from validation behind a shortened record.
UNSAFE_SEPARATORS = '\u2028\u2029'


class RegistryError(ValueError):
    """Registry input or response data cannot be trusted; nothing is written."""


class RegistryEncodingError(RegistryError, UnicodeError):
    """Registry text is not decodable UTF-8; keeps UnicodeError compatibility."""


class HTTPSOnlyRedirect(HTTPRedirectHandler):
    """Refuse any redirect that would leave HTTPS."""

    def redirect_request(self, request, response, code, message, headers, new_url):
        scheme = urlsplit(new_url).scheme
        if scheme != 'https':
            raise RegistryError(f'IEEE registry redirected to an insecure {scheme or "unknown"} URL: {new_url}')
        return super().redirect_request(request, response, code, message, headers, new_url)


def unsafe_character(char, tabs_allowed=False):
    """Return True for characters that must never appear inside a record."""
    if char == '\t' and tabs_allowed:
        return False
    return unicodedata.category(char).startswith('C') or char in UNSAFE_SEPARATORS


def validate_name(name, number, kind='vendor', tabs_allowed=False):
    """Validate one organization name and return it without outer blanks.

    Legitimate UTF-8 names are kept; NUL, C0/DEL/C1, Unicode format characters
    and the separators listed above are rejected with the line number.
    """
    for char in name:
        if unsafe_character(char, tabs_allowed):
            raise RegistryError(f'{kind} name contains an unsafe character at line {number}')
    name = name.strip()
    if not name:
        raise RegistryError(f'empty {kind} name at line {number}')
    if len(name.encode('utf-8')) > MAX_NAME_BYTES:
        raise RegistryError(f'{kind} name is longer than {MAX_NAME_BYTES} bytes at line {number}')
    return name


def split_records(content):
    """Yield (line_number, line) pairs, dropping only LF and CRLF endings."""
    lines = content.split('\n')
    last = len(lines)
    for number, line in enumerate(lines, 1):
        # Only LF and CRLF delimit registry records. str.splitlines() also
        # splits C0/NEL/Unicode separators and could hide a vendor suffix from
        # validation, silently accepting a shortened organization name.
        if number < last and line.endswith('\r'):
            line = line[:-1]
        yield number, line


def parse_registry(content, keep_multicast=False):
    """Validate IEEE registry text and return sorted "XX YY ZZ Name" records.

    Raises RegistryError (a ValueError) naming the line and the reason. No
    network or file access is performed.
    """
    entries = {}
    origin = {}
    for number, line in split_records(content):
        for char in line:
            if unsafe_character(char, tabs_allowed=True):
                raise RegistryError(f'unsafe record separator or control character at line {number}')
        match = RECORD.fullmatch(line)
        if not match:
            if '(hex)' in line:
                raise RegistryError(f'malformed IEEE OUI record at line {number}')
            continue
        prefix = ' '.join(part.upper() for part in match.group(1, 2, 3))
        if int(prefix[:2], 16) & 1 and not keep_multicast:
            raise RegistryError(f'group-address (multicast) OUI {prefix} rejected at line {number}')
        name = validate_name(match[4], number)
        if prefix in entries:
            if entries[prefix] != name:
                raise RegistryError(
                    f'conflicting vendor records for {prefix} at lines {origin[prefix]} and {number}')
        else:
            origin[prefix] = number
            entries[prefix] = name
    if not entries:
        raise RegistryError('input contains no valid IEEE OUI records')
    return ''.join(f'{prefix} {entries[prefix]}\n' for prefix in sorted(entries))


def parse_vendor_list(content, strict=False, report=None):
    """Validate an installed vendor list and return its sorted records.

    The checks mirror the bounded reader in src/maclist.c: a record is
    "XX YY ZZ Organization", is at most 4095 bytes, keeps UTF-8 names, and turns
    historical tabs into spaces. NUL, C0/DEL/C1 and Unicode format characters
    are rejected. strict additionally rejects group-address prefixes and
    conflicting duplicate prefixes, which the runtime tolerates: group-address
    rows stay visible in --list but are never sampled for a random vendor.
    Notable-but-tolerated records are passed to report() as warnings.
    """
    records = set()
    origin = {}
    # The newline that ends the last record is not an extra empty record.
    total = content.count('\n') + 1
    for number, line in split_records(content):
        if not line and number == total:
            continue
        if len(line.encode('utf-8')) > MAX_LIST_LINE:
            raise RegistryError(f'vendor record is longer than {MAX_LIST_LINE} bytes at line {number}')
        match = LIST_RECORD.fullmatch(line)
        if not match:
            raise RegistryError(f'malformed vendor record at line {number}')
        prefix = ' '.join(part.upper() for part in match.group(1, 2, 3))
        if int(prefix[:2], 16) & 1:
            message = (f'group-address (multicast) prefix {prefix} at line {number} is not '
                       'selectable as a random vendor prefix')
            if strict:
                raise RegistryError(message)
            if report is not None:
                report(message)
        name = validate_name(match[4].rstrip(' \t').replace('\t', ' '), number, 'vendor record')
        if prefix in origin and (prefix, name) not in records:
            message = f'conflicting vendor records for {prefix} at lines {origin[prefix]} and {number}'
            if strict:
                raise RegistryError(message)
            if report is not None:
                report(message)
        if prefix not in origin:
            origin[prefix] = number
        records.add((prefix, name))
    if not records:
        raise RegistryError('input contains no vendor records')
    return ''.join(f'{prefix} {name}\n' for prefix, name in sorted(records))


def read_file(path):
    """Read a bounded amount of a local file; no network access is involved."""
    with Path(path).open('rb') as source:
        return source.read(MAX_BYTES + 1)


def decode_registry(data, origin):
    """Decode registry text strictly, naming the byte offset of bad input."""
    try:
        return data.decode('utf-8-sig')
    except UnicodeDecodeError as error:
        raise RegistryEncodingError(
            f'{origin} is not valid UTF-8: {error.reason} at byte {error.start}') from error


def discard(response):
    """Release a failed response without masking the reported error."""
    close = getattr(response, 'close', None)
    if close is not None:
        try:
            close()
        except Exception:
            pass


def read_http_registry(source):
    """Read a complete, bounded registry body and validate its framing."""
    if source.getcode() != 200:
        raise RegistryError(f'expected a complete HTTP 200 registry response, got {source.getcode()}')
    lengths = source.headers.get_all('Content-Length', [])
    transfer = source.headers.get_all('Transfer-Encoding', [])
    if lengths and transfer:
        raise RegistryError('ambiguous registry response framing')
    if any(field.strip().lower() not in ('', 'identity')
           for field in source.headers.get_all('Content-Encoding', [])):
        raise RegistryError('unsupported registry Content-Encoding')
    expected = None
    if lengths:
        # Identical repeated lengths are permitted by HTTP; conflicting or
        # nondecimal values must never turn a truncated body into a success.
        values = [part.strip() for field in lengths for part in field.split(',')]
        if any(re.fullmatch(r'[0-9]+', value) is None for value in values):
            raise RegistryError('invalid registry Content-Length')
        sizes = {int(value) for value in values}
        if len(sizes) != 1:
            raise RegistryError('conflicting registry Content-Length values')
        expected = sizes.pop()
        if expected > MAX_BYTES:
            raise RegistryError('IEEE registry exceeds the 32 MiB size limit')
    if transfer and (len(transfer) != 1 or transfer[0].strip().lower() != 'chunked' or
                     not source.chunked):
        raise RegistryError('unsupported registry Transfer-Encoding')
    try:
        # Supplying an amount to HTTPResponse.read() suppresses its usual
        # Content-Length EOF check. Compare the bounded result explicitly.
        data = source.read(MAX_BYTES + 1)
    except HTTPException as error:
        raise RegistryError('incomplete or invalid HTTP registry response') from error
    if expected is not None and len(data) != expected:
        raise RegistryError('incomplete registry response body')
    return data


def fetch_registry(timeout=TIMEOUT):
    """Download the registry over HTTPS with certificate verification.

    Plain HTTP is never tried, not even as a fallback: urlopen() only opens an
    https URL and refuses redirects to another scheme before the request, and
    no custom SSL context, shell command or downloaded executable is used.
    """
    try:
        with urlopen(URL, timeout=timeout) as source:
            if urlsplit(source.geturl()).scheme != 'https':
                raise RegistryError(f'IEEE registry was served from an insecure URL: {source.geturl()}')
            return read_http_registry(source)
    except HTTPError as error:
        # The official registry once answered HTTP 418; report it plainly and
        # keep the installed list instead of writing a partial one.
        discard(error)
        raise RegistryError(f'IEEE registry request failed with HTTP {error.code}; '
                            'a complete 200 response is required') from None
    except URLError as error:
        raise RegistryError(f'IEEE registry request failed: {error.reason}') from None


def urlopen(url, timeout):
    """Open the registry with certificate checking and HTTPS-only redirects."""
    scheme = urlsplit(url).scheme
    if scheme != 'https':
        raise RegistryError(f'registry URL is not HTTPS: {url}')
    return build_opener(HTTPSOnlyRedirect()).open(url, timeout=timeout)


def read_registry(input_path=None):
    """Return registry text: a local file, or the IEEE registry over HTTPS."""
    if input_path is not None:
        data = read_file(input_path)
        origin = str(input_path)
    else:
        data = fetch_registry()
        origin = URL
    if len(data) > MAX_BYTES:
        raise RegistryError('IEEE registry exceeds the 32 MiB size limit')
    return decode_registry(data, origin)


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


def check_vendor_list(path, strict=False, output=sys.stderr):
    """Validate an installed vendor list, writing nothing, and report it."""
    warnings = []
    text = parse_vendor_list(decode_registry(read_file(path), str(path)),
                             strict=strict, report=warnings.append)
    for message in warnings:
        print(f'warning: {message}', file=output)
    print(f'Checked {len(text.splitlines())} vendor records in {path}')
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--input', type=Path, help='read this IEEE oui.txt instead of downloading')
    parser.add_argument('--output', type=Path, default=Path('OUI.list'), help='output vendor list (default: OUI.list)')
    parser.add_argument('--check', type=Path, metavar='LIST',
                        help='validate an installed vendor list offline and write nothing')
    parser.add_argument('--keep-multicast', action='store_true',
                        help='keep group-address (multicast) OUI records')
    parser.add_argument('--strict', action='store_true',
                        help='with --check, reject group-address and conflicting duplicate records')
    args = parser.parse_args(argv)
    try:
        # Preserve the old local oui.txt workflow without performing I/O on import.
        if args.check is not None:
            return check_vendor_list(args.check, strict=args.strict)
        source = args.input
        if source is None and Path('oui.txt').is_file():
            source = Path('oui.txt')
        text = parse_registry(read_registry(source), keep_multicast=args.keep_multicast)
        write_atomic(args.output, text)
    except (OSError, UnicodeError, ValueError) as error:
        parser.exit(1, f'Could not update OUI data: {error}\n')
    print(f'Wrote {len(text.splitlines())} vendor records to {args.output}')
    return 0


if __name__ == '__main__':
    sys.exit(main())