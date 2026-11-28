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
		BAD("\n"), BAD("0\n"), BAD("00 11\n"), BAD("00 11 22\n"),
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

int
main (void)
{
	test_mac_parsing ();
	test_dup ();
	test_entropy ();
	test_shipped_data ();
	test_vendor_selection ();
	test_multicast_vendor_filter ();
	test_vendor_records ();
	test_failures_and_reinitialization ();
	check_clean ();
	printf ("input-data: %lu checks passed\n", checks);
	return 0;
}
