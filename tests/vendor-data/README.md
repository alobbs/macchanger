Offline fixture corpus for tests/test-oui.py (run by tests/run-oui.sh).

Every file here is a synthetic sample of the IEEE "oui.txt" registry format
(``XX-XX-XX (hex) Organization``) or of the installed vendor list format
(``XX YY ZZ Organization``, see src/maclist.c).  Nothing was downloaded and no
file here comes from an untrusted source: the corpus exists so the updater's
validation can be exercised without touching the network.

registry/
  oui-good.txt            Valid excerpt: mixed case hex, LF and CRLF, blanks
                          inside the field, a leading tab, and a final record
                          without a newline.  Must be accepted and sorted.
  oui-utf8.txt            Legitimate non-ASCII vendor names.  Must be retained
                          byte for byte.
  oui-multicast.txt       Group-address prefixes (bit 0 of the first octet
                          set).  Rejected by default, retained with
                          --keep-multicast.
  oui-duplicate-same.txt  The same prefix and name twice.  Deduplicated.
  oui-duplicate-conflict.txt
                          Different names for one prefix.  Rejected, naming
                          both line numbers.
  oui-malformed-short.txt One-digit octet.  Rejected at line 1.
  oui-malformed-long-prefix.txt
                          Four octets.  Rejected at line 1.
  oui-malformed-nonhex.txt
                          Non-hexadecimal octet.  Rejected at line 1.
  oui-malformed-nameless.txt
                          A record with no vendor name.  Rejected at line 1.
  oui-malformed-joined.txt
                          Missing separator before "(hex)".  Rejected at line 1.
  oui-overlong-name.txt   A vendor name longer than the 4000-byte bound.
                          Rejected at line 1.
  oui-control-nul.txt     Embedded NUL inside a vendor name.  Rejected.
  oui-control-cr.txt      A bare CR inside a vendor name (not a CRLF record
                          delimiter).  Rejected.
  oui-control-esc.txt     A terminal escape sequence inside a vendor name.
                          Rejected.
  oui-truncated.txt       A 64-byte prefix of oui-good.txt, used as a
                          truncated download body whose framing claims the
                          full length.
vendor/
  installed-good.txt      Valid installed list: mixed case hex, a historical
                          tab, UTF-8 names, CRLF, a missing final newline and
                          one repeated vendor name under a second prefix.
                          Accepted, normalized and sorted, no warnings.
  installed-multicast.txt Group-address prefix in an installed list.  Reported
                          by --check, rejected only with --strict.
  installed-conflict.txt  Conflicting duplicate prefixes in an installed list.
                          Reported by --check, rejected with --strict.
  installed-malformed.txt Short record, missing name, overlong record and an
                          escape sequence.  Rejected with line numbers.

tests/test-oui.py repeats these bytes so the suite also passes when the corpus
is not installed by "make dist" (tests/vendor-data is not listed in EXTRA_DIST
yet).  A regression test fails if the embedded copy and the committed files
ever drift apart.