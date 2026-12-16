/* leasewatch - watch dnsmasq's DHCP lease file for changes
 * usage: leasewatch [-f | -d] [-n seconds] [-l leasefile] [-s statefile]
 *   no mode  list active leases once
 *   -f       watch in the foreground and print events to stdout
 *   -d       run as a service: log to syslog and write the state file
 */
#define _POSIX_C_SOURCE 200809L
#define DEFAULT_LEASE_FILE "/tmp/dhcp.leases"
#define DEFAULT_STATE_FILE "/var/run/leasewatch.state"
#define DEFAULT_INTERVAL 5
#define MAX_LEASES 512

#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

enum run_mode { MODE_ONCE, MODE_FOREGROUND, MODE_DAEMON };

struct lease {
	char ip[16];
	char mac[18];
	char hostname[64];
	long long expires; /* unix time, 0 means never */
};

struct lease_set {
	struct lease items[MAX_LEASES];
	size_t count;
};

static enum run_mode mode = MODE_ONCE;
static volatile sig_atomic_t stop = 0;

/* print to stderr in the terminal modes, otherwise send to syslog */
static void log_msg(int prio, const char *fmt, ...)
{
	char msg[512];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	if (mode == MODE_DAEMON) {
		syslog(prio, "%s", msg);
	} else {
		fprintf(stderr, "leasewatch: %s\n", msg);
		fflush(stderr);
	}
}

static const struct lease *find_lease(const struct lease_set *set, const char *ip)
{
	for (size_t i = 0; i < set->count; i++)
		if (strcmp(set->items[i].ip, ip) == 0)
			return &set->items[i];
	return NULL;
}

static int cmp_lease(const void *a, const void *b)
{
	const struct lease *la = a, *lb = b;

	return strcmp(la->ip, lb->ip);
}

/* dnsmasq format: <expiry> <mac> <ip> <hostname> [<clientid>] */
static int parse_lease_line(char *line, struct lease *out)
{
	struct in_addr addr;
	int n = sscanf(line, "%lld %17s %15s %63s", &out->expires, out->mac, out->ip,
		       out->hostname);

	if (n != 4 || out->expires < 0 || inet_pton(AF_INET, out->ip, &addr) != 1)
		return -1;
	return 0;
}

/* read active leases; a missing file is not an error and leaves the set empty */
static int read_leases(const char *path, long long now, struct lease_set *out, int *exists)
{
	memset(out, 0, sizeof(*out));
	*exists = 0;

	FILE *f = fopen(path, "r");
	if (!f)
		return errno == ENOENT ? 0 : -1;
	*exists = 1;

	char line[1024];
	while (fgets(line, sizeof(line), f)) {
		struct lease lease;

		if (parse_lease_line(line, &lease) != 0)
			continue;
		if (lease.expires != 0 && lease.expires <= now)
			continue;

		size_t i = 0;
		while (i < out->count && strcmp(out->items[i].ip, lease.ip) != 0)
			i++;
		if (i < out->count)
			continue;
		if (out->count == MAX_LEASES) {
			fclose(f);
			errno = ENOSPC;
			return -1;
		}
		out->items[out->count++] = lease;
	}

	if (ferror(f)) {
		int saved = errno;
		fclose(f);
		errno = saved;
		return -1;
	}
	fclose(f);
	qsort(out->items, out->count, sizeof(*out->items), cmp_lease);
	return 0;
}

static void emit_event(const char *event, const struct lease *lease)
{
	if (mode == MODE_FOREGROUND) {
		printf("%s ip=%s mac=%s host=%s expires=%lld\n", event, lease->ip, lease->mac,
		       lease->hostname, lease->expires);
		fflush(stdout);
	} else {
		syslog(LOG_INFO, "lease %s: ip=%s mac=%s host=%s expires=%lld", event, lease->ip,
		       lease->mac, lease->hostname, lease->expires);
	}
}

/* compare the active leases from two polls and log what changed */
static void report_changes(const struct lease_set *prev, const struct lease_set *cur, long long now)
{
	for (size_t i = 0; i < prev->count; i++) {
		const struct lease *old = &prev->items[i];
		const struct lease *same = find_lease(cur, old->ip);

		if (same && strcmp(same->mac, old->mac) == 0 &&
		    strcmp(same->hostname, old->hostname) == 0)
			continue;
		if (old->expires != 0 && old->expires <= now)
			emit_event("expire", old);
		else
			emit_event("remove", old);
	}
	for (size_t i = 0; i < cur->count; i++) {
		const struct lease *new_lease = &cur->items[i];
		const struct lease *old = find_lease(prev, new_lease->ip);

		if (!old || strcmp(old->mac, new_lease->mac) != 0 ||
		    strcmp(old->hostname, new_lease->hostname) != 0)
			emit_event("add", new_lease);
		else if (old->expires != new_lease->expires)
			emit_event("renew", new_lease);
	}
}

static int write_state(const char *path, const struct lease_set *set, long long now)
{
	char tmp[PATH_MAX + 8];
	if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) {
		errno = ENAMETOOLONG;
		return -1;
	}

	FILE *f = fopen(tmp, "w");
	if (!f)
		return -1;
	int ok = fprintf(f,
			 "# leasewatch v1 updated=%lld active=%zu\nip\tmac\thostname\texpires\n",
			 now, set->count) > 0;
	for (size_t i = 0; ok && i < set->count; i++)
		ok = fprintf(f, "%s\t%s\t%s\t%lld\n", set->items[i].ip, set->items[i].mac,
			     set->items[i].hostname, set->items[i].expires) > 0;
	if (fclose(f) != 0)
		ok = 0;
	if (!ok || rename(tmp, path) != 0) {
		int saved = errno;
		unlink(tmp);
		errno = saved ? saved : EIO;
		return -1;
	}
	return 0;
}

static void print_leases(const struct lease_set *set)
{
	printf("%-15s %-17s %-24s %s\n", "IP", "MAC", "HOSTNAME", "EXPIRES");
	for (size_t i = 0; i < set->count; i++) {
		const struct lease *lease = &set->items[i];
		char expires[32];

		if (lease->expires == 0)
			snprintf(expires, sizeof(expires), "never");
		else
			snprintf(expires, sizeof(expires), "%lld", lease->expires);
		printf("%-15s %-17s %-24s %s\n", lease->ip, lease->mac, lease->hostname,
		       expires);
	}
}

static void handle_signal(int sig)
{
	(void)sig;
	stop = 1;
}

static int run_watch(int interval, const char *lease_file, const char *state_file)
{
	static struct lease_set first, second;
	struct lease_set *prev = &first, *cur = &second, *swap;
	struct sigaction sa;
	int exists = 0;
	long long now = (long long)time(NULL);

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = handle_signal;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);

	if (read_leases(lease_file, now, prev, &exists) != 0) {
		log_msg(LOG_ERR, "cannot read %s: %s", lease_file, strerror(errno));
		return 1;
	}
	if (!exists)
		log_msg(LOG_WARNING, "lease file %s not found, starting empty", lease_file);
	if (mode == MODE_DAEMON && write_state(state_file, prev, now) != 0)
		log_msg(LOG_ERR, "cannot write %s: %s", state_file, strerror(errno));
	log_msg(LOG_INFO, "watching %s every %d s (%zu active lease(s))", lease_file, interval,
		prev->count);

	while (!stop) {
		sleep((unsigned int)interval);
		if (stop)
			break;

		now = (long long)time(NULL);
		if (read_leases(lease_file, now, cur, &exists) != 0) {
			log_msg(LOG_ERR, "cannot read %s: %s", lease_file, strerror(errno));
			continue;
		}

		report_changes(prev, cur, now);
		swap = prev;
		prev = cur;
		cur = swap;

		if (mode == MODE_DAEMON && write_state(state_file, prev, now) != 0)
			log_msg(LOG_ERR, "cannot write %s: %s", state_file, strerror(errno));
	}

	if (mode == MODE_DAEMON) {
		if (unlink(state_file) != 0 && errno != ENOENT)
			log_msg(LOG_WARNING, "cannot remove %s: %s", state_file, strerror(errno));
	}
	log_msg(LOG_INFO, "stopping");
	return 0;
}

static int parse_positive_int(const char *str, int *out)
{
	char *end = NULL;
	long val;

	errno = 0;
	val = strtol(str, &end, 10);
	if (errno == ERANGE || end == str || *end != '\0' || val <= 0 || val > INT_MAX)
		return -1;
	*out = (int)val;
	return 0;
}

static void usage(FILE *out, const char *prog)
{
	fprintf(out,
		"usage: %s [-f | -d] [-n seconds] [-l leasefile] [-s statefile]\n"
		"  (no mode)  list active leases once\n"
		"  -f         watch in the foreground and print events to stdout\n"
		"  -d         run as a service: log to syslog and write statefile\n"
		"  -n         polling interval in seconds (default %d)\n"
		"  -l         lease file (default %s)\n"
		"  -s         state file for -d mode (default %s)\n",
		prog, DEFAULT_INTERVAL, DEFAULT_LEASE_FILE, DEFAULT_STATE_FILE);
}

int main(int argc, char **argv)
{
	const char *lease_file = DEFAULT_LEASE_FILE;
	const char *state_file = DEFAULT_STATE_FILE;
	int interval = DEFAULT_INTERVAL, opt;
	int want_daemon = 0, want_foreground = 0;

	while ((opt = getopt(argc, argv, "dfhn:l:s:")) != -1) {
		switch (opt) {
		case 'd':
			want_daemon = 1;
			break;
		case 'f':
			want_foreground = 1;
			break;
		case 'n':
			if (parse_positive_int(optarg, &interval) != 0) {
				fprintf(stderr, "%s: invalid interval '%s'\n", argv[0], optarg);
				return 1;
			}
			break;
		case 'l':
			lease_file = optarg;
			break;
		case 's':
			state_file = optarg;
			break;
		case 'h':
			usage(stdout, argv[0]);
			return 0;
		default:
			usage(stderr, argv[0]);
			return 1;
		}
	}

	if (optind < argc) {
		fprintf(stderr, "%s: unexpected argument '%s'\n", argv[0], argv[optind]);
		return 1;
	}
	if (want_daemon && want_foreground) {
		fprintf(stderr, "%s: -d and -f cannot be used together\n", argv[0]);
		return 1;
	}
	if (lease_file[0] == '\0' || state_file[0] == '\0') {
		fprintf(stderr, "%s: file paths cannot be empty\n", argv[0]);
		return 1;
	}

	mode = want_daemon ? MODE_DAEMON : want_foreground ? MODE_FOREGROUND : MODE_ONCE;

	if (mode == MODE_ONCE) {
		static struct lease_set set;
		long long now = (long long)time(NULL);
		int exists = 0;

		if (read_leases(lease_file, now, &set, &exists) != 0) {
			fprintf(stderr, "%s: cannot read %s: %s\n", argv[0], lease_file,
				strerror(errno));
			return 1;
		}
		if (!exists) {
			fprintf(stderr, "%s: %s: No such file or directory\n", argv[0],
				lease_file);
			return 1;
		}
		print_leases(&set);
		return 0;
	}

	if (mode == MODE_DAEMON)
		openlog("leasewatch", LOG_PID, LOG_DAEMON);
	int ret = run_watch(interval, lease_file, state_file);
	if (mode == MODE_DAEMON)
		closelog();
	return ret;
}
