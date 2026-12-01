/* -*- Mode: C; tab-width: 8; indent-tabs-mode: t; c-basic-offset: 8 -*- */

/* MAC Changer
 *
 * Authors:
 *      Alvaro Lopez Ortega <alvaro@alobbs.com>
 *
 * Copyright (C) 2002,2013 Alvaro Lopez Ortega
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA 02111-1307
 * USA
 */

#ifdef HAVE_CONFIG_H
# include <config.h>
#endif

#include <sys/types.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include <stdio.h>
#include <getopt.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#include <net/if_arp.h>
#if !defined(HAVE_CONFIG_H) || \
    (defined(HAVE_IFADDRS_H) && defined(HAVE_NETPACKET_PACKET_H) && \
     defined(HAVE_GETIFADDRS) && defined(HAVE_FREEIFADDRS))
# define MC_HAVE_INTERFACE_ENUMERATION 1
# include <ifaddrs.h>
# include <netpacket/packet.h>
#endif

#include "mac.h"
#include "maclist.h"
#include "netinfo.h"

#define EXIT_OK 0
#define EXIT_ERROR 1
#define MAX_JOBS 32
#define MAX_INTERFACES 256
#define RANDOM_ATTEMPTS 16

typedef enum {
	ACTION_SHOW, ACTION_SET, ACTION_RANDOM, ACTION_ENDING,
	ACTION_SAME_KIND, ACTION_ANY_KIND, ACTION_PERMANENT, ACTION_OUI
} action_t;

typedef struct {
	action_t action;
	int set_bia;
	mac_t fixed;
} options_t;

typedef struct {
	pid_t pid;
	const char *device;
	FILE *out;
	FILE *err;
} job_t;

static void
print_help (void)
{
	printf ("GNU MAC Changer\n"
		"Usage: macchanger [options] device [device ...]\n"
		"       macchanger [options] --all\n\n"
		"  -h,  --help                   Print this help\n"
		"  -V,  --version                Print version and exit\n"
		"  -s,  --show                   Print MAC addresses (default)\n"
		"  -e,  --ending                 Preserve the first three MAC bytes\n"
		"  -a,  --another                Random vendor of the same known kind\n"
		"  -A,  --another_any            Random vendor of any kind\n"
		"  -p,  --permanent              Restore the permanent hardware MAC\n"
		"  -r,  --random                 Set a random, locally administered MAC\n"
		"  -l,  --list[=keyword]         Print known vendors\n"
		"  -b,  --bia                    Use a globally administered MAC with -r\n"
		"  -m,  --mac=XX:XX:XX:XX:XX:XX  Set a specific MAC\n"
		"       --oui=XX:XX:XX           Randomize the suffix of this prefix\n"
		"       --all                    Select all Ethernet-type interfaces\n"
		"  -j,  --jobs=N                 Parallel interfaces, 1..32 (default 4)\n\n"
		"USB tethering and Bluetooth PAN use their Linux interface names.\n"
		"MAC changes require support from the interface's driver.\n\n"
		"Report bugs to https://github.com/alobbs/macchanger/issues\n");
}

/* Standard descriptors this process reserved and owns. They live for the
 * whole run so that later data or capture files cannot steal fd 0/2, and are
 * released only when the program exits. Ownership is recorded here instead of
 * being implicit in a standard descriptor number.
 */
static int reserved_standard_fds[2];

static void
release_standard_fds (void)
{
	size_t i;

	for (i = 0; i < sizeof reserved_standard_fds / sizeof reserved_standard_fds[0]; i++) {
		if (reserved_standard_fds[i] >= 0) {
			close (reserved_standard_fds[i]);
			reserved_standard_fds[i] = -1;
		}
	}
}

/* Occupy a missing standard descriptor with /dev/null. In particular a
 * missing fd 2 must not be reused by tmpfile and then closed after the
 * worker's stderr is redirected onto it. A missing stdout is an error before
 * any interface can be changed, rather than silently replacing its target.
 */
static int
reserve_standard_fd (int fd, int flags, size_t slot)
{
	int opened;

	do { opened = open ("/dev/null", flags); } while (opened < 0 && errno == EINTR);
	if (opened < 0) {
		perror ("[ERROR] Could not reserve a standard descriptor");
		return -1;
	}
	if (opened != fd) {
		/* Another owner claimed the number first. Leave it alone and fail
		 * before any interface can be changed. */
		close (opened);
		errno = EBUSY;
		perror ("[ERROR] Could not reserve a standard descriptor");
		return -1;
	}
	/* opened == fd: the descriptor now belongs to this process. */
	reserved_standard_fds[slot] = opened;
	return 0;
}

static int
prepare_standard_fds (void)
{
	const int optional[] = {STDIN_FILENO, STDERR_FILENO};
	int flags, fd, i;

	/* Release whatever this process reserves when it exits. */
	if (atexit (release_standard_fds) < 0) {
		perror ("[ERROR] Could not register standard descriptor cleanup");
		return -1;
	}
	do { flags = fcntl (STDOUT_FILENO, F_GETFD); } while (flags < 0 && errno == EINTR);
	if (flags < 0) {
		perror ("[ERROR] Standard output is unavailable");
		return -1;
	}
	for (i = 0; i < 2; i++) {
		fd = optional[i];
		do { flags = fcntl (fd, F_GETFD); } while (flags < 0 && errno == EINTR);
		if (flags >= 0) continue;
		if (errno != EBADF) {
			perror ("[ERROR] Could not inspect standard descriptor");
			return -1;
		}
		if (reserve_standard_fd (fd, fd == STDIN_FILENO ? O_RDONLY : O_WRONLY, (size_t) i) < 0)
			return -1;
	}
	return 0;
}

static int
usage_error (const char *message)
{
	fprintf (stderr, "[ERROR] %s\n"
		 "Usage: macchanger [options] device [device ...]\n"
		 "Try 'macchanger --help' for more options.\n", message);
	return EXIT_ERROR;
}

static void
print_mac (const char *label, const mac_t *mac)
{
	char string[18];
	mc_mac_into_string (mac, string);
	printf ("%s%s%s (%s)\n", label, string,
		mc_maclist_is_wireless (mac) ? " [wireless]" : "", CARD_NAME (mac));
}

static int
valid_address (const mac_t *mac)
{
	static const mac_t zero = {{0, 0, 0, 0, 0, 0}};
	return !(mac->byte[0] & 1) && !mc_mac_equal (mac, &zero);
}

static int
valid_device_name (const char *name)
{
	const unsigned char *p = (const unsigned char *) name;
	if (!*name || strlen (name) >= IFNAMSIZ || !strcmp (name, ".") || !strcmp (name, ".."))
		return 0;
	for (; *p; p++) {
		if (*p <= ' ' || *p == 127 || *p == '/' || *p == ':')
			return 0;
	}
	return 1;
}

#ifdef MC_HAVE_INTERFACE_ENUMERATION
static int
compare_names (const void *a, const void *b)
{
	return strcmp (*(char * const *) a, *(char * const *) b);
}
#endif

static int
find_interfaces (char **devices)
{
#ifndef MC_HAVE_INTERFACE_ENUMERATION
	(void) devices;
	fprintf (stderr, "[ERROR] --all is unavailable on this platform; specify interfaces explicitly.\n");
	return -1;
#else
	struct ifaddrs *list, *entry;
	int count = 0, i;
	if (getifaddrs (&list) < 0) {
		perror ("[ERROR] Could not enumerate network interfaces");
		return -1;
	}
	for (entry = list; entry; entry = entry->ifa_next) {
		struct sockaddr_ll *link;
		if (!entry->ifa_addr || entry->ifa_addr->sa_family != AF_PACKET)
			continue;
		link = (struct sockaddr_ll *) entry->ifa_addr;
		if (link->sll_hatype != ARPHRD_ETHER || link->sll_halen != 6)
			continue;
		if (!entry->ifa_name || !valid_device_name (entry->ifa_name))
			continue;
		for (i = 0; i < count; i++)
			if (!strcmp (devices[i], entry->ifa_name))
				break;
		if (i != count)
			continue;
		if (count == MAX_INTERFACES) {
			fprintf (stderr, "[ERROR] More than %d interfaces; select explicit batches.\n", MAX_INTERFACES);
			goto fail;
		}
		devices[count] = strdup (entry->ifa_name);
		if (!devices[count]) {
			perror ("[ERROR] Could not allocate interface name");
			goto fail;
		}
		count++;
	}
	freeifaddrs (list);
	qsort (devices, (size_t) count, sizeof (*devices), compare_names);
	if (!count) {
		fprintf (stderr, "[ERROR] No Ethernet-type network interfaces found.\n");
		return -1;
	}
	return count;
fail:
	for (i = 0; i < count; i++)
		free (devices[i]);
	freeifaddrs (list);
	return -1;
#endif
}

/* Different Linux names, including altnames, can denote one interface.
 * Resolve the entire batch before allowing its first write. Failed lookups
 * remain failed targets; never retry them later as potentially new aliases.
 */
static int
select_unique_interfaces (char **devices, int count, char **selected)
{
	int indices[MAX_INTERFACES];
	int i, j, index, selected_count = 0;
	for (i = 0; i < count; i++) {
		index = mc_net_info_get_index (devices[i]);
		if (index < 0) {
			int error = errno;
			fprintf (stderr, "[%s] Failed interface identity lookup: %s\n",
			         devices[i], strerror (error));
			continue;
		}
		for (j = 0; j < selected_count; j++) {
			if (indices[j] == index) {
				fprintf (stderr, "[ERROR] %s and %s identify the same interface (ifindex %d); refusing duplicate targets.\n",
				         selected[j], devices[i], index);
				return -1;
			}
		}
		indices[selected_count] = index;
		selected[selected_count++] = devices[i];
	}
	return selected_count;
}

static int
prepare_random_address (mac_t *target, const mac_t *current, const options_t *options)
{
	int attempt, result = -1;
	for (attempt = 0; attempt < RANDOM_ATTEMPTS; attempt++) {
		*target = *current;
		switch (options->action) {
		case ACTION_RANDOM:
			result = mc_mac_random (target, 6, options->set_bia);
			break;
		case ACTION_OUI:
			*target = options->fixed;
			result = mc_mac_random (target, 3, 1);
			break;
		case ACTION_ENDING:
			result = mc_mac_random (target, 3, 1);
			break;
		case ACTION_SAME_KIND:
		case ACTION_ANY_KIND:
			result = mc_maclist_set_random_vendor (target,
				options->action == ACTION_ANY_KIND ? mac_is_anykind :
				(mc_maclist_is_wireless (current) ? mac_is_wireless : mac_is_others));
			if (result == 0)
				result = mc_mac_random (target, 3, 1);
			break;
		default:
			errno = EINVAL;
			return -1;
		}
		if (result < 0) {
			if (errno == EAGAIN)
				fprintf (stderr, "[ERROR] Kernel RNG is not initialized; retry randomization after initialization.\n");
			else if (errno == ENOSYS)
				fprintf (stderr, "[ERROR] getrandom is unavailable; randomization requires supported Linux 3.17+ kernel headers and runtime.\n");
			else
				perror ("[ERROR] Could not generate a MAC address");
			return -1;
		}
		if (valid_address (target) && !mc_mac_equal (target, current))
			return 0;
	}
	fprintf (stderr, "[ERROR] Random source did not produce a different valid MAC address.\n");
	return -1;
}

static int
run_interface (const char *device, const options_t *options)
{
	net_info_t *net = NULL;
	mac_t *current = NULL, *permanent = NULL, *requested = NULL, *actual = NULL;
	int result = EXIT_ERROR;

	net = mc_net_info_new (device);
	if (!net)
		goto done;
	current = mc_net_info_get_mac (net);
	if (!current)
		goto done;
	permanent = mc_net_info_get_permanent_mac (net);
	print_mac ("Current MAC:   ", current);
	if (permanent)
		print_mac ("Permanent MAC: ", permanent);
	else
		printf ("Permanent MAC: unknown (not provided by driver)\n");

	if (options->action == ACTION_SHOW) {
		result = EXIT_OK;
		goto done;
	}
	if (options->action == ACTION_PERMANENT && !permanent) {
		fprintf (stderr, "[ERROR] Cannot restore an unavailable permanent MAC address on %s: "
		         "the driver does not report one.\n", device);
		goto done;
	}
	requested = mc_mac_dup (options->action == ACTION_PERMANENT ? permanent : current);
	if (!requested) {
		perror ("[ERROR] Could not allocate MAC address");
		goto done;
	}
	if (options->action == ACTION_SET)
		*requested = options->fixed;
	else if (options->action != ACTION_PERMANENT &&
		 prepare_random_address (requested, current, options) < 0)
		goto done;
	if (!valid_address (requested)) {
		fprintf (stderr, "[ERROR] Refusing an all-zero or multicast MAC address.\n");
		goto done;
	}
	if (mc_mac_equal (requested, current)) {
		print_mac ("New MAC:       ", current);
		printf ("The requested MAC is already set.\n");
		result = EXIT_OK;
		goto done;
	}
	if (mc_net_info_set_mac (net, requested) < 0)
		goto done;
	actual = mc_net_info_get_mac (net);
	if (!actual) {
		fprintf (stderr, "[ERROR] %s was set but could not be read back; "
		         "the change may not have been applied.\n", device);
		goto done;
	}
	print_mac ("New MAC:       ", actual);
	if (!mc_mac_equal (requested, actual)) {
		char wanted[18], applied[18];
		mc_mac_into_string (requested, wanted);
		mc_mac_into_string (actual, applied);
		fprintf (stderr, "[ERROR] Driver did not apply the requested MAC address on %s: "
		         "requested %s, read back %s.\n", device, wanted, applied);
		goto done;
	}
	result = EXIT_OK;
done:
	mc_mac_free (actual);
	mc_mac_free (requested);
	mc_mac_free (permanent);
	mc_mac_free (current);
	if (net)
		mc_net_info_free (net);
	return result;
}

static int
copy_output (FILE *source, FILE *destination, const char *device)
{
	char buffer[4096];
	size_t n;
	int heading = 0;
	if (fflush (source) == EOF || fseek (source, 0, SEEK_SET) < 0)
		return -1;
	while ((n = fread (buffer, 1, sizeof buffer, source)) > 0) {
		if (!heading) {
			if (fprintf (destination, "[%s]\n", device) < 0)
				return -1;
			heading = 1;
		}
		if (fwrite (buffer, 1, n, destination) != n)
			return -1;
	}
	return ferror (source) || fflush (destination) == EOF ? -1 : 0;
}

static volatile sig_atomic_t pool_signal;

static void
stop_pool (int number)
{
	if (!pool_signal) pool_signal = number;
}

/* Wait only for PIDs this pool created. A launcher can exec us while it
 * still owns other children; reaping those would corrupt our accounting.
 * Block notifications while scanning, then atomically wait for a change.
 */
static void
child_finished (int number)
{
	(void) number;
}

static pid_t
wait_owned_worker (job_t *jobs, int limit, int *status)
{
	sigset_t blocked, previous, waiting;
	pid_t pid = -1;
	int i, saved_errno;
	if (sigemptyset (&blocked) < 0 || sigaddset (&blocked, SIGCHLD) < 0 ||
	    sigaddset (&blocked, SIGINT) < 0 || sigaddset (&blocked, SIGTERM) < 0 ||
	    sigaddset (&blocked, SIGHUP) < 0 ||
	    sigprocmask (SIG_BLOCK, &blocked, &previous) < 0) return -1;
	waiting = previous;
	sigdelset (&waiting, SIGCHLD);
	sigdelset (&waiting, SIGINT);
	sigdelset (&waiting, SIGTERM);
	sigdelset (&waiting, SIGHUP);
	for (;;) {
		if (pool_signal) { pid = -1; errno = EINTR; break; }
		for (i = 0; i < limit; i++) {
			if (jobs[i].pid <= 0) continue;
			do { pid = waitpid (jobs[i].pid, status, WNOHANG); }
			while (pid < 0 && errno == EINTR && !pool_signal);
			if (pid != 0) goto done;
		}
		sigsuspend (&waiting);
	}
done:
	saved_errno = errno;
	sigprocmask (SIG_SETMASK, &previous, NULL);
	errno = saved_errno;
	return pid;
}

static void
close_job (job_t *job)
{
	if (job->out) fclose (job->out);
	if (job->err) fclose (job->err);
	memset (job, 0, sizeof (*job));
}

static int
finish_job (job_t *job, int status)
{
	int success = WIFEXITED (status) && WEXITSTATUS (status) == EXIT_OK;
	if (copy_output (job->out, stdout, job->device) < 0) success = 0;
	if (copy_output (job->err, stderr, job->device) < 0) success = 0;
	if (!success) fprintf (stderr, "[%s] Failed.\n", job->device);
	close_job (job);
	return success;
}

static int
run_many (char **devices, int count, int limit, const options_t *options, int rejected)
{
	static const int signals[] = {SIGINT, SIGTERM, SIGHUP};
	struct sigaction disposition, saved_handlers[3], saved_child;
	sigset_t terms, previous_mask;
	job_t jobs[MAX_JOBS] = {{0}};
	int next = 0, active = 0, succeeded = 0, status, i, handlers = 0, pool_error = 0;
	int signalled = 0;
	pid_t pid, parent_pid = getpid ();

	if (limit == 1) {
		for (i = 0; i < count; i++) {
			printf ("[%s]\n", devices[i]);
			fflush (stdout);
			if (run_interface (devices[i], options) == EXIT_OK)
				succeeded++;
			else
				fprintf (stderr, "[%s] Failed.\n", devices[i]);
		}
		goto summary;
	}

	/* A launcher may ignore SIGCHLD or set SA_NOCLDWAIT. Own our forked
	 * workers explicitly so waitpid can collect every result. */
	memset (&disposition, 0, sizeof disposition);
	disposition.sa_handler = child_finished;
	if (sigemptyset (&disposition.sa_mask) < 0 ||
	    sigemptyset (&terms) < 0 ||
	    sigaction (SIGCHLD, &disposition, &saved_child) < 0) {
		perror ("[ERROR] Could not configure interface worker lifecycle");
		return EXIT_ERROR;
	}
	pool_signal = 0;
	disposition.sa_handler = stop_pool;
	for (i = 0; i < 3; i++) {
		if (sigaddset (&terms, signals[i]) < 0 ||
		    sigaction (signals[i], &disposition, &saved_handlers[i]) < 0) {
			perror ("[ERROR] Could not configure interface cancellation");
			pool_error = 1;
			goto cleanup;
		}
		handlers++;
	}

	while ((next < count || active) && !pool_signal && !pool_error) {
		while (next < count && active < limit && !pool_signal) {
			job_t *job = NULL;
			for (i = 0; i < limit; i++)
				if (!jobs[i].pid) { job = &jobs[i]; break; }
			if (!job) { pool_error = 1; break; }
			job->device = devices[next];
			job->out = tmpfile ();
			job->err = tmpfile ();
			if (!job->out || !job->err) {
				fprintf (stderr, "[%s] Could not capture output: %s\n", job->device, strerror (errno));
				close_job (job);
				next++;
				continue;
			}
			fflush (NULL);
			/* Do not permit cancellation to race PID registration. */
			if (sigprocmask (SIG_BLOCK, &terms, &previous_mask) < 0) {
				perror ("[ERROR] Could not protect interface worker creation");
				close_job (job);
				pool_error = 1;
				break;
			}
			if (pool_signal) {
				close_job (job);
				sigprocmask (SIG_SETMASK, &previous_mask, NULL);
				break;
			}
			pid = fork ();
			if (pid == 0) {
				int code;
				struct sigaction child_default;
				memset (&child_default, 0, sizeof child_default);
				child_default.sa_handler = SIG_DFL;
				if (sigemptyset (&child_default.sa_mask) < 0) _exit (EXIT_ERROR);
				for (i = 0; i < 3; i++)
					if (sigaction (signals[i], &child_default, NULL) < 0) _exit (EXIT_ERROR);
				/* A killed supervisor (including SIGKILL or SIGPIPE) must
				 * not leave a privileged address-changing worker running.
				 * Check the parent again to cover death before prctl. */
				if (prctl (PR_SET_PDEATHSIG, (unsigned long) SIGKILL, 0UL, 0UL, 0UL) < 0 ||
				    getppid () != parent_pid) _exit (EXIT_ERROR);
				if (sigprocmask (SIG_SETMASK, &previous_mask, NULL) < 0) _exit (EXIT_ERROR);
				if (dup2 (fileno (job->out), STDOUT_FILENO) < 0 ||
				    dup2 (fileno (job->err), STDERR_FILENO) < 0) _exit (EXIT_ERROR);
				for (i = 0; i < limit; i++) {
					if (jobs[i].out) fclose (jobs[i].out);
					if (jobs[i].err) fclose (jobs[i].err);
				}
				code = run_interface (job->device, options);
				mc_maclist_free ();
				if (fflush (NULL) == EOF || ferror (stdout) || ferror (stderr)) code = EXIT_ERROR;
				_exit (code);
			}
			if (pid < 0) {
				fprintf (stderr, "[%s] Could not start worker: %s\n", job->device, strerror (errno));
				close_job (job);
			} else {
				job->pid = pid;
				active++;
			}
			next++;
			if (sigprocmask (SIG_SETMASK, &previous_mask, NULL) < 0) {
				perror ("[ERROR] Could not restore interface worker signal mask");
				pool_error = 1;
				break;
			}
		}
		if (pool_signal || pool_error) break;
		if (!active) continue;
		pid = wait_owned_worker (jobs, limit, &status);
		if (pid < 0) {
			if (!pool_signal) {
				perror ("[ERROR] Could not wait for interface worker");
				pool_error = 1;
			}
			break;
		}
		for (i = 0; i < limit; i++) if (jobs[i].pid == pid) break;
		if (i == limit) {
			fprintf (stderr, "[ERROR] Unexpected interface worker result.\n");
			pool_error = 1;
			break;
		}
		/* The PID was reaped; never keep it in the termination set. */
		jobs[i].pid = 0;
		active--;
		succeeded += finish_job (&jobs[i], status);
	}
cleanup:
	signalled = pool_signal;
	if (signalled)
		fprintf (stderr, "[ERROR] Interrupted by signal %d; stopping unfinished interface operations.\n", signalled);
	/* Stop every still-owned child before returning. These PIDs are not
	 * reused before waitpid reaps them. Changes already applied are not
	 * rolled back; no further work is scheduled after cancellation. */
	for (i = 0; i < limit; i++)
		if (jobs[i].pid > 0 && kill (jobs[i].pid, SIGKILL) < 0 && errno != ESRCH)
			perror ("[ERROR] Could not stop interface worker");
	for (i = 0; i < limit; i++) {
		job_t *job = &jobs[i];
		if (job->pid > 0) {
			do { pid = waitpid (job->pid, &status, 0); } while (pid < 0 && errno == EINTR);
			if (pid < 0 && errno != ECHILD) perror ("[ERROR] Could not reap interface worker");
			copy_output (job->out, stdout, job->device);
			copy_output (job->err, stderr, job->device);
			fprintf (stderr, "[%s] Cancelled or worker result unavailable.\n", job->device);
		}
		close_job (job);
	}
	for (i = next; i < count; i++)
		fprintf (stderr, "[%s] Not started because the interface batch stopped.\n", devices[i]);
	for (i = 0; i < handlers; i++) sigaction (signals[i], &saved_handlers[i], NULL);
	sigaction (SIGCHLD, &saved_child, NULL);
summary:
	printf ("Summary: %d succeeded, %d failed.\n", succeeded, count + rejected - succeeded);
	return signalled ? 128 + signalled : (pool_error || rejected || succeeded != count ? EXIT_ERROR : EXIT_OK);
}

int
main (int argc, char *argv[])
{
	enum { OPT_ALL = 256, OPT_OUI };
	static const struct option long_options[] = {
		{"help", no_argument, NULL, 'h'}, {"version", no_argument, NULL, 'V'},
		{"random", no_argument, NULL, 'r'}, {"ending", no_argument, NULL, 'e'},
		{"endding", no_argument, NULL, 'e'}, {"another", no_argument, NULL, 'a'},
		{"permanent", no_argument, NULL, 'p'}, {"show", no_argument, NULL, 's'},
		{"another_any", no_argument, NULL, 'A'}, {"bia", no_argument, NULL, 'b'},
		{"list", optional_argument, NULL, 'l'}, {"mac", required_argument, NULL, 'm'},
		{"jobs", required_argument, NULL, 'j'}, {"all", no_argument, NULL, OPT_ALL},
		{"oui", required_argument, NULL, OPT_OUI}, {NULL, 0, NULL, 0}
	};
	int random = 0, ending = 0, another = 0, any = 0, permanent = 0, show = 0;
	int list = 0, all = 0, jobs = 4, val, count, i, j, result;
	char *set_mac = NULL, *oui = NULL, *keyword = NULL, *devices[MAX_INTERFACES];
	char *selected[MAX_INTERFACES];
	int selected_count;
	options_t options = {ACTION_SHOW, 0, {{0}}};

	if (prepare_standard_fds () < 0) return EXIT_ERROR;
	while ((val = getopt_long (argc, argv, "VasAbrephl::m:j:", long_options, NULL)) != -1) {
		switch (val) {
		case 'h':
			print_help ();
			return fflush (stdout) == EOF || ferror (stdout) ? EXIT_ERROR : EXIT_OK;
		case 'V':
			printf ("GNU MAC Changer %s\nWritten by Alvaro Lopez Ortega <alvaro@gnu.org>\n"
				"Copyright (C) 2003,2013 Alvaro Lopez Ortega.\n"
				"This is free software; see the source for copying conditions.\n"
				"There is NO WARRANTY, to the extent permitted by law.\n", VERSION);
			return fflush (stdout) == EOF || ferror (stdout) ? EXIT_ERROR : EXIT_OK;
		case 'r': random = 1; break;
		case 'e': ending = 1; break;
		case 'a': another = 1; break;
		case 'A': any = 1; break;
		case 'p': permanent = 1; break;
		case 's': show = 1; break;
		case 'l': list = 1; keyword = optarg; break;
		case 'b': options.set_bia = 1; break;
		case 'm': set_mac = optarg; break;
		case OPT_OUI: oui = optarg; break;
		case OPT_ALL: all = 1; break;
		case 'j': {
			const unsigned char *p = (const unsigned char *) optarg;
			unsigned int n = 0;
			if (!*p) return usage_error ("--jobs requires a number from 1 to 32.");
			for (; *p; p++) {
				if (*p < '0' || *p > '9' || n > MAX_JOBS)
					return usage_error ("--jobs requires a number from 1 to 32.");
				n = n * 10 + (*p - '0');
			}
			if (!n || n > MAX_JOBS)
				return usage_error ("--jobs requires a number from 1 to 32.");
			jobs = (int) n;
			break;
		}
		default: return usage_error ("Invalid option or missing option argument.");
		}
	}
	if (random + ending + another + any + permanent + show + list + !!set_mac + !!oui > 1)
		return usage_error ("Choose one action: --show, --mac, --random, --ending, --another, -A, --permanent, --oui or --list.");
	if (options.set_bia && !random)
		fprintf (stderr, "[WARNING] Ignoring --bia, which only applies to --random.\n");
	if (set_mac) {
		if (mc_mac_read_string (&options.fixed, set_mac) < 0)
			return EXIT_ERROR;
		if (!valid_address (&options.fixed))
			return usage_error ("A MAC address must be a nonzero unicast address.");
		options.action = ACTION_SET;
	} else if (oui) {
		char full[18];
		if (strlen (oui) != 8)
			return usage_error ("--oui requires three hexadecimal bytes, XX:XX:XX.");
		snprintf (full, sizeof full, "%s:00:00:00", oui);
		if (mc_mac_read_string (&options.fixed, full) < 0 || (options.fixed.byte[0] & 1))
			return usage_error ("--oui requires a unicast prefix, XX:XX:XX.");
		options.action = ACTION_OUI;
	} else if (random) options.action = ACTION_RANDOM;
	else if (ending) options.action = ACTION_ENDING;
	else if (another) options.action = ACTION_SAME_KIND;
	else if (any) options.action = ACTION_ANY_KIND;
	else if (permanent) options.action = ACTION_PERMANENT;

	if (list) {
		/* A keyword is only accepted in the attached forms (-lkeyword or
		 * --list=keyword), exactly as --list itself accepts one. */
		if (all || optind != argc)
			return usage_error ("--list takes no interface name; attach a keyword with "
			                    "-lkeyword or --list=keyword, or use --list alone for every vendor.");
		if (mc_maclist_init () < 0)
			return EXIT_ERROR;
		mc_maclist_print (keyword);
		mc_maclist_free ();
		return fflush (stdout) == EOF || ferror (stdout) ? EXIT_ERROR : EXIT_OK;
	}
	if (all) {
		if (optind != argc)
			return usage_error ("Use either --all or explicit interface names.");
		count = find_interfaces (devices);
		if (count < 0)
			return EXIT_ERROR;
	} else {
		count = argc - optind;
		if (!count)
			return usage_error ("Specify an interface name, or use --all.");
		if (count > MAX_INTERFACES)
			return usage_error ("Select at most 256 interfaces per invocation.");
		for (i = 0; i < count; i++) {
			devices[i] = argv[optind + i];
			if (!valid_device_name (devices[i]))
				return usage_error ("Invalid interface name (must fit IFNAMSIZ and contain no spaces, controls, / or :)");
			for (j = 0; j < i; j++)
				if (!strcmp (devices[i], devices[j]))
					return usage_error ("Duplicate interface names would race; specify each interface once.");
		}
	}
	if (mc_maclist_init () < 0) {
		if (options.action == ACTION_SAME_KIND || options.action == ACTION_ANY_KIND) {
			result = EXIT_ERROR;
			goto done;
		}
		fprintf (stderr, "[WARNING] Vendor names are unavailable; continuing without the database.\n");
	}
	setvbuf (stdout, NULL, _IOLBF, 0);
	if (count == 1) {
		result = run_interface (devices[0], &options);
	} else {
		selected_count = select_unique_interfaces (devices, count, selected);
		if (selected_count < 0) {
			result = EXIT_ERROR;
		} else {
			result = run_many (selected, selected_count, jobs, &options, count - selected_count);
		}
	}
	mc_maclist_free ();
	if (fflush (stdout) == EOF || ferror (stdout))
		result = EXIT_ERROR;
done:
	if (all)
		for (i = 0; i < count; i++) free (devices[i]);
	return result;
}
