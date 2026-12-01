SUBDIRS = src data
if BUILD_DOCS
SUBDIRS += doc
endif
DIST_SUBDIRS = src data doc

TESTS = tests/run-input-data.sh tests/run-netinfo.sh tests/run-cli.sh tests/run-oui.sh \
tests/run-header-fallback.sh
AM_TESTS_ENVIRONMENT = \
CC='$(CC)'; export CC; \
CPPFLAGS='$(CPPFLAGS)'; export CPPFLAGS; \
CFLAGS='$(CFLAGS)'; export CFLAGS; \
LDFLAGS='$(LDFLAGS)'; export LDFLAGS;

man_MANS = macchanger.1

EXTRA_DIST = \
$(man_MANS) \
tools/IEEE_OUI.py \
autogen.sh .github/workflows/regression.yml \
$(TESTS) \
tests/test-input-data.c tests/test-netinfo.c tests/cli-kernel.c \
tests/test-cli.py tests/test-oui.py \
tests/vendor-data/README.md \
$(wildcard tests/vendor-data/registry/*.txt) \
$(wildcard tests/vendor-data/vendor/*.txt)
