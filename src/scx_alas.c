#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <scx/common.h>
#include "hist.h"
#include "scx_alas.h"
#include "scx_alas.bpf.skel.h"

#define NSEC_PER_USEC 1000ULL
#define NSEC_PER_MSEC 1000000ULL
#define USEC_PER_SEC  1000000ULL

/* Command-line overrides; unset (has_* false) keeps the BPF-side default. */
struct opts {
	bool has_slice, has_half_life, has_tmax, has_boost;
	u64 slice_us, half_life_us, tmax_us, boost_us;
	u64 stats_interval_ms;
	const char *csv_path;
	bool no_preempt;
	bool debug;
};

/* Cumulative counters read from the per-CPU maps, summed over CPUs. */
struct snapshot {
	__u64 hist[HIST_NR_BUCKETS];
	__u64 stats[ALAS_NR_STATS];
};

static volatile sig_atomic_t exit_req;

static void sigint_handler(int sig)
{
	exit_req = 1;
}

static int libbpf_print_fn(enum libbpf_print_level level, const char *fmt,
			   va_list args)
{
	if (level == LIBBPF_DEBUG)
		return 0;
	return vfprintf(stderr, fmt, args);
}

static void usage(FILE *f, const char *prog)
{
	fprintf(f,
		"Usage: %s [options]\n"
		"\n"
		"  -s, --slice US           time slice (default 20000)\n"
		"  -l, --half-life US       score half-life h (default "
		"1000000)\n"
		"  -t, --tmax US            starvation bound T_max (default "
		"250000)\n"
		"  -b, --boost US           wakeup head start B (default "
		"20000)\n"
		"  -P, --no-preempt         never preempt a running task on "
		"wakeup\n"
		"  -i, --stats-interval MS  print latency stats every MS ms, 0 "
		"= off (default 1000)\n"
		"  -c, --csv FILE           also write the stats as CSV to "
		"FILE\n"
		"  -d, --debug              periodic bpf_printk from "
		"ops.running\n"
		"  -h, --help               show this help\n",
		prog);
}

/* Parse an integer within [min, max]. Exits on error. */
static u64 parse_num(const char *name, const char *arg, u64 min, u64 max,
		     const char *unit)
{
	unsigned long long v;
	char *end;

	errno = 0;
	v = strtoull(arg, &end, 10);
	if (errno || end == arg || *end || arg[0] == '-' || v < min ||
	    v > max) {
		fprintf(stderr,
			"scx_alas: invalid --%s '%s' (expected integer in "
			"[%llu, %llu] %s)\n",
			name, arg, (unsigned long long)min,
			(unsigned long long)max, unit);
		exit(1);
	}
	return v;
}

static u64 parse_us(const char *name, const char *arg, u64 min, u64 max)
{
	return parse_num(name, arg, min, max, "us");
}

static void parse_opts(int argc, char **argv, struct opts *o)
{
	static const struct option longopts[] = {
		{"slice", required_argument, NULL, 's'},
		{"half-life", required_argument, NULL, 'l'},
		{"tmax", required_argument, NULL, 't'},
		{"boost", required_argument, NULL, 'b'},
		{"no-preempt", no_argument, NULL, 'P'},
		{"stats-interval", required_argument, NULL, 'i'},
		{"csv", required_argument, NULL, 'c'},
		{"debug", no_argument, NULL, 'd'},
		{"help", no_argument, NULL, 'h'},
		{0},
	};
	int c;

	while ((c = getopt_long(argc, argv, "s:l:t:b:Pi:c:dh", longopts,
				NULL)) != -1) {
		switch (c) {
		case 's':
			o->slice_us =
				parse_us("slice", optarg, 1, 10 * USEC_PER_SEC);
			o->has_slice = true;
			break;
		case 'l':
			o->half_life_us = parse_us("half-life", optarg, 1000,
						   10 * USEC_PER_SEC);
			o->has_half_life = true;
			break;
		case 't':
			o->tmax_us =
				parse_us("tmax", optarg, 1, 10 * USEC_PER_SEC);
			o->has_tmax = true;
			break;
		case 'b':
			o->boost_us =
				parse_us("boost", optarg, 0, 10 * USEC_PER_SEC);
			o->has_boost = true;
			break;
		case 'P':
			o->no_preempt = true;
			break;
		case 'i':
			o->stats_interval_ms = parse_num(
				"stats-interval", optarg, 0, 3600000, "ms");
			break;
		case 'c':
			o->csv_path = optarg;
			break;
		case 'd':
			o->debug = true;
			break;
		case 'h':
			usage(stdout, argv[0]);
			exit(0);
		default:
			usage(stderr, argv[0]);
			exit(1);
		}
	}
	if (optind < argc) {
		fprintf(stderr, "scx_alas: unexpected argument '%s'\n",
			argv[optind]);
		usage(stderr, argv[0]);
		exit(1);
	}
}

/* Apply overrides to an opened (not yet loaded) skeleton. */
static void apply_opts(struct scx_alas *skel, const struct opts *o)
{
	if (o->has_slice)
		skel->rodata->slice_ns = o->slice_us * NSEC_PER_USEC;
	if (o->has_half_life)
		skel->rodata->half_life_ns = o->half_life_us * NSEC_PER_USEC;
	if (o->has_tmax)
		skel->rodata->tmax_ns = o->tmax_us * NSEC_PER_USEC;
	if (o->has_boost)
		skel->data->boost_ns = o->boost_us * NSEC_PER_USEC;
	skel->rodata->nr_cpus = libbpf_num_possible_cpus();
	skel->rodata->no_preempt = o->no_preempt;
	skel->rodata->debug = o->debug;
}

static void print_config(struct scx_alas *skel)
{
	printf("scx_alas: slice=%lluus half_life=%lluus tmax=%lluus "
	       "boost=%lluus preempt=%d debug=%d\n",
	       (unsigned long long)(skel->rodata->slice_ns / NSEC_PER_USEC),
	       (unsigned long long)(skel->rodata->half_life_ns / NSEC_PER_USEC),
	       (unsigned long long)(skel->rodata->tmax_ns / NSEC_PER_USEC),
	       (unsigned long long)(skel->data->boost_ns / NSEC_PER_USEC),
	       !skel->rodata->no_preempt, skel->rodata->debug);
}

static u64 now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

/* Sum a per-CPU u64 array map over all CPUs. */
static void read_percpu(int fd, u32 nr_keys, __u64 *out)
{
	int nr_cpus = libbpf_num_possible_cpus();
	u64 vals[nr_cpus];

	for (u32 key = 0; key < nr_keys; key++) {
		out[key] = 0;
		if (bpf_map_lookup_elem(fd, &key, vals))
			continue;
		for (int cpu = 0; cpu < nr_cpus; cpu++)
			out[key] += vals[cpu];
	}
}

static void read_snapshot(struct scx_alas *skel, struct snapshot *s)
{
	read_percpu(bpf_map__fd(skel->maps.lat_hist), HIST_NR_BUCKETS, s->hist);
	read_percpu(bpf_map__fd(skel->maps.stats), ALAS_NR_STATS, s->stats);
}

/* Print one window (cur - prev) and optionally append it to the CSV. */
static void report_window(struct scx_alas *skel, const struct snapshot *cur,
			  const struct snapshot *prev, double t, FILE *csv)
{
	struct snapshot d;
	u64 n, boost_us = skel->data->boost_ns / NSEC_PER_USEC;
	double p50, p99, p999;

	for (int i = 0; i < HIST_NR_BUCKETS; i++)
		d.hist[i] = cur->hist[i] - prev->hist[i];
	for (int i = 0; i < ALAS_NR_STATS; i++)
		d.stats[i] = cur->stats[i] - prev->stats[i];

	n = hist_total(d.hist);
	p50 = hist_quantile(d.hist, 0.50) / NSEC_PER_USEC;
	p99 = hist_quantile(d.hist, 0.99) / NSEC_PER_USEC;
	p999 = hist_quantile(d.hist, 0.999) / NSEC_PER_USEC;

	printf("stats: t=%.1fs n=%llu p50=%.1fus p99=%.1fus p999=%.1fus "
	       "B=%lluus enq=%llu disp=%llu direct=%llu keep=%llu "
	       "urgent=%llu kick=%llu kick_idle=%llu kick_wasted=%llu "
	       "wakeup=%llu clamped=%llu\n",
	       t, (unsigned long long)n, p50, p99, p999,
	       (unsigned long long)boost_us,
	       (unsigned long long)d.stats[ALAS_STAT_ENQUEUE],
	       (unsigned long long)d.stats[ALAS_STAT_DISPATCH],
	       (unsigned long long)d.stats[ALAS_STAT_DIRECT],
	       (unsigned long long)d.stats[ALAS_STAT_KEEP_PREV],
	       (unsigned long long)d.stats[ALAS_STAT_URGENT],
	       (unsigned long long)d.stats[ALAS_STAT_KICK_PREEMPT],
	       (unsigned long long)d.stats[ALAS_STAT_KICK_IDLE],
	       (unsigned long long)d.stats[ALAS_STAT_KICK_WASTED],
	       (unsigned long long)d.stats[ALAS_STAT_WAKEUP],
	       (unsigned long long)d.stats[ALAS_STAT_CLAMPED]);
	fflush(stdout);

	if (!csv)
		return;
	fprintf(csv,
		"%.3f,%llu,%.1f,%.1f,%.1f,%llu,%llu,%llu,%llu,%llu,%llu,%llu,"
		"%llu,%llu,%llu,%llu\n",
		t, (unsigned long long)n, p50, p99, p999,
		(unsigned long long)boost_us,
		(unsigned long long)d.stats[ALAS_STAT_ENQUEUE],
		(unsigned long long)d.stats[ALAS_STAT_DISPATCH],
		(unsigned long long)d.stats[ALAS_STAT_DIRECT],
		(unsigned long long)d.stats[ALAS_STAT_KEEP_PREV],
		(unsigned long long)d.stats[ALAS_STAT_URGENT],
		(unsigned long long)d.stats[ALAS_STAT_KICK_PREEMPT],
		(unsigned long long)d.stats[ALAS_STAT_KICK_IDLE],
		(unsigned long long)d.stats[ALAS_STAT_KICK_WASTED],
		(unsigned long long)d.stats[ALAS_STAT_WAKEUP],
		(unsigned long long)d.stats[ALAS_STAT_CLAMPED]);
	fflush(csv);
}

static void print_totals(struct scx_alas *skel, const struct snapshot *s)
{
	printf("scx_alas: total samples=%llu p50_us=%.1f p99_us=%.1f "
	       "p999_us=%.1f\n",
	       (unsigned long long)hist_total(s->hist),
	       hist_quantile(s->hist, 0.50) / NSEC_PER_USEC,
	       hist_quantile(s->hist, 0.99) / NSEC_PER_USEC,
	       hist_quantile(s->hist, 0.999) / NSEC_PER_USEC);
	printf("scx_alas: gen_switches=%llu gen_postponed=%llu nr_urgent=%llu "
	       "max_wait_us=%llu max_scan_us=%llu max_scan_tasks=%llu "
	       "kick_preempt=%llu kick_idle=%llu kick_wasted=%llu wakeups=%llu "
	       "clamped=%llu\n",
	       (unsigned long long)skel->bss->nr_gen_switches,
	       (unsigned long long)skel->bss->nr_gen_postponed,
	       (unsigned long long)s->stats[ALAS_STAT_URGENT],
	       (unsigned long long)(skel->bss->max_wait_ns / NSEC_PER_USEC),
	       (unsigned long long)(skel->bss->max_scan_ns / NSEC_PER_USEC),
	       (unsigned long long)skel->bss->max_scan_tasks,
	       (unsigned long long)s->stats[ALAS_STAT_KICK_PREEMPT],
	       (unsigned long long)s->stats[ALAS_STAT_KICK_IDLE],
	       (unsigned long long)s->stats[ALAS_STAT_KICK_WASTED],
	       (unsigned long long)s->stats[ALAS_STAT_WAKEUP],
	       (unsigned long long)s->stats[ALAS_STAT_CLAMPED]);
}

int main(int argc, char **argv)
{
	struct opts opts = {.stats_interval_ms = 1000};
	struct snapshot cur, prev;
	struct scx_alas *skel;
	struct bpf_link *link;
	FILE *csv = NULL;
	u64 ecode, start, next;

	parse_opts(argc, argv, &opts);
	if (libbpf_num_possible_cpus() > ALAS_MAX_CPUS) {
		fprintf(stderr, "scx_alas: %d CPUs, at most %d supported\n",
			libbpf_num_possible_cpus(), ALAS_MAX_CPUS);
		return 1;
	}

	if (opts.csv_path) {
		csv = fopen(opts.csv_path, "w");
		if (!csv) {
			fprintf(stderr, "scx_alas: cannot open %s: %s\n",
				opts.csv_path, strerror(errno));
			return 1;
		}
		fprintf(csv,
			"time_s,samples,p50_us,p99_us,p999_us,boost_us,"
			"enqueue,dispatch,direct,keep_prev,urgent,kick_preempt,"
			"kick_idle,kick_wasted,wakeup,clamped\n");
	}

	libbpf_set_print(libbpf_print_fn);
	signal(SIGINT, sigint_handler);
	signal(SIGTERM, sigint_handler);

restart:
	skel = SCX_OPS_OPEN(alas_ops, scx_alas);
	apply_opts(skel, &opts);
	SCX_OPS_LOAD(skel, alas_ops, scx_alas, uei);
	link = SCX_OPS_ATTACH(skel, alas_ops, scx_alas);

	print_config(skel);
	printf("scx_alas: attached, Ctrl-C to exit\n");
	fflush(stdout);

	memset(&prev, 0, sizeof(prev));
	start = now_ns();
	next = start + opts.stats_interval_ms * NSEC_PER_MSEC;
	while (!exit_req && !UEI_EXITED(skel, uei)) {
		usleep(100000);
		if (!opts.stats_interval_ms || now_ns() < next)
			continue;
		read_snapshot(skel, &cur);
		report_window(skel, &cur, &prev,
			      (double)(now_ns() - start) / 1e9, csv);
		prev = cur;
		next += opts.stats_interval_ms * NSEC_PER_MSEC;
	}

	read_snapshot(skel, &cur);
	print_totals(skel, &cur);
	bpf_link__destroy(link);
	ecode = UEI_REPORT(skel, uei);
	scx_alas__destroy(skel);

	if (UEI_ECODE_RESTART(ecode))
		goto restart;
	if (csv)
		fclose(csv);
	return 0;
}
