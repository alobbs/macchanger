/* Deterministic, unprivileged regression tests for MAC and vendor data. */
#include <errno.h>
#include <stdarg.h>
#include <sys/syscall.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "mac.h"
#include "maclist.h"
#include "random.h"

static unsigned long checks;
#define CHECK(condition) do { \
	checks++; \
	if (!(condition)) { \
		fprintf (stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition); \
		exit (1); \
	} \
} while (0)

/* Linker wrappers only intercept calls from the objects under test. */
void *__real_malloc (size_t);
void *__real_realloc (void *, size_t);
void __real_free (void *);
FILE *__real_fopen (const char *, const char *);
int __real_fclose (FILE *);
int __real_fgetc (FILE *);
int __real_ferror (FILE *);
void __real_clearerr (FILE *);
void __real_rewind (FILE *);
long __real_syscall (long number, ...);

static long fail_allocation_after = -1;
static long allocation_attempts, live_allocations;

static int
fail_allocation (void)
{
	allocation_attempts++;
	if (fail_allocation_after < 0) return 0;
	if (fail_allocation_after-- > 0) return 0;
	errno = ENOMEM;
	return 1;
}

void *
__wrap_malloc (size_t size)
{
	void *p;
	if (fail_allocation ()) return NULL;
	p = __real_malloc (size);
	if (p != NULL) live_allocations++;
	return p;
}

void *
__wrap_realloc (void *old, size_t size)
{
	void *p;
	int was_null = old == NULL;
	if (fail_allocation ()) return NULL;
	p = __real_realloc (old, size);
	if (p != NULL && was_null) live_allocations++;
	return p;
}

void
__wrap_free (void *p)
{
	if (p != NULL) {
		CHECK (live_allocations > 0);
		live_allocations--;
	}
	__real_free (p);
}

static unsigned char entropy[4096];
static size_t entropy_length, entropy_offset, entropy_limit;
static int entropy_calls, entropy_interrupts, entropy_failure;
static long entropy_failure_after;

static void
set_entropy (const void *bytes, size_t length)
{
	CHECK (length <= sizeof(entropy));
	if (length != 0) memcpy (entropy, bytes, length);
	entropy_length = length;
	entropy_offset = 0;
	entropy_limit = sizeof(entropy);
	entropy_calls = entropy_interrupts = 0;
	entropy_failure = EIO;
	entropy_failure_after = -1;
}

static void
set_samples (const size_t *samples, size_t count)
{
	set_entropy (samples, count * sizeof(*samples));
}

long
__wrap_syscall (long number, ...)
{
	va_list arguments;
	void *buffer;
	size_t length, count;
	unsigned int flags;

	CHECK (number == SYS_getrandom);
	va_start (arguments, number);
	buffer = va_arg (arguments, void *);
	length = va_arg (arguments, size_t);
	flags = va_arg (arguments, unsigned int);
	va_end (arguments);
	CHECK (flags == 0x0001U);
	CHECK (length > 0 && length <= 256);
	entropy_calls++;
	if (entropy_interrupts > 0) {
		entropy_interrupts--;
		errno = EINTR;
		return -1;
	}
	if (entropy_failure_after == 0) {
		errno = entropy_failure;
		return -1;
	}
	if (entropy_failure_after > 0) entropy_failure_after--;
	count = entropy_length - entropy_offset;
	if (count > length) count = length;
	if (count > entropy_limit) count = entropy_limit;
	memcpy (buffer, entropy + entropy_offset, count);
	entropy_offset += count;
	return (long)count;
}

static FILE *data_stream, *injected_stream;
static int data_open_calls, data_close_calls, data_open, clearerr_calls, rewind_calls;
static int file_interrupts, injected_error, file_failure_errno = EIO;
static long file_failure_after = -1, fopen_failure_after = -1, fclose_failure_after = -1;

FILE *
__wrap_fopen (const char *path, const char *mode)
{
	FILE *f;
	CHECK (strncmp (path, LISTDIR "/", strlen (LISTDIR "/")) == 0);
	CHECK (data_open == 0);
	data_open_calls++;
	if (fopen_failure_after == 0) {
		errno = EACCES;
		return NULL;
	}
	if (fopen_failure_after > 0) fopen_failure_after--;
	f = __real_fopen (path, mode);
	if (f != NULL) {
		data_open++;
		data_stream = f;
		if (file_failure_after >= 0 || file_interrupts > 0) injected_stream = f;
	}
	return f;
}

int
__wrap_fgetc (FILE *f)
{
	if (f == injected_stream) {
		if (file_interrupts > 0) {
			file_interrupts--;
			injected_error = 1;
			errno = EINTR;
			return EOF;
		}
		if (file_failure_after == 0) {
			injected_error = 1;
			errno = file_failure_errno;
			return EOF;
		}
		if (file_failure_after > 0) file_failure_after--;
	}
	return __real_fgetc (f);
}

int
__wrap_ferror (FILE *f)
{
	if (f == injected_stream && injected_error) return 1;
	return __real_ferror (f);
}

void
__wrap_clearerr (FILE *f)
{
	if (f == injected_stream) {
		clearerr_calls++;
		injected_error = 0;
	}
	__real_clearerr (f);
}

int
__wrap_fclose (FILE *f)
{
	int result;
	CHECK (f == data_stream && data_open == 1);
	data_open--;
	data_stream = NULL;
	data_close_calls++;
	if (f == injected_stream) {
		injected_stream = NULL;
		injected_error = 0;
	}
	result = __real_fclose (f);
	if (fclose_failure_after == 0) {
		errno = EIO;
		return EOF;
	}
	if (fclose_failure_after > 0) fclose_failure_after--;
	return result;
}

void
__wrap_rewind (FILE *f)
{
	rewind_calls++;
	__real_rewind (f);
}

static void
reset_file_faults (void)
{
	CHECK (data_open == 0);
	data_open_calls = data_close_calls = clearerr_calls = rewind_calls = 0;
	file_interrupts = injected_error = 0;
	file_failure_errno = EIO;
	file_failure_after = fopen_failure_after = fclose_failure_after = -1;
	injected_stream = NULL;
}

static void
write_fixture (const char *name, const void *bytes, size_t length)
{
	char path[4096];
	FILE *f;
	CHECK (snprintf (path, sizeof(path), "%s/%s", LISTDIR, name) < (int)sizeof(path));
	f = __real_fopen (path, "wb");
	CHECK (f != NULL);
	CHECK (fwrite (bytes, 1, length, f) == length);
	CHECK (__real_fclose (f) == 0);
}

static void
write_lists (const char *others, const char *wireless)
{
	write_fixture ("OUI.list", others, strlen (others));
	write_fixture ("wireless.list", wireless, strlen (wireless));
}

static void
check_clean (void)
{
	mc_maclist_free ();
	mc_maclist_free ();
	CHECK (live_allocations == 0);
	CHECK (data_open == 0);
}

static void
test_mac_parsing (void)
{
	const mac_t original = {{ 0xa2, 0x34, 0x56, 0x78, 0x9a, 0xbc }};
	const mac_t expected = {{ 0x01, 0x23, 0x45, 0x67, 0x89, 0xab }};
	const char *bad_lengths[] = { "", "01:23", "1:23:45:67:89:ab", "001:23:45:67:89:ab", "01:23:45:67:89:ab\n" };
	char input[18], output[18];
	mac_t mac;
	size_t i;
	int position, c, is_hex;

	mac = original;
	CHECK (mc_mac_read_string (&mac, "01:23:45:67:89:aB") == 0);
	CHECK (mc_mac_equal (&mac, &expected));
	mc_mac_into_string (&mac, output);
	CHECK (strcmp (output, "01:23:45:67:89:ab") == 0);
	for (position = 0; position < 17; position++) {
		for (c = 0; c <= 255; c++) {
			memcpy (input, "01:23:45:67:89:ab", sizeof(input));
			input[position] = (char)c;
			mac = original;
			is_hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
			if ((position % 3 == 2 && c == ':') || (position % 3 != 2 && is_hex)) {
				CHECK (mc_mac_read_string (&mac, input) == 0);
			} else {
				CHECK (mc_mac_read_string (&mac, input) == -1);
				CHECK (errno == EINVAL);
				CHECK (mc_mac_equal (&mac, &original));
			}
		}
	}
	for (i = 0; i < sizeof(bad_lengths)/sizeof(bad_lengths[0]); i++) {
		mac = original;
		CHECK (mc_mac_read_string (&mac, bad_lengths[i]) == -1);
		CHECK (mc_mac_equal (&mac, &original));
	}
	mac = original;
	CHECK (mc_mac_read_string (&mac, NULL) == -1);
	CHECK (mc_mac_equal (&mac, &original));
}

static void
test_dup (void)
{
	mac_t mac = {{ 1, 2, 3, 4, 5, 6 }};
	mac_t *copy;
	fail_allocation_after = 0;
	CHECK (mc_mac_dup (&mac) == NULL);
	CHECK (errno == ENOMEM);
	fail_allocation_after = -1;
	copy = mc_mac_dup (&mac);
	CHECK (copy != NULL && copy != &mac);
	CHECK (mc_mac_equal (copy, &mac));
	copy->byte[0] = 0;
	CHECK (mac.byte[0] == 1);
	mc_mac_free (copy);
	mc_mac_free (NULL);
	CHECK (live_allocations == 0);
}

static void
test_entropy (void)
{
	unsigned char bytes[600], output[600];
	size_t i, value, samples[2];
	const mac_t original = {{ 0xa3, 0x22, 0x33, 0x44, 0x55, 0x66 }};
	mac_t mac;
	int mode;

	for (i = 0; i < sizeof(bytes); i++) bytes[i] = (unsigned char)i;
	set_entropy (bytes, sizeof(bytes));
	entropy_interrupts = 5;
	entropy_limit = 7;
	CHECK (mc_random_bytes (output, sizeof(output)) == 0);
	CHECK (memcmp (bytes, output, sizeof(bytes)) == 0);
	CHECK (entropy_calls > 5);
	set_entropy (NULL, 0);
	CHECK (mc_random_bytes (NULL, 0) == 0 && entropy_calls == 0);
	value = 77;
	CHECK (mc_random_bounded (0, &value) == -1 && errno == EINVAL);
	CHECK (value == 77 && entropy_calls == 0);

	/* For bound three, zero must be rejected, rather than reduced modulo 3. */
	samples[0] = 0;
	samples[1] = 4;
	set_samples (samples, 2);
	CHECK (mc_random_bounded (3, &value) == 0 && value == 1);
	CHECK (entropy_calls == 2);
	set_samples (samples, 1);
	value = 77;
	CHECK (mc_random_bounded (3, &value) == -1 && errno == EIO);
	CHECK (value == 77 && entropy_calls == 2);
	samples[0] = SIZE_MAX;
	set_samples (samples, 1);
	CHECK (mc_random_bounded (SIZE_MAX, &value) == 0 && value == 0);
	set_samples (samples, 1);
	CHECK (mc_random_bounded (1, &value) == 0 && value == 0);

	/* Every octet value is possible; all prefix bits survive suffix changes. */
	for (i = 0; i <= 255; i++) {
		memset (bytes, (int)i, 6);
		for (mode = 0; mode <= 1; mode++) {
			mac = original;
			set_entropy (bytes, 6);
			CHECK (mc_mac_random (&mac, 6, (char)mode) == 0);
			CHECK (mac.byte[0] == ((i & 0xfc) | (mode ? 0 : 2)));
			CHECK (memcmp (mac.byte + 1, bytes + 1, 5) == 0);
			mac = original;
			mac.byte[0] = (unsigned char)i;
			set_entropy (bytes, 3);
			CHECK (mc_mac_random (&mac, 3, (char)mode) == 0);
			CHECK (mac.byte[0] == i && mac.byte[1] == original.byte[1] && mac.byte[2] == original.byte[2]);
			CHECK (memcmp (mac.byte + 3, bytes, 3) == 0);
		}
	}
	for (i = 0; i <= 255; i++) {
		if (i == 3 || i == 6) continue;
		mac = original;
		set_entropy (bytes, 6);
		CHECK (mc_mac_random (&mac, (unsigned char)i, 0) == -1 && errno == EINVAL);
		CHECK (mc_mac_equal (&mac, &original) && entropy_calls == 0);
	}
	/* Every failure must leave the MAC unchanged. In particular, EAGAIN
	 * and ENOSYS are not retried through a weaker device-file fallback.
	 */
	for (mode = 0; mode < 7; mode++) {
		int expected = EIO;
		mac = original;
		set_entropy (bytes, 6);
		switch (mode) {
		case 0: entropy_failure = EACCES; entropy_failure_after = 0; expected = EACCES; break;
		case 1: entropy_failure_after = 0; break;
		case 2: entropy_limit = 2; entropy_failure_after = 1; break;
		case 3: entropy_length = 2; break;
		case 4: entropy_failure = EAGAIN; entropy_failure_after = 0; expected = EAGAIN; break;
		case 5: entropy_failure = ENOSYS; entropy_failure_after = 0; expected = ENOSYS; break;
		case 6: entropy_failure = EAGAIN; entropy_limit = 2; entropy_failure_after = 1; expected = EAGAIN; break;
		}
		CHECK (mc_mac_random (&mac, 6, 0) == -1);
		CHECK (errno == expected);
		CHECK (mc_mac_equal (&mac, &original));
		CHECK (entropy_calls == (mode == 2 || mode == 3 || mode == 6 ? 2 : 1));
	}
	for (mode = 0; mode < 2; mode++) {
		value = 77;
		set_samples (samples, 1);
		entropy_failure = mode ? ENOSYS : EAGAIN;
		entropy_failure_after = 0;
		CHECK (mc_random_bounded (3, &value) == -1 && errno == entropy_failure);
		CHECK (value == 77 && entropy_calls == 1);
	}
}

static const char *
capture_print (const char *keyword)
{
	static char output[8192];
	FILE *f = tmpfile ();
	int saved;
	size_t length;
	CHECK (f != NULL);
	CHECK (fflush (stdout) == 0);
	saved = dup (STDOUT_FILENO);
	CHECK (saved >= 0);
	CHECK (dup2 (fileno (f), STDOUT_FILENO) >= 0);
	mc_maclist_print (keyword);
	CHECK (fflush (stdout) == 0);
	CHECK (dup2 (saved, STDOUT_FILENO) >= 0);
	CHECK (close (saved) == 0);
	__real_rewind (f);
	length = fread (output, 1, sizeof(output)-1, f);
	CHECK (!__real_ferror (f));
	output[length] = '\0';
	CHECK (__real_fclose (f) == 0);
	return output;
}

static void
test_shipped_data (void)
{
	mac_t mac = {{ 0, 0, 0, 0, 0, 0 }};
	reset_file_faults ();
	CHECK (mc_maclist_init () == 0);
	CHECK (data_open_calls == 2 && data_close_calls == 2 && rewind_calls == 0);
	CHECK (strcmp (CARD_NAME (&mac), "XEROX CORPORATION") == 0);
	mac.byte[0] = 8;
	mac.byte[2] = 0x46;
	/* wireless.list has no final newline: the trailing zero must be retained. */
	CHECK (strcmp (CARD_NAME (&mac), "Sony PCWA-C100") == 0);
	CHECK (mc_maclist_is_wireless (&mac));
	check_clean ();
}

static void
test_vendor_selection (void)
{
	const mac_t original = {{ 0xa2, 0xbb, 0xcc, 0xdd, 0xee, 0xff }};
	mac_t mac;
	size_t i, samples[2];
	const unsigned char prefixes[][3] = {{0,0x11,0x20},{0,0x11,0x22},{0,0x11,0x24}};
	const char *names[] = { "Alpha", "Béta 中", "Wireless Corp" };
	const char *printed;
	int type;

	check_clean ();
	mac = original;
	CHECK (strcmp (CARD_NAME (&mac), "unknown") == 0);
	CHECK (!mc_maclist_is_wireless (&mac));
	CHECK (strstr (capture_print (NULL), "Wireless MACs:") != NULL);
	write_lists ("00 11 20 Alpha\r\n00 11 22 Béta 中", "00 11 24 \tWireless\tCorp \t\n");
	reset_file_faults ();
	CHECK (mc_maclist_init () == 0);
	CHECK (data_open_calls == 2 && rewind_calls == 0);
	for (i = 0; i < 3; i++) {
		/* All three union entries, including the exact list boundary. */
		samples[0] = i + 3;
		set_samples (samples, 1);
		mac = original;
		CHECK (mc_maclist_set_random_vendor (&mac, mac_is_anykind) == 0);
		CHECK (memcmp (mac.byte, prefixes[i], 3) == 0);
		CHECK (memcmp (mac.byte + 3, original.byte + 3, 3) == 0);
		CHECK (strcmp (CARD_NAME (&mac), names[i]) == 0);
		CHECK (mc_maclist_is_wireless (&mac) == (i == 2));
		CHECK (entropy_calls == 1);
	}
	samples[0] = 0;
	samples[1] = 5;
	set_samples (samples, 2);
	mac = original;
	CHECK (mc_maclist_set_random_vendor (&mac, mac_is_anykind) == 0);
	CHECK (memcmp (mac.byte, prefixes[2], 3) == 0 && entropy_calls == 2);
	for (type = mac_is_wireless; type <= mac_is_others; type++) {
		samples[0] = 1;
		set_samples (samples, 1);
		mac = original;
		CHECK (mc_maclist_set_random_vendor (&mac, (mac_type_t)type) == 0);
		CHECK (memcmp (mac.byte, prefixes[type == mac_is_wireless ? 2 : 1], 3) == 0);
		set_entropy (NULL, 0);
		mac = original;
		CHECK (mc_maclist_set_random_vendor (&mac, (mac_type_t)type) == -1 && errno == EIO);
		CHECK (mc_mac_equal (&mac, &original));
		for (i = 0; i < 2; i++) {
			set_entropy (NULL, 0);
			entropy_failure = i ? ENOSYS : EAGAIN;
			entropy_failure_after = 0;
			mac = original;
			CHECK (mc_maclist_set_random_vendor (&mac, (mac_type_t)type) == -1);
			CHECK (errno == entropy_failure && entropy_calls == 1);
			CHECK (mc_mac_equal (&mac, &original));
		}
	}
	set_entropy (NULL, 0);
	mac = original;
	CHECK (mc_maclist_set_random_vendor (&mac, (mac_type_t)99) == -1 && errno == EINVAL);
	CHECK (mc_mac_equal (&mac, &original) && entropy_calls == 0);
	printed = capture_print ("Béta");
	CHECK (strstr (printed, "Béta 中") != NULL && strstr (printed, "Alpha") == NULL);
	printed = capture_print (NULL);
	CHECK (strstr (printed, "Wireless Corp") != NULL && strchr (printed, '\t') == NULL);
	check_clean ();

	for (type = 0; type < 3; type++) {
		write_lists (type == 1 ? "00 11 20 Alpha\n" : "", type == 2 ? "00 11 24 Wireless\n" : "");
		CHECK (mc_maclist_init () == 0);
		for (i = mac_is_anykind; i <= mac_is_others; i++) {
			int present = (i == mac_is_anykind && type != 0) ||
				(i == mac_is_others && type == 1) || (i == mac_is_wireless && type == 2);
			samples[0] = 0;
			set_samples (samples, 1);
			mac = original;
			if (present) {
				CHECK (mc_maclist_set_random_vendor (&mac, (mac_type_t)i) == 0);
			} else {
				CHECK (mc_maclist_set_random_vendor (&mac, (mac_type_t)i) == -1 && errno == ENOENT);
				CHECK (mc_mac_equal (&mac, &original) && entropy_calls == 0);
			}
		}
		check_clean ();
	}
}

static void
test_multicast_vendor_filter (void)
{
	mac_t mac = {{2, 3, 4, 5, 6, 7}};
	const mac_t original = mac;
	size_t sample = 0;
	int type;
	check_clean ();
	write_lists ("11 00 AA Group address\n00 11 22 Valid vendor\n", "33 00 00 Group wireless\n");
	CHECK (mc_maclist_init () == 0);
	for (type = mac_is_anykind; type <= mac_is_others; type++) {
		set_samples (&sample, 1);
		if (type == mac_is_wireless) {
			CHECK (mc_maclist_set_random_vendor (&mac, (mac_type_t)type) == -1 && errno == ENOENT);
		} else {
			CHECK (mc_maclist_set_random_vendor (&mac, (mac_type_t)type) == 0);
			CHECK (mac.byte[0] == 0 && mac.byte[1] == 0x11 && mac.byte[2] == 0x22);
		}
	}
	check_clean ();
	write_lists ("11 00 AA Group address\n", "33 00 00 Group wireless\n");
	CHECK (mc_maclist_init () == 0);
	mac = original;
	CHECK (mc_maclist_set_random_vendor (&mac, mac_is_anykind) == -1 && errno == ENOENT);
	CHECK (mc_mac_equal (&mac, &original));
	check_clean ();
}

static void
expect_bad_record (const void *bytes, size_t length, int error)
{
	const mac_t original = {{ 0, 0x11, 0x20, 3, 4, 5 }};
	mac_t mac = original;
	reset_file_faults ();
	write_fixture ("OUI.list", bytes, length);
	write_fixture ("wireless.list", "", 0);
	CHECK (mc_maclist_init () == -1 && errno == error);
	CHECK (strcmp (CARD_NAME (&mac), "unknown") == 0);
	set_entropy (NULL, 0);
	CHECK (mc_maclist_set_random_vendor (&mac, mac_is_anykind) == -1 && errno == ENOENT);
	CHECK (mc_mac_equal (&mac, &original) && entropy_calls == 0);
	check_clean ();
}

static void
test_vendor_records (void)
{
	static const struct { const char *bytes; size_t length; } bad[] = {
#define BAD(s) { s, sizeof(s)-1 }
		/* A lone newline is not a record at all: see
		 * test_vendor_line_endings, which loads a file of blank lines as
		 * an empty database. */
		BAD("0\n"), BAD("00 11\n"), BAD("00 11 22\n"),
		BAD("00 11 22 \n"), BAD("00 11 22   \t\n"), BAD("gg 11 22 Vendor\n"),
		BAD("00 1g 22 Vendor\n"), BAD("00 11 g2 Vendor\n"), BAD("+1 11 22 Vendor\n"),
		BAD("00:11:22 Vendor\n"), BAD("0x 11 22 Vendor\n"), BAD("00 11 2  Vendor\n"),
		BAD("\0"), BAD("00 11 22 A\0Hidden\n"), BAD("00\0 11 22 Vendor\n"),
		BAD("00 11 22 \033[31mVendor\n"), BAD("00 11 22 A\177B\n"),
		BAD("00 11 22 A\233B\n"), BAD("00 11 22 A\302\233B\n"),
		BAD("00 11 22 A\303\n"), BAD("00 11 22 A\300\257\n"),
		BAD("00 11 22 A\355\240\200\n"), BAD("00 11 22 A\364\220\200\200\n"),
		BAD("00 11 22 A\377\n"), BAD("00 11 22 A\342\200\256B\n"),
		BAD("00 11 22 A\342\201\246B\n"), BAD("00 11 22 Good\nshort\n")
#undef BAD
	};
	char record[5000];
	mac_t mac = {{ 0, 0x11, 0x22, 0, 0, 0 }};
	size_t i, length;
	const char *name;

	check_clean ();
	for (i = 0; i < sizeof(bad)/sizeof(bad[0]); i++) {
		expect_bad_record (bad[i].bytes, bad[i].length, EINVAL);
	}
	for (i = 0; i < 32; i++) {
		if (i == '\t' || i == '\n') continue;
		memcpy (record, "00 11 22 A?B\n", 13);
		record[10] = (char)i;
		expect_bad_record (record, 13, EINVAL);
	}
	/* Bounded records larger than the old 511-byte fragments are complete. */
	for (length = 600; length <= 4095; length += 3495) {
		memcpy (record, "00 11 22 ", 9);
		memset (record + 9, 'x', length - 9);
		write_fixture ("OUI.list", record, length);
		write_fixture ("wireless.list", "", 0);
		CHECK (mc_maclist_init () == 0);
		name = CARD_NAME (&mac);
		CHECK (strlen (name) == length - 9 && name[length-10] == 'x');
		check_clean ();
	}
	memcpy (record, "00 11 22 ", 9);
	memset (record + 9, 'x', sizeof(record)-9);
	expect_bad_record (record, 4096, EOVERFLOW);
	record[4096] = '\n';
	expect_bad_record (record, 4097, EOVERFLOW);
	write_lists ("00 11 22 Télécom 中 😀\n", "");
	CHECK (mc_maclist_init () == 0);
	CHECK (strcmp (CARD_NAME (&mac), "Télécom 中 😀") == 0);
	check_clean ();
}

static void
test_failures_and_reinitialization (void)
{
	char others[4096], wireless[4096];
	size_t i, used = 0;
	long attempts, failure, baseline;
	mac_t mac = {{ 0, 0x11, 0x20, 0, 0, 0 }};

	for (i = 0; i < 65; i++) {
		used += (size_t)snprintf (others + used, sizeof(others) - used, "00 11 %02x Vendor %zu\n", (unsigned int)i, i);
		CHECK (used < sizeof(others));
	}
	used = 0;
	for (i = 0; i < 33; i++) {
		used += (size_t)snprintf (wireless + used, sizeof(wireless) - used, "00 22 %02x Wireless %zu\n", (unsigned int)i, i);
		CHECK (used < sizeof(wireless));
	}
	write_lists (others, wireless);
	allocation_attempts = 0;
	CHECK (mc_maclist_init () == 0);
	attempts = allocation_attempts;
	CHECK (attempts > 98); /* Names plus multiple reallocations in both lists. */
	baseline = live_allocations;
	CHECK (strcmp (CARD_NAME (&mac), "Vendor 32") == 0);
	CHECK (mc_maclist_init () == 0 && live_allocations == baseline);
	check_clean ();
	for (failure = 0; failure < attempts; failure++) {
		fail_allocation_after = failure;
		CHECK (mc_maclist_init () == -1 && errno == ENOMEM);
		fail_allocation_after = -1;
		CHECK (strcmp (CARD_NAME (&mac), "unknown") == 0);
		check_clean ();
	}
	CHECK (mc_maclist_init () == 0);
	baseline = live_allocations;
	write_lists ("00 11 20 Replacement\n", "short\n");
	CHECK (mc_maclist_init () == -1 && errno == EINVAL);
	CHECK (strcmp (CARD_NAME (&mac), "Vendor 32") == 0);
	CHECK (live_allocations == baseline);
	fail_allocation_after = 0;
	CHECK (mc_maclist_init () == -1 && errno == ENOMEM);
	fail_allocation_after = -1;
	CHECK (strcmp (CARD_NAME (&mac), "Vendor 32") == 0 && live_allocations == baseline);
	check_clean ();
	write_lists (others, wireless);
	for (failure = 0; failure < 2; failure++) {
		reset_file_faults ();
		fopen_failure_after = failure;
		CHECK (mc_maclist_init () == -1 && errno == EACCES);
		check_clean ();
		reset_file_faults ();
		fclose_failure_after = failure;
		CHECK (mc_maclist_init () == -1 && errno == EIO);
		check_clean ();
	}
	for (failure = 0; failure < 3; failure++) {
		reset_file_faults ();
		file_failure_after = failure == 0 ? 0 : 40;
		file_failure_errno = failure == 2 ? 0 : EIO;
		CHECK (mc_maclist_init () == -1 && errno == EIO);
		check_clean ();
	}
	reset_file_faults ();
	file_interrupts = 3;
	CHECK (mc_maclist_init () == 0 && clearerr_calls == 3);
	CHECK (strcmp (CARD_NAME (&mac), "Vendor 32") == 0);
	CHECK (data_open_calls == 2 && data_close_calls == 2 && rewind_calls == 0);
	check_clean ();
	reset_file_faults ();
}

/* mc_mac_read_string must accept exactly one layout and never publish a
 * partial result. These cases spell out the format instead of relying on the
 * exhaustive single-byte mutation above.
 */
static void
test_mac_read_string_layout (void)
{
	static const char * const bad[] = {
		/* Wrong length, including one octet short or long. */
		"", ":", "::", ":::", ":::::", ":::::::", "0", "01", "01:",
		"01:2", "01:23", "01:23:", "01:23:4", "01:23:45", "01:23:45:",
		"01:23:45:6", "01:23:45:67", "01:23:45:67:", "01:23:45:67:8",
		"01:23:45:67:89", "01:23:45:67:89:", "01:23:45:67:89:a",
		"01:23:45:67:89:ab:", "01:23:45:67:89:abc",
		"001:23:45:67:89:ab", "01:023:45:67:89:ab", "01:23:045:67:89:ab",
		"01:23:45:067:89:ab", "01:23:45:67:089:ab", "01:23:45:67:89:0ab",
		"01:23:45:67:89:ab\n", "\n01:23:45:67:89:ab", "01:23:45:67:89:ab ",
		" 1:23:45:67:89:ab", "01:23:45:67:89:a ",
		/* Wrong separators. */
		"01-23-45-67-89-ab", "01.23.45.67.89.ab", "01 23 45 67 89 ab",
		"01:23-45:67:89:ab", "01:23:45:67:89;ab", "01;23:45:67:89:ab",
		"0::23:45:67:89:ab", "01:::23:45:67:89:ab", ":1:23:45:67:89:ab",
		/* Non-hex letters and signs. */
		"0g:23:45:67:89:ab", "g0:23:45:67:89:ab", "01:g3:45:67:89:ab",
		"01:23:g5:67:89:ab", "01:23:45:g7:89:ab", "01:23:45:67:g9:ab",
		"01:23:45:67:89:gb", "01:23:45:67:89:aG", "0x:23:45:67:89:ab",
		"0X:23:45:67:89:ab", "+1:23:45:67:89:ab", "-1:23:45:67:89:ab",
		"0 :23:45:67:89:ab", "01\t23:45:67:89:ab",
		/* Control characters and high bytes where hex is required. */
		"0\0:23:45:67:89:ab", "0\001:23:45:67:89:ab", "0\177:23:45:67:89:ab",
		"0\377:23:45:67:89:ab", "01:23:45:67:89:\177", "01:23:45:67:89:a\177"
	};
	const mac_t original = {{ 0xa2, 0x34, 0x56, 0x78, 0x9a, 0xbc }};
	static const struct {
		const char *text;
		unsigned char byte[6];
	} good[] = {
		{ "00:00:00:00:00:00", { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 } },
		{ "ff:ff:ff:ff:ff:ff", { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff } },
		{ "FF:FF:FF:FF:FF:FF", { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff } },
		{ "01:23:45:67:89:ab", { 0x01, 0x23, 0x45, 0x67, 0x89, 0xab } },
		{ "01:23:45:67:89:aB", { 0x01, 0x23, 0x45, 0x67, 0x89, 0xab } },
		{ "Ab:Cd:eF:01:23:45", { 0xab, 0xcd, 0xef, 0x01, 0x23, 0x45 } },
		{ "0f:F0:0f:F0:0f:F0", { 0x0f, 0xf0, 0x0f, 0xf0, 0x0f, 0xf0 } }
	};
	mac_t mac;
	size_t i;

	for (i = 0; i < sizeof(bad)/sizeof(bad[0]); i++) {
		mac = original;
		CHECK (mc_mac_read_string (&mac, bad[i]) == -1);
		CHECK (errno == EINVAL);
		CHECK (mc_mac_equal (&mac, &original));
	}
	for (i = 0; i < sizeof(good)/sizeof(good[0]); i++) {
		mac = original;
		CHECK (mc_mac_read_string (&mac, good[i].text) == 0);
		CHECK (memcmp (mac.byte, good[i].byte, 6) == 0);
	}
	mac = original;
	CHECK (mc_mac_read_string (&mac, NULL) == -1);
	CHECK (errno == EINVAL && mc_mac_equal (&mac, &original));
}

/* Every octet must be reachable in every randomized position, and the two
 * reserved bits of the first octet must follow the documented rule on every
 * draw. A wrong entropy offset or a transposition shows up here.
 */
static void
test_mac_random_octets (void)
{
	const unsigned char pattern[6] = { 0x01, 0x23, 0x45, 0x67, 0x89, 0xab };
	const mac_t original = {{ 0x9c, 0x22, 0x33, 0x44, 0x55, 0x66 }};
	unsigned char entropy[6];
	mac_t mac;
	int mode;

	memcpy (entropy, pattern, sizeof(entropy));
	for (mode = 0; mode <= 1; mode++) {
		mac = original;
		set_entropy (entropy, 6);
		CHECK (mc_mac_random (&mac, 6, (char)mode) == 0);
		CHECK (entropy_calls == 1);
		CHECK (mac.byte[0] == (unsigned char)((pattern[0] & 0xfc) | (mode ? 0 : 2)));
		CHECK (memcmp (mac.byte + 1, pattern + 1, 5) == 0);

		mac = original;
		set_entropy (entropy, 3);
		CHECK (mc_mac_random (&mac, 3, (char)mode) == 0);
		CHECK (entropy_calls == 1);
		CHECK (memcmp (mac.byte, original.byte, 3) == 0);
		CHECK (memcmp (mac.byte + 3, pattern, 3) == 0);
	}
}

static void
test_mac_random_coverage (void)
{
	/* 37 and 73 are both coprime with 256, so every position sweeps every
	 * octet value exactly once while the other positions stay distinct.
	 */
	size_t counts[6][256], first[2][256];
	unsigned char entropy[6], prefix[3];
	const mac_t original = {{ 0x9c, 0x22, 0x33, 0x44, 0x55, 0x66 }};
	mac_t mac;
	size_t position, round, value, reserved;
	int mode;

	memset (counts, 0, sizeof(counts));
	memset (first, 0, sizeof(first));
	memcpy (prefix, original.byte, 3);
	for (round = 0; round < 256; round++) {
		for (position = 0; position < 6; position++)
			entropy[position] = (unsigned char)(round + position * 37);
		for (mode = 0; mode <= 1; mode++) {
			mac = original;
			set_entropy (entropy, 6);
			CHECK (mc_mac_random (&mac, 6, (char)mode) == 0);
			CHECK (entropy_calls == 1);
			for (position = 0; position < 6; position++) {
				value = position == 0
					? (size_t)((entropy[0] & 0xfc) | (mode ? 0 : 2))
					: (size_t)entropy[position];
				CHECK (mac.byte[position] == (unsigned char)value);
				counts[position][value]++;
			}
			first[mode][mac.byte[0]]++;
		}
	}
	for (value = 0; value < 256; value++) {
		/* The first octet is never a group address; every other octet
		 * takes every value exactly once per --bia setting.
		 */
		CHECK (counts[0][value] == ((value & 1) ? 0 : 4));
		for (position = 1; position < 6; position++)
			CHECK (counts[position][value] == 2);
	}
	for (mode = 0; mode <= 1; mode++) {
		/* Bit 1 follows --bia on every draw, and only its half is used. */
		reserved = mode ? 0 : 2;
		for (value = 0; value < 256; value++)
			CHECK (first[mode][value] == (((value & 1) == 0 && (value & 2) == reserved) ? 4 : 0));
	}

	memset (counts, 0, sizeof(counts));
	for (round = 0; round < 256; round++) {
		for (position = 0; position < 3; position++)
			entropy[position] = (unsigned char)(round + position * 73);
		mac = original;
		set_entropy (entropy, 3);
		CHECK (mc_mac_random (&mac, 3, 0) == 0);
		CHECK (entropy_calls == 1);
		CHECK (memcmp (mac.byte, prefix, 3) == 0);
		for (position = 0; position < 3; position++)
			counts[3 + position][mac.byte[3 + position]]++;
	}
	for (value = 0; value < 256; value++) {
		CHECK (counts[0][value] == 0 && counts[1][value] == 0 && counts[2][value] == 0);
		for (position = 3; position < 6; position++)
			CHECK (counts[position][value] == 1);
	}
}

/* Both the three-octet and the six-octet form must fail without touching the
 * destination, including after a partial multi-chunk read.
 */
static void
test_mac_random_failures (void)
{
	const unsigned char fresh[6] = { 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a };
	const mac_t original = {{ 0xa3, 0x22, 0x33, 0x44, 0x55, 0x66 }};
	const int errors[] = { EACCES, EIO, EAGAIN, ENOSYS };
	const size_t lengths[] = { 3, 6 };
	unsigned char bytes[6];
	mac_t mac;
	size_t i, length, error;

	memcpy (bytes, fresh, sizeof(bytes));
	for (i = 0; i < sizeof(lengths)/sizeof(lengths[0]); i++) {
		length = lengths[i];
		for (error = 0; error < sizeof(errors)/sizeof(errors[0]); error++) {
			mac = original;
			set_entropy (bytes, 6);
			entropy_failure = errors[error];
			entropy_failure_after = 0;
			CHECK (mc_mac_random (&mac, (unsigned char)length, 0) == -1);
			CHECK (errno == errors[error] && entropy_calls == 1);
			CHECK (mc_mac_equal (&mac, &original));

			/* Refuse to publish a half-filled candidate. */
			mac = original;
			set_entropy (bytes, 6);
			entropy_failure = errors[error];
			entropy_failure_after = 1;
			entropy_limit = 2;
			CHECK (mc_mac_random (&mac, (unsigned char)length, 0) == -1);
			CHECK (errno == errors[error] && entropy_calls == 2);
			CHECK (mc_mac_equal (&mac, &original));
			entropy_limit = sizeof(entropy);

			/* A short read is an error too. */
			mac = original;
			set_entropy (bytes, 6);
			entropy_length = 2;
			CHECK (mc_mac_random (&mac, (unsigned char)length, 0) == -1);
			CHECK (errno == EIO && entropy_calls == 2);
			CHECK (mc_mac_equal (&mac, &original));
		}
		/* Interrupts are retried, and the retry publishes the full value. */
		mac = original;
		set_entropy (bytes, 6);
		entropy_interrupts = 1;
		entropy_limit = 2;
		CHECK (mc_mac_random (&mac, (unsigned char)length, 0) == 0);
		CHECK ((size_t)entropy_calls == 1 + (length + 1) / 2);
		CHECK (memcmp (mac.byte + 6 - length, fresh, length) == 0);
		if (length == 6) {
			/* Unicast, locally administered: bit 0 clear, bit 1 set. */
			CHECK (mac.byte[0] == 0x5a);
			CHECK (memcmp (mac.byte + 1, fresh + 1, 5) == 0);
		} else {
			CHECK (memcmp (mac.byte, original.byte, 3) == 0);
		}
		entropy_limit = sizeof(entropy);
	}
}

/* 2^64 mod bound is the smallest sample the rejection loop accepts. Each
 * constant in these tables was computed without using the implementation.
 */
static const struct {
	size_t bound;
	size_t threshold;
} rejection_thresholds[] = {
	{              1,                     0 },
	{              2,                     0 },
	{              3,                     1 },
	{              4,                     0 },
	{              5,                     1 },
	{              6,                     4 },
	{              7,                     2 },
	{              9,                     7 },
	{             10,                     6 },
	{             11,                     5 },
	{             17,                     1 },
	{            255,                     1 },
	{           1000,                   616 },
	{          65537,                     1 },
	{     4294967295U,                     1 },
	{     4294967297U,                     1 },
	{  SIZE_MAX/2 + 2,           SIZE_MAX/2 },
	{         SIZE_MAX,                     1 }
};

static size_t
uniform_samples (size_t *samples, size_t bound, size_t threshold, size_t repeats)
{
	size_t used = 0, i, round, aligned = ((threshold + bound - 1) / bound) * bound;

	for (i = 0; i < threshold; i++) samples[used++] = i;
	for (round = 0; round < repeats; round++)
		for (i = 0; i < bound; i++)
			samples[used++] = aligned + round * bound + i;
	return used;
}

static void
test_random_bounded_rejection (void)
{
	size_t samples[2], value;
	size_t i;

	for (i = 0; i < sizeof(rejection_thresholds)/sizeof(rejection_thresholds[0]); i++) {
		size_t bound = rejection_thresholds[i].bound;
		size_t threshold = rejection_thresholds[i].threshold;

		CHECK (threshold < bound);
		/* The threshold itself is accepted, and it is the smallest value
		 * that is: everything below it is drawn again rather than folded
		 * back onto a reachable outcome.
		 */
		value = 12345;
		samples[0] = threshold;
		set_samples (samples, 1);
		CHECK (mc_random_bounded (bound, &value) == 0);
		CHECK (value == threshold % bound && entropy_calls == 1);
		if (threshold > 0) {
			value = 12345;
			samples[0] = threshold - 1;
			set_samples (samples, 1);
			CHECK (mc_random_bounded (bound, &value) == -1);
			/* The rejected draw is retried, so entropy is asked twice. */
			CHECK (errno == EIO && value == 12345 && entropy_calls == 2);
		}
	}
	/* Even the tightest bound keeps its single outcome reachable. */
	value = 12345;
	samples[0] = 0;
	set_samples (samples, 1);
	CHECK (mc_random_bounded (1, &value) == 0);
	CHECK (value == 0 && entropy_calls == 1);
}

static void
test_random_bounded_distribution (void)
{
	static const struct { size_t bound, threshold; } bounded[] = {
		{  2, 0 }, {  3, 1 }, {  4, 0 }, {  5, 1 }, {  6, 4 }, {  7, 2 },
		{  8, 0 }, {  9, 7 }, { 10, 6 }, { 11, 5 }, { 12, 4 }, { 16, 0 },
		{ 17, 1 }
	};
	size_t samples[512], counts[32];
	const size_t repeats = 20;
	size_t i, j, bound, threshold, drawn, value, selected;

	for (i = 0; i < sizeof(bounded)/sizeof(bounded[0]); i++) {
		bound = bounded[i].bound;
		threshold = bounded[i].threshold;
		CHECK (bound <= sizeof(counts)/sizeof(counts[0]));
		drawn = uniform_samples (samples, bound, threshold, repeats);
		CHECK (drawn <= sizeof(samples)/sizeof(samples[0]));
		set_samples (samples, drawn);
		memset (counts, 0, sizeof(counts));
		selected = 0;
		for (;;) {
			if (mc_random_bounded (bound, &value) < 0) break;
			CHECK (value < bound);
			counts[value]++;
			selected++;
		}
		CHECK (errno == EIO);
		/* The rejected samples are drawn again, and every remaining sample
		 * fills a whole number of cycles, so each outcome is exact.
		 */
		CHECK (selected == repeats * bound);
		/* One more draw is asked than there are samples: the last one is
		 * the retry that discovers the exhausted source.
		 */
		CHECK ((size_t)entropy_calls == drawn + 1);
		for (j = 0; j < bound; j++)
			CHECK (counts[j] == repeats);
	}
}

/* The kernel CSPRNG must be the only entropy source: no PRNG, no device
 * file, nothing seeded per process. The syscall wrapper intercepts every
 * syscall() call made by the code under test, so these direct calls reach
 * the real kernel and show the platform hands out independent data.
 */
static void
test_kernel_entropy (void)
{
	unsigned char first[1024], second[1024];
	long first_count, second_count;
	size_t i, differing = 0, distinct = 0, seen[256];

	first_count = __real_syscall (SYS_getrandom, first, sizeof(first), 0x0001U);
	second_count = __real_syscall (SYS_getrandom, second, sizeof(second), 0x0001U);
	if (first_count != (long)sizeof(first) || second_count != (long)sizeof(second)) {
		printf ("input-data: kernel entropy unavailable; live kernel check skipped\n");
		return;
	}
	for (i = 0; i < sizeof(first); i++)
		if (first[i] != second[i]) differing++;
	memset (seen, 0, sizeof(seen));
	for (i = 0; i < sizeof(first); i++)
		if (!seen[first[i]]++) distinct++;
	/* Two independent draws of the same process must not repeat, and the
	 * kernel must not degenerate into a constant or a small counter.
	 */
	CHECK (differing > sizeof(first) / 4);
	CHECK (distinct >= 240);
}

/* Records are only separated by newlines: a trailing CR belongs to the
 * terminator, an embedded one is a hidden separator and is rejected.
 */
static void
test_vendor_line_endings (void)
{
	mac_t mac = {{ 0x00, 0x11, 0x22, 0, 0, 0 }};

	check_clean ();
	/* A missing final newline must not lose or truncate the last record. */
	write_lists ("00 11 22 No Newline", "");
	CHECK (mc_maclist_init () == 0);
	CHECK (strcmp (CARD_NAME (&mac), "No Newline") == 0);
	check_clean ();

	write_lists ("00 11 22 Crlf One\r\n00 11 23 Crlf Two\r\n", "");
	CHECK (mc_maclist_init () == 0);
	CHECK (strcmp (CARD_NAME (&mac), "Crlf One") == 0);
	mac.byte[2] = 0x23;
	CHECK (strcmp (CARD_NAME (&mac), "Crlf Two") == 0);
	mac.byte[2] = 0x22;
	check_clean ();

	/* A trailing CR without a newline is still a terminator. */
	write_lists ("00 11 22 Trailing CR\r", "");
	CHECK (mc_maclist_init () == 0);
	CHECK (strcmp (CARD_NAME (&mac), "Trailing CR") == 0);
	check_clean ();

	expect_bad_record ("00 11 22 A\rB\n", sizeof("00 11 22 A\rB\n")-1, EINVAL);
	expect_bad_record ("00 11 22 Two\rCRs\r\n", sizeof("00 11 22 Two\rCRs\r\n")-1, EINVAL);
	check_clean ();

	/* A blank line is an editing artifact, not a hidden record separator:
	 * it is ignored, so a stray one cannot take the database away, and a
	 * file containing only blank lines is an empty database.
	 */
	write_lists ("00 11 22 One\n\n\r\n00 11 23 Two\n\n", "");
	CHECK (mc_maclist_init () == 0);
	CHECK (strcmp (CARD_NAME (&mac), "One") == 0);
	mac.byte[2] = 0x23;
	CHECK (strcmp (CARD_NAME (&mac), "Two") == 0);
	mac.byte[2] = 0x22;
	check_clean ();

	write_lists ("\n\r\n\n\n", "");
	CHECK (mc_maclist_init () == 0);
	CHECK (strcmp (CARD_NAME (&mac), "unknown") == 0);
	CHECK (mc_maclist_set_random_vendor (&mac, mac_is_anykind) == -1);
	CHECK (errno == ENOENT);
	check_clean ();
}

/* Empty files are an empty database, not an error: every random-vendor
 * request must fail with ENOENT before any entropy is drawn.
 */
static void
test_vendor_empty_lists (void)
{
	mac_t mac = {{ 2, 3, 4, 5, 6, 7 }};
	const mac_t original = mac;
	const char *printed;
	int type;

	check_clean ();
	write_lists ("", "");
	CHECK (mc_maclist_init () == 0);
	printed = capture_print (NULL);
	CHECK (strstr (printed, "Misc MACs:") != NULL);
	CHECK (strstr (printed, "Wireless MACs:") != NULL);
	CHECK (strstr (printed, " - ") == NULL);
	for (type = mac_is_anykind; type <= mac_is_others; type++) {
		set_entropy (NULL, 0);
		mac = original;
		CHECK (mc_maclist_set_random_vendor (&mac, (mac_type_t)type) == -1);
		CHECK (errno == ENOENT);
		CHECK (entropy_calls == 0);
		CHECK (mc_mac_equal (&mac, &original));
	}
	CHECK (!mc_maclist_is_wireless (&mac));
	CHECK (strcmp (CARD_NAME (&mac), "unknown") == 0);
	check_clean ();
}

/* A database that cannot be opened must fail closed: no partial list, no
 * stale entries and no random-vendor selection from nothing.
 */
static void
test_vendor_missing_file (void)
{
	const mac_t original = {{ 0x00, 0x11, 0x20, 0, 0, 0 }};
	mac_t mac = original;
	char path[4096];

	check_clean ();
	write_lists ("00 11 20 Present\n", "00 11 24 Wireless\n");
	CHECK (mc_maclist_init () == 0);
	CHECK (strcmp (CARD_NAME (&mac), "Present") == 0);
	check_clean ();

	CHECK (snprintf (path, sizeof(path), "%s/OUI.list", LISTDIR) < (int)sizeof(path));
	CHECK (remove (path) == 0);
	reset_file_faults ();
	CHECK (mc_maclist_init () == -1 && errno == ENOENT);
	CHECK (strcmp (CARD_NAME (&mac), "unknown") == 0);
	CHECK (mc_maclist_is_wireless (&mac) == 0);
	set_entropy (NULL, 0);
	CHECK (mc_maclist_set_random_vendor (&mac, mac_is_anykind) == -1 && errno == ENOENT);
	CHECK (mc_mac_equal (&mac, &original) && entropy_calls == 0);
	check_clean ();

	write_lists ("00 11 20 Present\n", "00 11 24 Wireless\n");
	CHECK (mc_maclist_init () == 0);
	CHECK (strcmp (CARD_NAME (&mac), "Present") == 0);
	check_clean ();
}

/* Repeated rows stay rows: they are all visible and each is as likely to be
 * chosen as any other eligible row, while group rows never are.
 */
static void
test_vendor_duplicate_rows (void)
{
	const mac_t original = {{ 0x00, 0x11, 0x22, 5, 6, 7 }};
	mac_t mac = original;
	size_t samples[64], drawn, selections = 0;
	const char *printed;

	check_clean ();
	write_lists ("00 11 22 Same\n00 11 22 Same\n11 11 22 Group\n00 11 22 Same\n", "");
	CHECK (mc_maclist_init () == 0);
	CHECK (strcmp (CARD_NAME (&mac), "Same") == 0);
	printed = capture_print (NULL);
	CHECK (strstr (printed, "0000 - 00:11:22 - Same") != NULL);
	CHECK (strstr (printed, "0001 - 00:11:22 - Same") != NULL);
	CHECK (strstr (printed, "0002 - 11:11:22 - Group") != NULL);
	CHECK (strstr (printed, "0003 - 00:11:22 - Same") != NULL);

	drawn = uniform_samples (samples, 3, 1, 20);
	CHECK (drawn <= sizeof(samples)/sizeof(samples[0]));
	set_samples (samples, drawn);
	for (;;) {
		mac = original;
		if (mc_maclist_set_random_vendor (&mac, mac_is_anykind) < 0) break;
		CHECK (mac.byte[0] == 0x00 && mac.byte[1] == 0x11 && mac.byte[2] == 0x22);
		CHECK (memcmp (mac.byte + 3, original.byte + 3, 3) == 0);
		selections++;
	}
	CHECK (errno == EIO);
	/* Three eligible rows over twenty whole cycles: sixty selections. */
	CHECK (selections == 60 && (size_t)entropy_calls == drawn + 1);
	check_clean ();
}

/* Group-address rows anywhere in the list, including between, before and
 * after usable rows, must be counted out of the uniform sample.
 */
static void
test_vendor_uniform_selection (void)
{
	/* Eleven eligible OUI rows and five eligible wireless rows; both lists
	 * also carry group-address rows, three of them interleaved at the end.
	 */
	unsigned char expected[16][3];
	const mac_t original = {{ 0xa2, 0xbb, 0xcc, 0xdd, 0xee, 0xff }};
	mac_t mac = original;
	char others[4096], wireless[1024];
	size_t samples[512], counts[16], threshold, drawn, used;
	size_t i, j, eligible, first, selected, unicast, group;
	int type;

	check_clean ();
	/* expected[] is filled in selection order: the eligible OUI rows first,
	 * then the eligible wireless rows. Group rows are interleaved every
	 * third row so they sit before, between and after usable ones.
	 */
	used = 0;
	unicast = group = 0;
	for (i = 0; i < 17; i++) {
		if (i % 3 == 0) {
			used += (size_t) snprintf (others + used, sizeof(others) - used,
				"%02x %02x %02x Group OUI %02lu\n",
				(unsigned)(0x21 + 2 * group), (unsigned)(0x80 + group),
				0x00, (unsigned long)group);
			group++;
		} else {
			used += (size_t) snprintf (others + used, sizeof(others) - used,
				"%02x %02x %02x Real Vendor %02lu\n",
				(unsigned)(0x20 + 2 * unicast), (unsigned)unicast,
				0x00, (unsigned long)unicast);
			expected[unicast][0] = (unsigned char)(0x20 + 2 * unicast);
			expected[unicast][1] = (unsigned char)unicast;
			expected[unicast][2] = 0x00;
			unicast++;
		}
		CHECK (used < sizeof(others));
	}
	CHECK (unicast == 11 && group == 6);
	used = 0;
	unicast = 11;
	group = 0;
	for (i = 0; i < 8; i++) {
		if (i % 3 == 0) {
			used += (size_t) snprintf (wireless + used, sizeof(wireless) - used,
				"%02x %02x %02x Group Radio %02lu\n",
				(unsigned)(0x41 + 2 * group), (unsigned)(0x90 + group),
				0x00, (unsigned long)group);
			group++;
		} else {
			used += (size_t) snprintf (wireless + used, sizeof(wireless) - used,
				"%02x %02x %02x Real Radio %02lu\n",
				(unsigned)(0x40 + 2 * (unicast - 11)),
				(unsigned)(unicast - 11), 0x00, (unsigned long)unicast);
			expected[unicast][0] = (unsigned char)(0x40 + 2 * (unicast - 11));
			expected[unicast][1] = (unsigned char)(unicast - 11);
			expected[unicast][2] = 0x00;
			unicast++;
		}
		CHECK (used < sizeof(wireless));
	}
	CHECK (unicast == 16 && group == 3);
	/* unicast is now the total row count, so the wireless rows continue at
	 * index 11 and 2 * (unicast - 11) keeps their first octet even.
	 */
	write_lists (others, wireless);
	CHECK (mc_maclist_init () == 0);

	for (type = mac_is_anykind; type <= mac_is_others; type++) {
		switch (type) {
		case mac_is_anykind: eligible = 16; first = 0; threshold = 0; break;
		case mac_is_wireless: eligible = 5; first = 11; threshold = 1; break;
		default:               eligible = 11; first = 0; threshold = 5; break;
		}
		drawn = uniform_samples (samples, eligible, threshold, 20);
		CHECK (drawn <= sizeof(samples)/sizeof(samples[0]));
		set_samples (samples, drawn);
		memset (counts, 0, sizeof(counts));
		selected = 0;
		for (;;) {
			mac = original;
			if (mc_maclist_set_random_vendor (&mac, (mac_type_t)type) < 0) break;
			CHECK ((mac.byte[0] & 1) == 0);
			CHECK (memcmp (mac.byte + 3, original.byte + 3, 3) == 0);
			for (j = 0; j < 16; j++)
				if (memcmp (mac.byte, expected[j], 3) == 0) break;
			CHECK (j < 16 && j >= first && j < first + eligible);
			counts[j - first]++;
			selected++;
		}
		CHECK (errno == EIO);
		CHECK (selected == 20 * eligible);
		CHECK ((size_t)entropy_calls == drawn + 1);
		for (j = 0; j < eligible; j++)
			CHECK (counts[j] == 20);
	}
	check_clean ();
}

/* Requests larger than one syscall are split at 256 bytes and reassembled
 * in order; a short read is not silently padded.
 */
static void
test_entropy_chunking (void)
{
	static const size_t lengths[] = { 1, 255, 256, 257, 512, 513, 1024 };
	unsigned char bytes[1024], output[1024];
	size_t i, length;

	for (i = 0; i < sizeof(bytes); i++) bytes[i] = (unsigned char)(i * 7 + 3);
	for (i = 0; i < sizeof(lengths)/sizeof(lengths[0]); i++) {
		length = lengths[i];
		memset (output, 0, sizeof(output));
		set_entropy (bytes, length);
		CHECK (mc_random_bytes (output, length) == 0);
		CHECK (memcmp (bytes, output, length) == 0);
		CHECK ((size_t)entropy_calls == (length + 255) / 256);
	}
	/* Fewer bytes than requested must be reported, not invented. */
	set_entropy (bytes, 600);
	entropy_limit = 256;
	CHECK (mc_random_bytes (output, 601) == -1);
	CHECK (errno == EIO);
	entropy_limit = sizeof(entropy);
}

/* The printed form and the accepted form must be the same layout. */
static void
test_mac_string_round_trip (void)
{
	unsigned char bytes[6] = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55 };
	const mac_t sentinel = {{ 0xa2, 0x34, 0x56, 0x78, 0x9a, 0xbc }};
	mac_t mac, parsed;
	char text[18];
	unsigned position, value;

	memcpy (mac.byte, bytes, 6);
	mc_mac_into_string (&mac, text);
	CHECK (strlen (text) == 17);
	CHECK (strcmp (text, "00:11:22:33:44:55") == 0);
	for (position = 0; position < 6; position++) {
		for (value = 0; value < 256; value++) {
			mac.byte[position] = (unsigned char)value;
			mc_mac_into_string (&mac, text);
			parsed = sentinel;
			CHECK (mc_mac_read_string (&parsed, text) == 0);
			CHECK (memcmp (mac.byte, parsed.byte, 6) == 0);
		}
		mac.byte[position] = bytes[position];
	}
	/* Group addresses round-trip too: only kernel random output avoids them. */
	mac.byte[0] = 0xff;
	mc_mac_into_string (&mac, text);
	CHECK (strcmp (text, "ff:11:22:33:44:55") == 0);
}

/* Only "XX<sep>XX<sep>XX<sep>Name" is a record, where the separator is a
 * space or a tab. Everything else in the prefix is data, not a separator.
 */
static void
test_vendor_prefix_validation (void)
{
	/* Rejected before any name is accepted. */
	static const struct { const char *bytes; size_t length; } bad[] = {
#define BAD_PREFIX(s) { s, sizeof(s)-1 }
		BAD_PREFIX("\200 11 22 Vendor\n"), BAD_PREFIX("00 \2001 22 Vendor\n"),
		BAD_PREFIX("00 11\20022 Vendor\n"), BAD_PREFIX("00 11 22\300Vendor\n"),
		BAD_PREFIX("00 11 22 \300Vendor\n"), BAD_PREFIX("0\200 11 22 Vendor\n"),
		BAD_PREFIX("00 11 22\0Vendor\n"), BAD_PREFIX("\t0 11 22 Vendor\n"),
		BAD_PREFIX(" 0 11 22 Vendor\n"), BAD_PREFIX("00 11 2  Vendor\n"),
		BAD_PREFIX("00 1  2 Vendor\n"), BAD_PREFIX("00:11:22 Vendor\n"),
		BAD_PREFIX("00-11-22 Vendor\n"), BAD_PREFIX("00\t11:22 Vendor\n"),
		BAD_PREFIX("00 11 22\tVendor\0\n"), BAD_PREFIX("00 11 2\t Vendor\n"),
		BAD_PREFIX("0 11 22 2 Vendor\n"), BAD_PREFIX("00 11\t2 Vendor\n"),
		BAD_PREFIX("00  1  2 Vendor\n"), BAD_PREFIX("00 11 22 \t\0\n")
#undef BAD_PREFIX
	};
	/* Accepted: tabs are separators, leading blanks are skipped and inner
	 * blanks and tabs inside the name are kept, tab-normalized.
	 */
	static const struct { const char *bytes; const char *name; } good[] = {
		{ "00\t11\t22\tTabbed\n",             "Tabbed" },
		{ "00 11 22 \t Vendor\n",             "Vendor" },
		{ "00 11 22   Padded\n",              "Padded" },
		{ "00 11 22 Tabbed\tName\n",          "Tabbed Name" },
		{ "00 11 22 A  B\n",                  "A  B" },
		{ "00 11 22 Trailing   \n",           "Trailing" }
	};
	mac_t mac = {{ 0x00, 0x11, 0x22, 0, 0, 0 }};
	size_t i;

	check_clean ();
	for (i = 0; i < sizeof(bad)/sizeof(bad[0]); i++)
		expect_bad_record (bad[i].bytes, bad[i].length, EINVAL);
	for (i = 0; i < sizeof(good)/sizeof(good[0]); i++) {
		write_fixture ("OUI.list", good[i].bytes, strlen (good[i].bytes));
		write_fixture ("wireless.list", "", 0);
		CHECK (mc_maclist_init () == 0);
		CHECK (strcmp (CARD_NAME (&mac), good[i].name) == 0);
		check_clean ();
	}
	/* A record with a name made of blanks only is not a record. */
	write_fixture ("OUI.list", "00 11 22\t\n", 10);
	write_fixture ("wireless.list", "", 0);
	CHECK (mc_maclist_init () == -1 && errno == EINVAL);
	check_clean ();

	/* Wireless wins over OUI for the same prefix. */
	write_lists ("00 11 22 Wired Name\n", "00 11 22 Radio Name\n");
	CHECK (mc_maclist_init () == 0);
	CHECK (strcmp (CARD_NAME (&mac), "Radio Name") == 0);
	CHECK (mc_maclist_is_wireless (&mac));
	check_clean ();
}

/* Group-address rows before, between and after usable rows never become an
 * interface address, and the usable row order decides the sample.
 */
static void
test_vendor_group_positions (void)
{
	mac_t mac = {{ 2, 3, 4, 5, 6, 7 }};
	const mac_t original = mac;
	size_t sample = 0;

	check_clean ();
	write_lists ("11 11 00 First group\n33 33 00 Second group\n55 55 00 Third group\n00 11 20 Only usable\n",
	             "41 41 00 Fourth group\n63 63 00 Fifth group\n85 85 00 Sixth group\n");
	CHECK (mc_maclist_init () == 0);
	set_samples (&sample, 1);
	mac = original;
	CHECK (mc_maclist_set_random_vendor (&mac, mac_is_anykind) == 0);
	CHECK (mac.byte[0] == 0x00 && mac.byte[1] == 0x11 && mac.byte[2] == 0x20);
	CHECK (entropy_calls == 1);
	set_samples (&sample, 1);
	mac = original;
	CHECK (mc_maclist_set_random_vendor (&mac, mac_is_wireless) == -1 && errno == ENOENT);
	CHECK (mc_maclist_set_random_vendor (&mac, mac_is_others) == 0);
	CHECK (mac.byte[0] == 0x00 && mac.byte[1] == 0x11 && mac.byte[2] == 0x20);
	/* The three group rows are visible for --list but never chosen. */
	CHECK (strstr (capture_print (NULL), "First group") != NULL);
	CHECK (strstr (capture_print (NULL), "Sixth group") != NULL);
	check_clean ();

	/* A usable row between group rows keeps its own index. */
	write_lists ("11 00 AA Group one\n00 11 22 Unicast one\n33 00 BB Group two\n"
	             "00 11 24 Unicast two\n55 00 CC Group three\n", "");
	CHECK (mc_maclist_init () == 0);
	sample = 1;
	set_samples (&sample, 1);
	mac = original;
	CHECK (mc_maclist_set_random_vendor (&mac, mac_is_anykind) == 0);
	CHECK (mac.byte[0] == 0x00 && mac.byte[1] == 0x11 && mac.byte[2] == 0x24);
	sample = 0;
	set_samples (&sample, 1);
	mac = original;
	CHECK (mc_maclist_set_random_vendor (&mac, mac_is_anykind) == 0);
	CHECK (mac.byte[0] == 0x00 && mac.byte[1] == 0x11 && mac.byte[2] == 0x22);
	check_clean ();
}

/* The shipped database is walked end to end: every draw must land on a real,
 * unicast row and keep the caller's suffix. SIZE_MAX - i is always at or
 * above the rejection threshold, so one draw is enough per row.
 */
static void
test_shipped_data_selection (void)
{
	mac_t mac = {{ 0xa2, 0xbb, 0xcc, 0xdd, 0xee, 0xff }};
	const mac_t original = mac;
	size_t samples[1], i, draws = 0;
	int type;

	check_clean ();
	reset_file_faults ();
	CHECK (mc_maclist_init () == 0);
	for (type = mac_is_anykind; type <= mac_is_others; type++) {
		for (i = 0; i < 512; i++) {
			samples[0] = SIZE_MAX - i;
			set_samples (samples, 1);
			mac = original;
			CHECK (mc_maclist_set_random_vendor (&mac, (mac_type_t)type) == 0);
			CHECK (entropy_calls == 1);
			CHECK ((mac.byte[0] & 1) == 0);
			CHECK (memcmp (mac.byte + 3, original.byte + 3, 3) == 0);
			CHECK (strcmp (CARD_NAME (&mac), "unknown") != 0);
			if (type == mac_is_wireless)
				CHECK (mc_maclist_is_wireless (&mac));
			draws++;
		}
	}
	CHECK (draws == 3 * 512);
	check_clean ();
}

int
main (void)
{
	test_mac_parsing ();
	test_mac_read_string_layout ();
	test_mac_string_round_trip ();
	test_dup ();
	test_entropy ();
	test_entropy_chunking ();
	test_mac_random_octets ();
	test_mac_random_coverage ();
	test_mac_random_failures ();
	test_random_bounded_rejection ();
	test_random_bounded_distribution ();
	test_kernel_entropy ();
	test_shipped_data ();
	test_shipped_data_selection ();
	test_vendor_selection ();
	test_multicast_vendor_filter ();
	test_vendor_records ();
	test_vendor_line_endings ();
	test_vendor_empty_lists ();
	test_vendor_missing_file ();
	test_vendor_duplicate_rows ();
	test_vendor_prefix_validation ();
	test_vendor_group_positions ();
	test_vendor_uniform_selection ();
	test_failures_and_reinitialization ();
	check_clean ();
	printf ("input-data: %lu checks passed\n", checks);
	return 0;
}
