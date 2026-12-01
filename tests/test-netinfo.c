/* Unprivileged netinfo regression tests. No real socket or ioctl is used. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <errno.h>
#include <ctype.h>
#include <limits.h>
#include <net/if_arp.h>
#include <sys/ioctl.h>
#include <linux/ethtool.h>
#include <linux/sockios.h>

#include "../src/netinfo.h"

static int mock_socket (int domain, int type, int protocol);
static int mock_ioctl (int fd, unsigned long request, ...);
static int mock_close (int fd);
static void *mock_malloc (size_t size);
static void mock_free (void *ptr);

/* Replace dependencies only inside the production source under test. */
#define socket mock_socket
#define ioctl mock_ioctl
#define close mock_close
#define malloc mock_malloc
#define free mock_free
#include "../src/netinfo.c"
#undef socket
#undef ioctl
#undef close
#undef malloc
#undef free

static unsigned int checks;
static unsigned int cases;

#define CHECK(condition) do { \
	checks++; \
	if (!(condition)) { \
		fprintf (stdout, "%s:%d: check failed: %s\n", \
		         __FILE__, __LINE__, #condition); \
		fflush (stdout); \
		exit (EXIT_FAILURE); \
	} \
} while (0)

enum set_behavior { APPLY_ADDRESS, IGNORE_ADDRESS, ALTER_ADDRESS };

struct mock_interface {
	const char *name;
	int fd;
	int open;
	unsigned short link_type;
	int index;
	int index_error;
	unsigned int index_calls;
	unsigned char current[IFHWADDRLEN];
	unsigned char permanent[IFHWADDRLEN];
	unsigned char altered[IFHWADDRLEN];
	unsigned int permanent_size;
	int get_error;
	int set_error;
	int permanent_error;
	enum set_behavior behavior;
	unsigned int get_calls;
	unsigned int set_calls;
	unsigned int permanent_calls;
	mac_t requested;
};

static struct mock_interface interfaces[4];
static unsigned int interface_count;
static unsigned int next_socket;
static unsigned int socket_calls;
static unsigned int close_calls;
static unsigned int allocation_calls;
static unsigned int fail_allocation;
static unsigned int live_allocations;
static void *allocations[16];
static int socket_error;
static int cleanup_error;

static const unsigned char initial_mac[IFHWADDRLEN] = {
	0x00, 0x11, 0x80, 0xaa, 0xfe, 0xff
};
static const mac_t desired_mac = {{0x02, 0x22, 0x33, 0x44, 0x55, 0x66}};
static const unsigned char altered_mac[IFHWADDRLEN] = {
	0x06, 0x77, 0x88, 0x99, 0xaa, 0xbb
};

static void
check_clean (void)
{
	unsigned int i;

	CHECK (live_allocations == 0);
	for (i = 0; i < interface_count; i++) {
		CHECK (!interfaces[i].open);
	}
}

static void
reset_mocks (void)
{
	check_clean ();
	memset (interfaces, 0, sizeof(interfaces));
	memset (allocations, 0, sizeof(allocations));
	interface_count = 0;
	next_socket = 0;
	socket_calls = 0;
	close_calls = 0;
	allocation_calls = 0;
	fail_allocation = 0;
	socket_error = 0;
	cleanup_error = 0;
}

static struct mock_interface *
add_interface (const char *name, unsigned short link_type)
{
	struct mock_interface *iface;

	CHECK (interface_count < sizeof(interfaces) / sizeof(interfaces[0]));
	iface = &interfaces[interface_count];
	iface->name = name;
	iface->fd = 1000 + interface_count;
	iface->index = 100 + (int) interface_count;
	interface_count++;
	iface->link_type = link_type;
	memcpy (iface->current, initial_mac, IFHWADDRLEN);
	memcpy (iface->permanent, initial_mac, IFHWADDRLEN);
	memcpy (iface->altered, altered_mac, IFHWADDRLEN);
	iface->permanent_size = IFHWADDRLEN;
	return iface;
}

static struct mock_interface *
find_interface (int fd)
{
	unsigned int i;

	for (i = 0; i < interface_count; i++) {
		if (interfaces[i].fd == fd) {
			CHECK (interfaces[i].open);
			return &interfaces[i];
		}
	}
	CHECK (0 && "unknown mock socket");
	return NULL;
}

static int
mock_socket (int domain, int type, int protocol)
{
	struct mock_interface *iface;

	socket_calls++;
	CHECK (domain == AF_INET);
	CHECK (type == SOCK_DGRAM);
	CHECK (protocol == 0);
	if (socket_error != 0) {
		errno = socket_error;
		return -1;
	}
	CHECK (next_socket < interface_count);
	iface = &interfaces[next_socket++];
	CHECK (!iface->open);
	iface->open = 1;
	return iface->fd;
}

static int
mock_close (int fd)
{
	struct mock_interface *iface = find_interface (fd);

	close_calls++;
	iface->open = 0;
	if (cleanup_error != 0) {
		errno = cleanup_error;
		return -1;
	}
	return 0;
}

static void *
mock_malloc (size_t size)
{
	unsigned int i;
	void *ptr;

	allocation_calls++;
	if (allocation_calls == fail_allocation) {
		errno = ENOMEM;
		return NULL;
	}
	ptr = malloc (size);
	CHECK (ptr != NULL);
	/* Poison allocations so request initialization is independently checked. */
	memset (ptr, 0xa5, size);
	for (i = 0; i < sizeof(allocations) / sizeof(allocations[0]); i++) {
		if (allocations[i] == NULL) {
			allocations[i] = ptr;
			live_allocations++;
			return ptr;
		}
	}
	CHECK (0 && "allocation tracker is full");
	return NULL;
}

static void
mock_free (void *ptr)
{
	unsigned int i;

	if (ptr == NULL) {
		return;
	}
	for (i = 0; i < sizeof(allocations) / sizeof(allocations[0]); i++) {
		if (allocations[i] == ptr) {
			allocations[i] = NULL;
			live_allocations--;
			free (ptr);
			if (cleanup_error != 0) {
				errno = cleanup_error;
			}
			return;
		}
	}
	CHECK (0 && "free of an unknown or already freed allocation");
}

static int
mock_ioctl (int fd, unsigned long request, ...)
{
	struct mock_interface *iface = find_interface (fd);
	struct ifreq *req;
	struct ifreq expected;
	struct ethtool_perm_addr *epa;
	va_list args;
	unsigned int i;

	va_start (args, request);
	req = va_arg (args, struct ifreq *);
	va_end (args);
	CHECK (req != NULL);
	CHECK (strcmp(req->ifr_name, iface->name) == 0);
	memset (&expected, 0, sizeof(expected));
	memcpy (expected.ifr_name, iface->name, strlen(iface->name) + 1);

	switch (request) {
	case SIOCGIFINDEX:
		iface->index_calls++;
		CHECK (memcmp(req, &expected, sizeof(expected)) == 0);
		if (iface->index_error) { errno = iface->index_error; return -1; }
		req->ifr_ifindex = iface->index;
		return 0;
	case SIOCGIFHWADDR:
		iface->get_calls++;
		CHECK (memcmp(req, &expected, sizeof(expected)) == 0);
		if (iface->get_error != 0) {
			errno = iface->get_error;
			return -1;
		}
		req->ifr_hwaddr.sa_family = iface->link_type;
		memcpy (req->ifr_hwaddr.sa_data, iface->current, IFHWADDRLEN);
		return 0;
	case SIOCSIFHWADDR:
		iface->set_calls++;
		expected.ifr_hwaddr.sa_family = ARPHRD_ETHER;
		memcpy (expected.ifr_hwaddr.sa_data, req->ifr_hwaddr.sa_data,
		        IFHWADDRLEN);
		CHECK (memcmp(req, &expected, sizeof(expected)) == 0);
		memcpy (iface->requested.byte, req->ifr_hwaddr.sa_data, IFHWADDRLEN);
		if (iface->set_error != 0) {
			errno = iface->set_error;
			return -1;
		}
		if (iface->behavior == APPLY_ADDRESS) {
			memcpy (iface->current, iface->requested.byte, IFHWADDRLEN);
		} else if (iface->behavior == ALTER_ADDRESS) {
			memcpy (iface->current, iface->altered, IFHWADDRLEN);
		}
		/* An ioctl may also modify its request buffer. */
		memset (&req->ifr_hwaddr, 0x5a, sizeof(req->ifr_hwaddr));
		return 0;
	case SIOCETHTOOL:
		iface->permanent_calls++;
		epa = (struct ethtool_perm_addr *) req->ifr_data;
		expected.ifr_data = req->ifr_data;
		CHECK (memcmp(req, &expected, sizeof(expected)) == 0);
		CHECK (epa != NULL);
		CHECK (epa->cmd == ETHTOOL_GPERMADDR);
		CHECK (epa->size == IFHWADDRLEN);
		for (i = 0; i < IFHWADDRLEN; i++) {
			CHECK (epa->data[i] == 0);
		}
		/* Even partial output from an unsuccessful ioctl must be discarded. */
		memcpy (epa->data, iface->permanent, IFHWADDRLEN);
		epa->size = iface->permanent_size;
		if (iface->permanent_error != 0) {
			errno = iface->permanent_error;
			return -1;
		}
		return 0;
	default:
		CHECK (0 && "unexpected ioctl: tests must never change interface flags");
		return -1;
	}
}

struct diagnostic_capture {
	FILE *file;
	int saved_stderr;
};

static struct diagnostic_capture
capture_start (void)
{
	struct diagnostic_capture capture;

	fflush (stderr);
	capture.file = tmpfile ();
	CHECK (capture.file != NULL);
	capture.saved_stderr = dup (STDERR_FILENO);
	CHECK (capture.saved_stderr >= 0);
	CHECK (dup2(fileno(capture.file), STDERR_FILENO) >= 0);
	return capture;
}

static void
capture_read (struct diagnostic_capture capture, char *buffer, size_t size)
{
	size_t got;

	fflush (stderr);
	CHECK (dup2(capture.saved_stderr, STDERR_FILENO) >= 0);
	CHECK (close(capture.saved_stderr) == 0);
	CHECK (fseek(capture.file, 0, SEEK_SET) == 0);
	got = fread (buffer, 1, size - 1, capture.file);
	buffer[got] = '\0';
	CHECK (!ferror(capture.file));
	CHECK (fclose(capture.file) == 0);
}

static void
capture_check (struct diagnostic_capture capture, const char *expected)
{
	char buffer[2048];

	capture_read (capture, buffer, sizeof(buffer));
	CHECK (strstr(buffer, expected) != NULL);
	CHECK (strstr(buffer, "usb0") != NULL);
}

/* Consume one capture and assert each expected fragment appears in it.
 * Each capture can only be read once, so a check must list every fragment.
 */
static void
capture_contains (struct diagnostic_capture capture, ...)
{
	char buffer[2048];
	va_list args;
	const char *expected;

	capture_read (capture, buffer, sizeof(buffer));
	va_start (args, capture);
	while ((expected = va_arg (args, const char *)) != NULL) {
		CHECK (strstr(buffer, expected) != NULL);
	}
	va_end (args);
}

static void
test_invalid_names (void)
{
	const char *invalid[] = {NULL, "", ".", "..", "eth/0", "eth:0",
	                         "eth 0", "eth\t0", "eth\n0"};
	char too_long[IFNAMSIZ + 64];
	unsigned int i;

	reset_mocks ();
	for (i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
		CHECK (mc_net_info_new(invalid[i]) == NULL);
		CHECK (errno == EINVAL);
	}
	memset (too_long, 'x', sizeof(too_long));
	too_long[sizeof(too_long) - 1] = '\0';
	CHECK (mc_net_info_new(too_long) == NULL);
	CHECK (errno == ENAMETOOLONG);
	too_long[IFNAMSIZ] = '\0';
	CHECK (mc_net_info_new(too_long) == NULL);
	CHECK (errno == ENAMETOOLONG);
	CHECK (allocation_calls == 0);
	CHECK (socket_calls == 0);
	cases++;
}

static void
test_interface_index_lookup (void)
{
	static const int errors[] = {ENODEV, EACCES, EINTR, EIO};
	struct mock_interface *iface;
	size_t i;

	reset_mocks ();
	iface = add_interface ("usb0", ARPHRD_ETHER);
	iface->index = 42;
	CHECK (mc_net_info_get_index ("usb0") == 42);
	CHECK (iface->index_calls == 1 && iface->get_calls == 0 && iface->set_calls == 0);
	CHECK (allocation_calls == 0 && socket_calls == 1 && close_calls == 1);
	check_clean ();
	for (i = 0; i < sizeof errors / sizeof *errors; i++) {
		reset_mocks ();
		iface = add_interface ("usbAlias", ARPHRD_ETHER);
		iface->index_error = errors[i];
		cleanup_error = EBADF;
		CHECK (mc_net_info_get_index ("usbAlias") == -1 && errno == errors[i]);
		CHECK (socket_calls == 1 && close_calls == 1 && allocation_calls == 0);
		check_clean ();
	}
	for (i = 0; i < 2; i++) {
		reset_mocks ();
		iface = add_interface ("usb0", ARPHRD_ETHER);
		iface->index = i ? -1 : 0;
		CHECK (mc_net_info_get_index ("usb0") == -1 && errno == ENODEV);
		CHECK (close_calls == 1);
		check_clean ();
	}
	reset_mocks ();
	CHECK (mc_net_info_get_index (NULL) == -1 && errno == EINVAL);
	CHECK (mc_net_info_get_index ("name-is-far-too-long") == -1 && errno == ENAMETOOLONG);
	CHECK (socket_calls == 0);
	socket_error = EAFNOSUPPORT;
	CHECK (mc_net_info_get_index ("usb0") == -1 && errno == EAFNOSUPPORT);
	CHECK (socket_calls == 1 && close_calls == 0);
	check_clean ();
	cases++;
}

static void
test_index_diagnostics (void)
{
	const struct {
		int error;
		const char *diagnostic;
		const char *advice;
	} failures[] = {
		{EACCES, "permission denied", "run as root"},
		{EPERM, "permission denied", "run as root"},
		{ENODEV, "no such network interface", "'ip link'"},
		{ENXIO, "no such network interface", "'ip link'"},
		{EOPNOTSUPP, "operation not supported by the interface or driver",
		 "does not support this MAC address operation"},
		{EBUSY, "interface or driver is busy", "deactivate the interface"},
		{EINTR, "interrupted by a signal", "retry the operation"},
		{EIO, "Input/output error", NULL}
	};
	const char *invalid[] = {NULL, "", ".", "..", "eth/0", "eth:0", "eth 0"};
	const char *control[] = {"eth\n0", "eth\t0"};
	char too_long[IFNAMSIZ + 64];
	struct diagnostic_capture capture;
	struct mock_interface *iface;
	unsigned int i;

	/* Identity lookups report the interface, the errno and the action. */
	for (i = 0; i < sizeof(failures) / sizeof(failures[0]); i++) {
		reset_mocks ();
		iface = add_interface ("usb0", ARPHRD_ETHER);
		iface->index_error = failures[i].error;
		capture = capture_start ();
		CHECK (mc_net_info_get_index ("usb0") == -1);
		CHECK (errno == failures[i].error);
		capture_contains (capture, "Could not read interface identity",
		                  "for usb0", failures[i].diagnostic,
		                  strerror (failures[i].error),
		                  failures[i].advice, NULL);
		check_clean ();
	}
	/* Descriptor exhaustion is reported with the option that controls it. */
	reset_mocks ();
	socket_error = EMFILE;
	capture = capture_start ();
	CHECK (mc_net_info_get_index ("usb0") == -1);
	CHECK (errno == EMFILE);
	capture_contains (capture, "Could not open identity lookup socket",
	                  "too many open file descriptors", "--jobs", NULL);
	check_clean ();
	/* Rejected names keep the errno classification they already had. */
	for (i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
		reset_mocks ();
		capture = capture_start ();
		CHECK (mc_net_info_get_index (invalid[i]) == -1);
		CHECK (errno == EINVAL);
		capture_contains (capture, "Invalid network interface name", NULL);
		check_clean ();
	}
	reset_mocks ();
	capture = capture_start ();
	CHECK (mc_net_info_get_index ("eth:0") == -1);
	capture_contains (capture, "eth:0", "contains no '/', ':' or space", NULL);
	check_clean ();
	/* Control bytes are escaped so a name cannot forge a log line. */
	for (i = 0; i < sizeof(control) / sizeof(control[0]); i++) {
		reset_mocks ();
		capture = capture_start ();
		CHECK (mc_net_info_get_index (control[i]) == -1);
		CHECK (errno == EINVAL);
		capture_contains (capture, "Invalid network interface name", "eth\\x", NULL);
		check_clean ();
	}
	reset_mocks ();
	memset (too_long, 'x', sizeof(too_long));
	too_long[sizeof(too_long) - 1] = '\0';
	capture = capture_start ();
	CHECK (mc_net_info_get_index (too_long) == -1);
	CHECK (errno == ENAMETOOLONG);
	capture_contains (capture, "Interface name is too long", "ip link", NULL);
	check_clean ();
	/* A non-positive ifindex is a driver/kernel anomaly, not a name error. */
	for (i = 0; i < 2; i++) {
		reset_mocks ();
		iface = add_interface ("usb0", ARPHRD_ETHER);
		iface->index = i ? -7 : 0;
		capture = capture_start ();
		CHECK (mc_net_info_get_index ("usb0") == -1);
		CHECK (errno == ENODEV);
		capture_contains (capture, "Invalid interface identity",
		                  "for usb0",
		                  iface->index == 0 ? "ifindex 0" : "ifindex -7", NULL);
		check_clean ();
	}
	cases++;
}

static void
test_link_type_diagnostics (void)
{
	const unsigned short types[] = {ARPHRD_LOOPBACK, ARPHRD_PPP,
	                                ARPHRD_INFINIBAND, ARPHRD_NONE,
	                                ARPHRD_IEEE80211_RADIOTAP};
	struct diagnostic_capture capture;
	struct mock_interface *iface;
	net_info_t *net;
	unsigned int i;

	for (i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
		reset_mocks ();
		add_interface ("usb0", types[i]);
		capture = capture_start ();
		CHECK (mc_net_info_new ("usb0") == NULL);
		CHECK (errno == EAFNOSUPPORT);
		capture_contains (capture, "Unsupported link type", "for usb0",
		                  "an Ethernet interface is required",
		                  "ARPHRD_ETHER", NULL);
		check_clean ();
	}
	/* The same helper guards reads that observe a foreign link type. */
	reset_mocks ();
	iface = add_interface ("usb0", ARPHRD_ETHER);
	net = mc_net_info_new ("usb0");
	CHECK (net != NULL);
	iface->link_type = ARPHRD_PPP;
	capture = capture_start ();
	CHECK (mc_net_info_get_mac (net) == NULL);
	CHECK (errno == EAFNOSUPPORT);
	capture_contains (capture, "Unsupported link type", "for usb0",
	                 "an Ethernet interface is required", NULL);
	iface->link_type = ARPHRD_ETHER;
	/* A change request rechecks the identity recorded at initialization. */
	net->dev.ifr_hwaddr.sa_family = ARPHRD_IEEE80211_RADIOTAP;
	capture = capture_start ();
	CHECK (mc_net_info_set_mac (net, &desired_mac) == -1);
	CHECK (errno == EAFNOSUPPORT);
	capture_contains (capture, "Unsupported link type", "for usb0", NULL);
	net->dev.ifr_hwaddr.sa_family = ARPHRD_ETHER;
	mc_net_info_free (net);
	check_clean ();
	cases++;
}

static void
test_driver_diagnostics (void)
{
	const struct {
		int error;
		const char *diagnostic;
		const char *advice;
	} failures[] = {
		{EPERM, "permission denied", "run as root"},
		{EACCES, "permission denied", "run as root"},
		{EBUSY, "interface or driver is busy", "deactivate the interface"},
		{EOPNOTSUPP, "operation not supported by the interface or driver",
		 "does not support this MAC address operation"},
#ifdef ERFKILL
		{ERFKILL, "the wireless radio is blocked (rfkill)", "unblock the radio"},
#endif
		{EINTR, "interrupted by a signal", "retry the operation"}
	};
	struct diagnostic_capture capture;
	struct mock_interface *iface;
	net_info_t *net;
	unsigned int i;

	/* A failed request names the driver limitation and the next step. */
	reset_mocks ();
	iface = add_interface ("usb0", ARPHRD_ETHER);
	net = mc_net_info_new ("usb0");
	CHECK (net != NULL);
	for (i = 0; i < sizeof(failures) / sizeof(failures[0]); i++) {
		iface->set_error = failures[i].error;
		capture = capture_start ();
		CHECK (mc_net_info_set_mac (net, &desired_mac) == -1);
		CHECK (errno == failures[i].error);
		capture_contains (capture, "Could not change MAC", "for usb0",
		                  failures[i].diagnostic,
		                  strerror (failures[i].error),
		                  failures[i].advice, NULL);
	}
	/* Reads report the same classification for their own failures. */
	iface->set_error = 0;
	iface->get_error = ENODEV;
	capture = capture_start ();
	CHECK (mc_net_info_get_mac (net) == NULL);
	CHECK (errno == ENODEV);
	capture_contains (capture, "Could not read current MAC",
	                  "no such network interface", "'ip link'", NULL);
	iface->get_error = 0;
	iface->permanent_error = EOPNOTSUPP;
	capture = capture_start ();
	CHECK (mc_net_info_get_permanent_mac (net) == NULL);
	CHECK (errno == EOPNOTSUPP);
	capture_contains (capture, "Could not read permanent MAC",
	                  "operation not supported by the interface or driver",
	                  "does not support this MAC address operation", NULL);
	iface->permanent_error = 0;
	mc_net_info_free (net);
	check_clean ();
	cases++;
}

static void
test_ethernet_names (void)
{
	const char *names[] = {"eth0", "wlan0", "enp1s0", "usb0", "rndis0",
	                       "bnep0", "enx001122334455", "abcdefghijklmno"};
	unsigned int i;
	net_info_t *net;
	mac_t *mac;

	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		reset_mocks ();
		add_interface (names[i], ARPHRD_ETHER);
		net = mc_net_info_new (names[i]);
		CHECK (net != NULL);
		CHECK (strcmp(net->dev.ifr_name, names[i]) == 0);
		mac = mc_net_info_get_mac (net);
		CHECK (mac != NULL);
		CHECK (memcmp(mac->byte, initial_mac, IFHWADDRLEN) == 0);
		mock_free (mac);
		CHECK (mc_net_info_set_mac(net, &desired_mac) == 0);
		mac = mc_net_info_get_mac (net);
		CHECK (mac != NULL);
		CHECK (memcmp(mac->byte, desired_mac.byte, IFHWADDRLEN) == 0);
		mock_free (mac);
		mc_net_info_free (net);
		CHECK (close_calls == 1);
		check_clean ();
	}
	cases++;
}

static void
test_initialization_failures (void)
{
	const int socket_errors[] = {EACCES, EMFILE, EAFNOSUPPORT};
	const int ioctl_errors[] = {ENODEV, ENXIO, EPERM, EACCES, EOPNOTSUPP, EIO};
	struct mock_interface *iface;
	unsigned int i;

	reset_mocks ();
	fail_allocation = 1;
	CHECK (mc_net_info_new("usb0") == NULL);
	CHECK (errno == ENOMEM);
	CHECK (socket_calls == 0);
	check_clean ();
	for (i = 0; i < sizeof(socket_errors) / sizeof(socket_errors[0]); i++) {
		reset_mocks ();
		socket_error = socket_errors[i];
		cleanup_error = EINTR;
		CHECK (mc_net_info_new("usb0") == NULL);
		CHECK (errno == socket_errors[i]);
		CHECK (socket_calls == 1);
		CHECK (close_calls == 0);
		check_clean ();
	}
	for (i = 0; i < sizeof(ioctl_errors) / sizeof(ioctl_errors[0]); i++) {
		reset_mocks ();
		iface = add_interface ("usb0", ARPHRD_ETHER);
		iface->get_error = ioctl_errors[i];
		cleanup_error = EINTR;
		CHECK (mc_net_info_new("usb0") == NULL);
		CHECK (errno == ioctl_errors[i]);
		CHECK (socket_calls == 1);
		CHECK (close_calls == 1);
		check_clean ();
	}
	cases++;
}

static void
test_unsupported_link_types (void)
{
	const unsigned short types[] = {ARPHRD_LOOPBACK, ARPHRD_PPP,
	                               ARPHRD_INFINIBAND, ARPHRD_NONE,
	                               ARPHRD_IEEE80211_RADIOTAP};
	unsigned int i;

	for (i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
		reset_mocks ();
		add_interface ("usb0", types[i]);
		cleanup_error = EINTR;
		CHECK (mc_net_info_new("usb0") == NULL);
		CHECK (errno == EAFNOSUPPORT);
		CHECK (close_calls == 1);
		check_clean ();
	}
	/* HCI controllers are not network interfaces; never invoke controller tools. */
	reset_mocks ();
	add_interface ("hci0", ARPHRD_ETHER)->get_error = ENODEV;
	CHECK (mc_net_info_new("hci0") == NULL);
	CHECK (errno == ENODEV);
	check_clean ();
	cases++;
}

static void
test_fresh_current_reads (void)
{
	struct mock_interface *iface;
	net_info_t *net;
	net_info_t before;
	mac_t *mac;

	reset_mocks ();
	iface = add_interface ("usb0", ARPHRD_ETHER);
	net = mc_net_info_new ("usb0");
	CHECK (net != NULL);
	memcpy (&before, net, sizeof(before));
	mac = mc_net_info_get_mac (net);
	CHECK (mac != NULL);
	CHECK (iface->get_calls == 2);
	CHECK (memcmp(mac->byte, initial_mac, IFHWADDRLEN) == 0);
	mock_free (mac);
	/* Simulate an external change after initialization, before any set. */
	memcpy (iface->current, altered_mac, IFHWADDRLEN);
	mac = mc_net_info_get_mac (net);
	CHECK (mac != NULL);
	CHECK (iface->get_calls == 3);
	CHECK (memcmp(mac->byte, altered_mac, IFHWADDRLEN) == 0);
	CHECK (memcmp(net, &before, sizeof(before)) == 0);
	mock_free (mac);
	mc_net_info_free (net);
	check_clean ();
	cases++;
}

static void
test_ignored_and_altered_sets (void)
{
	const enum set_behavior behaviors[] = {IGNORE_ADDRESS, ALTER_ADDRESS};
	struct mock_interface *iface;
	net_info_t *net;
	net_info_t before;
	mac_t *actual;
	unsigned int i;

	for (i = 0; i < sizeof(behaviors) / sizeof(behaviors[0]); i++) {
		reset_mocks ();
		iface = add_interface ("bnep0", ARPHRD_ETHER);
		iface->behavior = behaviors[i];
		net = mc_net_info_new ("bnep0");
		CHECK (net != NULL);
		memcpy (&before, net, sizeof(before));
		CHECK (mc_net_info_set_mac(net, &desired_mac) == 0);
		CHECK (iface->set_calls == 1);
		CHECK (memcmp(iface->requested.byte, desired_mac.byte, IFHWADDRLEN) == 0);
		CHECK (memcmp(net, &before, sizeof(before)) == 0);
		actual = mc_net_info_get_mac (net);
		CHECK (actual != NULL);
		CHECK (iface->get_calls == 2);
		CHECK (memcmp(actual->byte, iface->current, IFHWADDRLEN) == 0);
		CHECK (memcmp(actual->byte, desired_mac.byte, IFHWADDRLEN) != 0);
		mock_free (actual);
		mc_net_info_free (net);
		check_clean ();
	}
	cases++;
}

static void
test_failed_current_reads (void)
{
	struct mock_interface *iface;
	net_info_t *net;
	unsigned int allocated;
	mac_t *mac;

	reset_mocks ();
	iface = add_interface ("usb0", ARPHRD_ETHER);
	net = mc_net_info_new ("usb0");
	CHECK (net != NULL);
	CHECK (mc_net_info_set_mac(net, &desired_mac) == 0);
	allocated = allocation_calls;
	iface->get_error = EIO;
	CHECK (mc_net_info_get_mac(net) == NULL);
	CHECK (errno == EIO);
	CHECK (allocation_calls == allocated);
	iface->get_error = ENODEV;
	CHECK (mc_net_info_get_mac(net) == NULL);
	CHECK (errno == ENODEV);
	iface->get_error = 0;
	iface->link_type = ARPHRD_LOOPBACK;
	CHECK (mc_net_info_get_mac(net) == NULL);
	CHECK (errno == EAFNOSUPPORT);
	iface->link_type = ARPHRD_ETHER;
	fail_allocation = allocation_calls + 1;
	CHECK (mc_net_info_get_mac(net) == NULL);
	CHECK (errno == ENOMEM);
	CHECK (live_allocations == 1);
	fail_allocation = 0;
	mac = mc_net_info_get_mac (net);
	CHECK (mac != NULL);
	CHECK (memcmp(mac->byte, desired_mac.byte, IFHWADDRLEN) == 0);
	mock_free (mac);
	mc_net_info_free (net);
	check_clean ();
	cases++;
}

static void
test_set_errors_and_diagnostics (void)
{
	const struct {
		int error;
		const char *diagnostic;
	} errors[] = {
		{EPERM, "permission denied"},
		{EACCES, "permission denied"},
		{ENODEV, "no such network interface"},
		{ENXIO, "no such network interface"},
		{EOPNOTSUPP, "operation not supported by the interface or driver"},
		{ENOTTY, "operation not supported by the interface or driver"},
		{EBUSY, "interface or driver is busy"},
		{EINVAL, "Invalid argument"},
		{EINTR, "interrupted by a signal"},
#ifdef ERFKILL
		{ERFKILL, "the wireless radio is blocked (rfkill)"},
#endif
		{EIO, "Could not change MAC"}
	};
	struct mock_interface *iface;
	struct diagnostic_capture capture;
	net_info_t *net;
	net_info_t before;
	unsigned int i;

	reset_mocks ();
	iface = add_interface ("usb0", ARPHRD_ETHER);
	net = mc_net_info_new ("usb0");
	CHECK (net != NULL);
	memcpy (&before, net, sizeof(before));
	for (i = 0; i < sizeof(errors) / sizeof(errors[0]); i++) {
		iface->set_error = errors[i].error;
		capture = capture_start ();
		CHECK (mc_net_info_set_mac(net, &desired_mac) == -1);
		CHECK (errno == errors[i].error);
		capture_check (capture, errors[i].diagnostic);
		CHECK (memcmp(net, &before, sizeof(before)) == 0);
		CHECK (memcmp(iface->current, initial_mac, IFHWADDRLEN) == 0);
	}
	mc_net_info_free (net);
	check_clean ();
	cases++;
}

static void
test_valid_permanent_addresses (void)
{
	struct mock_interface *iface;
	net_info_t *net;
	net_info_t before;
	mac_t *mac;
	unsigned int i;
	const unsigned char first_bytes[] = {0x00, 0x02, 0xfc};

	reset_mocks ();
	iface = add_interface ("usb0", ARPHRD_ETHER);
	net = mc_net_info_new ("usb0");
	CHECK (net != NULL);
	memcpy (&before, net, sizeof(before));
	for (i = 0; i < sizeof(first_bytes) / sizeof(first_bytes[0]); i++) {
		iface->permanent[0] = first_bytes[i];
		mac = mc_net_info_get_permanent_mac (net);
		CHECK (mac != NULL);
		CHECK (memcmp(mac->byte, iface->permanent, IFHWADDRLEN) == 0);
		CHECK (memcmp(net, &before, sizeof(before)) == 0);
		mock_free (mac);
		CHECK (live_allocations == 1);
	}
	CHECK (iface->permanent_calls == 3);
	mc_net_info_free (net);
	check_clean ();
	cases++;
}

static void
test_failed_permanent_reads (void)
{
	const int errors[] = {EOPNOTSUPP, ENOTTY, ENODEV, EPERM, EACCES, EIO};
	struct mock_interface *iface;
	net_info_t *net;
	unsigned int i;

	reset_mocks ();
	iface = add_interface ("usb0", ARPHRD_ETHER);
	net = mc_net_info_new ("usb0");
	CHECK (net != NULL);
	cleanup_error = EINTR;
	for (i = 0; i < sizeof(errors) / sizeof(errors[0]); i++) {
		iface->permanent_error = errors[i];
		CHECK (mc_net_info_get_permanent_mac(net) == NULL);
		CHECK (errno == errors[i]);
		CHECK (live_allocations == 1);
	}
	mc_net_info_free (net);
	check_clean ();
	cases++;
}

static void
test_invalid_permanent_addresses (void)
{
	const unsigned int lengths[] = {0, 1, IFHWADDRLEN - 1,
	                                IFHWADDRLEN + 1, UINT_MAX};
	struct mock_interface *iface;
	net_info_t *net;
	unsigned int i;

	reset_mocks ();
	iface = add_interface ("usb0", ARPHRD_ETHER);
	net = mc_net_info_new ("usb0");
	CHECK (net != NULL);
	cleanup_error = EINTR;
	for (i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++) {
		iface->permanent_size = lengths[i];
		CHECK (mc_net_info_get_permanent_mac(net) == NULL);
		CHECK (errno == EADDRNOTAVAIL);
		CHECK (live_allocations == 1);
	}
	iface->permanent_size = IFHWADDRLEN;
	memset (iface->permanent, 0, IFHWADDRLEN);
	CHECK (mc_net_info_get_permanent_mac(net) == NULL);
	CHECK (errno == EADDRNOTAVAIL);
	memcpy (iface->permanent, initial_mac, IFHWADDRLEN);
	iface->permanent[0] = 0x01;
	CHECK (mc_net_info_get_permanent_mac(net) == NULL);
	CHECK (errno == EADDRNOTAVAIL);
	memset (iface->permanent, 0xff, IFHWADDRLEN);
	CHECK (mc_net_info_get_permanent_mac(net) == NULL);
	CHECK (errno == EADDRNOTAVAIL);
	CHECK (live_allocations == 1);
	mc_net_info_free (net);
	check_clean ();
	cases++;
}

static void
test_permanent_allocation_failures (void)
{
	struct mock_interface *iface;
	net_info_t *net;
	unsigned int allocated;
	mac_t *mac;

	reset_mocks ();
	iface = add_interface ("usb0", ARPHRD_ETHER);
	net = mc_net_info_new ("usb0");
	CHECK (net != NULL);
	cleanup_error = EINTR;
	fail_allocation = allocation_calls + 1;
	CHECK (mc_net_info_get_permanent_mac(net) == NULL);
	CHECK (errno == ENOMEM);
	CHECK (iface->permanent_calls == 0);
	CHECK (live_allocations == 1);
	allocated = allocation_calls;
	fail_allocation = allocated + 2;
	CHECK (mc_net_info_get_permanent_mac(net) == NULL);
	CHECK (errno == ENOMEM);
	CHECK (iface->permanent_calls == 1);
	CHECK (live_allocations == 1);
	fail_allocation = 0;
	mac = mc_net_info_get_permanent_mac (net);
	CHECK (mac != NULL);
	mock_free (mac);
	mc_net_info_free (net);
	check_clean ();
	cases++;
}

static void
test_independent_interfaces (void)
{
	struct mock_interface *usb;
	struct mock_interface *pan;
	net_info_t *usb_net;
	net_info_t *pan_net;
	mac_t *mac;

	reset_mocks ();
	usb = add_interface ("usb0", ARPHRD_ETHER);
	pan = add_interface ("bnep0", ARPHRD_ETHER);
	usb->behavior = IGNORE_ADDRESS;
	pan->behavior = ALTER_ADDRESS;
	pan->permanent[0] = 0x02;
	usb_net = mc_net_info_new ("usb0");
	pan_net = mc_net_info_new ("bnep0");
	CHECK (usb_net != NULL);
	CHECK (pan_net != NULL);
	CHECK (mc_net_info_set_mac(usb_net, &desired_mac) == 0);
	CHECK (mc_net_info_set_mac(pan_net, &desired_mac) == 0);
	mac = mc_net_info_get_mac (usb_net);
	CHECK (mac != NULL);
	CHECK (memcmp(mac->byte, initial_mac, IFHWADDRLEN) == 0);
	mock_free (mac);
	mac = mc_net_info_get_permanent_mac (pan_net);
	CHECK (mac != NULL);
	CHECK (memcmp(mac->byte, pan->permanent, IFHWADDRLEN) == 0);
	mock_free (mac);
	mac = mc_net_info_get_mac (pan_net);
	CHECK (mac != NULL);
	CHECK (memcmp(mac->byte, altered_mac, IFHWADDRLEN) == 0);
	mock_free (mac);
	usb->get_error = ENODEV;
	CHECK (mc_net_info_get_mac(usb_net) == NULL);
	CHECK (errno == ENODEV);
	mac = mc_net_info_get_mac (pan_net);
	CHECK (mac != NULL);
	CHECK (memcmp(mac->byte, altered_mac, IFHWADDRLEN) == 0);
	mock_free (mac);
	mc_net_info_free (usb_net);
	mc_net_info_free (pan_net);
	CHECK (close_calls == 2);
	check_clean ();
	cases++;
}

static void
test_null_arguments (void)
{
	net_info_t *net;

	reset_mocks ();
	CHECK (mc_net_info_get_mac(NULL) == NULL);
	CHECK (errno == EINVAL);
	CHECK (mc_net_info_get_permanent_mac(NULL) == NULL);
	CHECK (errno == EINVAL);
	CHECK (mc_net_info_set_mac(NULL, &desired_mac) == -1);
	CHECK (errno == EINVAL);
	mc_net_info_free (NULL);
	CHECK (close_calls == 0);
	add_interface ("usb0", ARPHRD_ETHER);
	net = mc_net_info_new ("usb0");
	CHECK (net != NULL);
	CHECK (mc_net_info_set_mac(net, NULL) == -1);
	CHECK (errno == EINVAL);
	mc_net_info_free (net);
	check_clean ();
	cases++;
}

int
main (void)
{
	test_invalid_names ();
	test_interface_index_lookup ();
	test_index_diagnostics ();
	test_ethernet_names ();
	test_initialization_failures ();
	test_unsupported_link_types ();
	test_link_type_diagnostics ();
	test_fresh_current_reads ();
	test_ignored_and_altered_sets ();
	test_failed_current_reads ();
	test_set_errors_and_diagnostics ();
	test_driver_diagnostics ();
	test_valid_permanent_addresses ();
	test_failed_permanent_reads ();
	test_invalid_permanent_addresses ();
	test_permanent_allocation_failures ();
	test_independent_interfaces ();
	test_null_arguments ();
	check_clean ();
	printf ("netinfo: %u test groups passed (%u checks)\n", cases, checks);
	return EXIT_SUCCESS;
}
