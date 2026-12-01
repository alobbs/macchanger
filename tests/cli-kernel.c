/* Unprivileged fake Linux network ioctls for end-to-end CLI regression tests.
 * GPL-2.0-or-later. No real socket or network ioctl is performed.
 */
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <netpacket/packet.h>
#include <linux/ethtool.h>
#include <linux/sockios.h>
#include <ifaddrs.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

struct fake_device { unsigned char current[6]; int initialized, did_set; };
static struct fake_device states[1024];
static struct fake_device *alias_state;

/* Aliases share state across forked workers just as Linux names for one
 * ifindex share the same kernel address. The optional fixture must not use
 * a per-process/per-fd copy that would hide concurrent alias writers.
 */
__attribute__((constructor)) static void init_alias_state (void)
{
	static const unsigned char initial[6] = {2, 0x11, 0x22, 0x33, 0x44, 0x55};
	if (!getenv ("MC_TEST_SHARED_ALIAS")) return;
	alias_state = mmap (NULL, sizeof *alias_state, PROT_READ | PROT_WRITE,
	                    MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (alias_state == MAP_FAILED) _exit (99);
	memcpy (alias_state->current, initial, sizeof initial);
	alias_state->initialized = 1;
}

static int fake_index (const char *name)
{
	const unsigned char *p = (const unsigned char *) name;
	unsigned long hash = 5381;
	if (!strcmp (name, "usb0") || !strcmp (name, "usbAlias")) return 42;
	for (; *p; p++) hash = (hash * 33) ^ *p;
	return (int) (hash & 0x3fffffffUL) + 8192;
}
static void process_event (pid_t child);

/* Linker wrappers inject faults only when explicitly requested by a test.
 * The real operations here create processes and temporary files, never a
 * network socket or a real network ioctl.
 */
FILE *__real_tmpfile (void);
FILE *__real_fopen (const char *path, const char *mode);
pid_t __real_fork (void);
pid_t __real_waitpid (pid_t pid, int *status, int options);
long __real_syscall (long number, ...);

long __wrap_syscall (long number, ...)
{
	va_list args;
	void *buffer;
	size_t length;
	unsigned int flags;
	const char *failure = getenv ("MC_TEST_ENTROPY_ERRNO");
	va_start (args, number);
	buffer = va_arg (args, void *);
	length = va_arg (args, size_t);
	flags = va_arg (args, unsigned int);
	va_end (args);
#ifdef SYS_getrandom
	if (number == SYS_getrandom) {
		if (failure) { errno = (int) strtol (failure, NULL, 10); return -1; }
		return __real_syscall (number, buffer, length, flags);
	}
#endif
	errno = ENOSYS;
	return -1;
}

static int fail_call (const char *setting, unsigned int call)
{
	const char *value = getenv (setting);
	return value && strtoul (value, NULL, 10) == call;
}

FILE *__wrap_fopen (const char *path, const char *mode)
{
	if (getenv ("MC_TEST_NO_VENDOR_DATA") &&
	    (strstr (path, "/OUI.list") || strstr (path, "/wireless.list"))) {
		errno = ENOENT;
		return NULL;
	}
	return __real_fopen (path, mode);
}

FILE *__wrap_tmpfile (void)
{
	static unsigned int calls;
	if (fail_call ("MC_TEST_TMPFILE_FAIL_CALL", ++calls)) {
		errno = EMFILE;
		return NULL;
	}
	return __real_tmpfile ();
}

pid_t __wrap_fork (void)
{
	static unsigned int calls;
	pid_t child;
	if (fail_call ("MC_TEST_FORK_FAIL_CALL", ++calls)) {
		errno = EAGAIN;
		return -1;
	}
	child = __real_fork ();
	if (child > 0) process_event (child);
	return child;
}

pid_t __wrap_waitpid (pid_t pid, int *status, int options)
{
	static unsigned int calls;
	const char *interrupts = getenv ("MC_TEST_WAIT_INTERRUPTS");
	calls++;
	if (interrupts && calls <= strtoul (interrupts, NULL, 10)) {
		errno = EINTR;
		return -1;
	}
	if (fail_call ("MC_TEST_WAIT_FAIL_CALL", calls)) {
		errno = EIO;
		return -1;
	}
	return __real_waitpid (pid, status, options);
}

static void event (const char *operation, const char *name)
{
	const char *path = getenv ("MC_TEST_EVENTS");
	char text[128];
	struct timespec ts;
	int fd, length;
	if (!path) return;
	clock_gettime (CLOCK_MONOTONIC, &ts);
	length = snprintf (text, sizeof text, "%s %s %ld %lld\n", operation, name,
		(long) getpid (), (long long) ts.tv_sec * 1000000000 + ts.tv_nsec);
	fd = open (path, O_WRONLY | O_CREAT | O_APPEND, 0600);
	if (fd < 0 || write (fd, text, (size_t) length) != length) _exit (99);
	close (fd);
}

static void process_event (pid_t child)
{
	const char *path = getenv ("MC_TEST_PROCESS_EVENTS");
	char text[64];
	int fd, length;
	if (!path) return;
	length = snprintf (text, sizeof text, "%ld\n", (long) child);
	fd = open (path, O_WRONLY | O_CREAT | O_APPEND, 0600);
	if (fd < 0 || write (fd, text, (size_t) length) != length) _exit (99);
	close (fd);
}

int __wrap_socket (int domain, int type, int protocol)
{
	int fd;
	(void) domain; (void) type; (void) protocol;
	fd = open ("/dev/null", O_RDONLY);
	if (fd >= 0 && fd < 1024) memset (&states[fd], 0, sizeof states[fd]);
	return fd;
}

int __wrap_ioctl (int fd, unsigned long operation, ...)
{
	struct ifreq *request;
	struct fake_device *state;
	const char *mode = getenv ("MC_TEST_MODE");
	va_list args;
	va_start (args, operation);
	request = va_arg (args, struct ifreq *);
	va_end (args);
	if (fd < 0 || fd >= 1024) { errno = EBADF; return -1; }
	state = alias_state && (!strcmp (request->ifr_name, "usb0") ||
	                       !strcmp (request->ifr_name, "usbAlias")) ? alias_state : &states[fd];
	if (!state->initialized) {
		const unsigned char initial[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
		memcpy (state->current, initial, 6);
		state->initialized = 1;
	}
	if (!strcmp (request->ifr_name, "missing0")) { errno = ENODEV; return -1; }
	if (operation == SIOCGIFINDEX) {
		if (!strcmp (request->ifr_name, "indexfail0")) { errno = EACCES; return -1; }
		request->ifr_ifindex = fake_index (request->ifr_name);
		return 0;
	}
	if (operation == SIOCGIFHWADDR) {
		if (state->did_set && mode && !strcmp (mode, "read-failure")) {
			errno = EIO; return -1;
		}
		request->ifr_hwaddr.sa_family = !strcmp (request->ifr_name, "lo") ? ARPHRD_LOOPBACK : ARPHRD_ETHER;
		memcpy (request->ifr_hwaddr.sa_data, state->current, 6);
		return 0;
	}
	if (operation == SIOCETHTOOL) {
		struct ethtool_perm_addr *permanent = (void *) request->ifr_data;
		const unsigned char address[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
		if (mode && !strcmp (mode, "no-permanent")) { errno = EOPNOTSUPP; return -1; }
		permanent->size = 6;
		memcpy (permanent->data, address, 6);
		return 0;
	}
	if (operation == SIOCSIFHWADDR) {
		const char *delay = getenv ("MC_TEST_DELAY_US");
		event ("start", request->ifr_name);
		if (!strcmp (request->ifr_name, "crash0")) {
			raise (SIGKILL);
			_exit (98);
		}
		if (delay) usleep ((useconds_t) strtoul (delay, NULL, 10));
		state->did_set = 1;
		if (!strcmp (request->ifr_name, "fail0")) {
			event ("end", request->ifr_name); errno = EBUSY; return -1;
		}
		if (!mode || strcmp (mode, "ignored")) memcpy (state->current, request->ifr_hwaddr.sa_data, 6);
		if (mode && !strcmp (mode, "altered")) state->current[5] ^= 1;
		event ("end", request->ifr_name);
		return 0;
	}
	errno = EINVAL;
	return -1;
}

int __wrap_getifaddrs (struct ifaddrs **result)
{
	static struct ifaddrs entries[4];
	static struct sockaddr_ll links[4];
	static char *names[] = {"usb0", "bnep0", "lo", "usb0"};
	int i;
	memset (entries, 0, sizeof entries);
	memset (links, 0, sizeof links);
	for (i = 0; i < 4; i++) {
		entries[i].ifa_name = names[i];
		entries[i].ifa_addr = (struct sockaddr *) &links[i];
		entries[i].ifa_next = i < 3 ? &entries[i + 1] : NULL;
		links[i].sll_family = AF_PACKET;
		links[i].sll_hatype = i == 2 ? ARPHRD_LOOPBACK : ARPHRD_ETHER;
		links[i].sll_halen = 6;
	}
	*result = entries;
	return 0;
}

void __wrap_freeifaddrs (struct ifaddrs *list) { (void) list; }
