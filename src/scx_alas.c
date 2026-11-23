#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <time.h>
#include <unistd.h>
#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <scx/common.h>
#include "ctl.h"
#include "hist.h"
#include "scx_alas.h"
#include "scx_alas.bpf.skel.h"

#define NSEC_PER_USEC	    1000ULL
#define NSEC_PER_MSEC	    1000000ULL
#define USEC_PER_SEC	    1000000ULL
#define TICK_MS_NO_CTL	    100
#define CGROUP2_SUPER_MAGIC 0x63677270

enum {
	OPT_TARGET_US = 256,
	OPT_TARGET_CGROUP,
	OPT_CTL_INTERVAL,
	OPT_MIN_SAMPLES,
	OPT_CTL_ALPHA,
	OPT_CTL_STEP,
	OPT_CTL_FACTOR,
	OPT_CTL_LOW,
	OPT_BOOST_MIN,
	OPT_BOOST_MAX,
	OPT_CTL_LOG,
};

/* Command-line overrides; unset (has_* false) keeps the BPF-side default. */
struct opts {
	bool has_slice, has_half_life, has_tmax, has_boost;
	u64 slice_us, half_life_us, tmax_us, boost_us;
	u64 stats_interval_ms;
	const char *csv_path;
	bool no_preempt;
	bool has_preempt_min;
	u64 preempt_min_us;
	bool debug;

	const char *target_cgroup;
	u64 target_cgid;
	double target_us;
	u64 ctl_interval_ms, min_samples;
	double ctl_alpha, ctl_factor, ctl_low;
	u64 ctl_step_us, boost_min_us, boost_max_us;
	const char *ctl_log_path;
};

/* Cumulative counters read from the per-CPU maps, summed over CPUs. */
struct snapshot {
	__u64 hist[HIST_NR_BUCKETS];
	__u64 target[HIST_NR_BUCKETS];
	__u64 stats[ALAS_NR_STATS];
};

/* Controller state that lives across ticks. */
struct controller {
	struct ctl_params params;
	struct ctl_state state;
	__u64 base[HIST_NR_BUCKETS];
	u64 counts[NR_CTL_ACTIONS];
	FILE *log;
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
		"  -b, --boost US           wakeup head start B; the starting "
		"B with --target-us (default 20000)\n"
		"  -P, --no-preempt         never preempt a running task on "
		"wakeup\n"
		"  -m, --preempt-min US     only preempt a task that has run "
		"at "
		"least US (default 50)\n"
		"  -i, --stats-interval MS  print latency stats every MS ms, 0 "
		"= off (default 1000)\n"
		"  -c, --csv FILE           also write the stats as CSV to "
		"FILE\n"
		"  -d, --debug              periodic bpf_printk from "
		"ops.running\n"
		"  -h, --help               show this help\n"
		"\n"
		"Controller (off unless --target-us is given; then B is "
		"adjusted every interval):\n"
		"      --target-us US       p99 wakeup latency target\n"
		"      --target-cgroup PATH measure only tasks directly in "
		"this cgroup v2 directory\n"
		"      --ctl-interval MS    controller interval (default 100)\n"
		"      --min-samples N      samples needed before acting "
		"(default 200)\n"
		"      --ctl-alpha A        p99 smoothing weight, 0 < A <= 1 "
		"(default 0.5)\n"
		"      --ctl-step US        additive increase of B (default "
		"5000)\n"
		"      --ctl-factor F       multiplicative decrease of B, 0 < "
		"F < 1 (default 0.9)\n"
		"      --ctl-low L          decrease only below L * target, 0 "
		"< L <= 1 (default 0.8)\n"
		"      --boost-min US       lower bound on B (default 0)\n"
		"      --boost-max US       upper bound on B (default "
		"1000000)\n"
		"      --ctl-log FILE       write one CSV row per controller "
		"tick to FILE\n",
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

/* Parse a number within (min, max], or [min, max] if min_inclusive. */
static double parse_real(const char *name, const char *arg, double min,
			 double max, bool min_inclusive)
{
	char *end;
	double v;

	errno = 0;
	v = strtod(arg, &end);
	if (errno || end == arg || *end || v > max || v < min ||
	    (!min_inclusive && v == min)) {
		fprintf(stderr,
			"scx_alas: invalid --%s '%s' (expected number in "
			"%c%g, %g])\n",
			name, arg, min_inclusive ? '[' : '(', min, max);
		exit(1);
	}
	return v;
}

/* A cgroup v2 directory's id is its inode number. */
static u64 cgroup_id(const char *path)
{
	struct statfs sfs;
	struct stat st;

	if (statfs(path, &sfs) || stat(path, &st)) {
		fprintf(stderr, "scx_alas: cannot stat %s: %s\n", path,
			strerror(errno));
		exit(1);
	}
	if (sfs.f_type != CGROUP2_SUPER_MAGIC || !S_ISDIR(st.st_mode)) {
		fprintf(stderr, "scx_alas: %s is not a cgroup v2 directory\n",
			path);
		exit(1);
	}
	return st.st_ino;
}

static void parse_opts(int argc, char **argv, struct opts *o)
{
	static const struct option longopts[] = {
		{"slice", required_argument, NULL, 's'},
		{"half-life", required_argument, NULL, 'l'},
		{"tmax", required_argument, NULL, 't'},
		{"boost", required_argument, NULL, 'b'},
		{"no-preempt", no_argument, NULL, 'P'},
		{"preempt-min", required_argument, NULL, 'm'},
		{"stats-interval", required_argument, NULL, 'i'},
		{"csv", required_argument, NULL, 'c'},
		{"debug", no_argument, NULL, 'd'},
		{"help", no_argument, NULL, 'h'},
		{"target-us", required_argument, NULL, OPT_TARGET_US},
		{"target-cgroup", required_argument, NULL, OPT_TARGET_CGROUP},
		{"ctl-interval", required_argument, NULL, OPT_CTL_INTERVAL},
		{"min-samples", required_argument, NULL, OPT_MIN_SAMPLES},
		{"ctl-alpha", required_argument, NULL, OPT_CTL_ALPHA},
		{"ctl-step", required_argument, NULL, OPT_CTL_STEP},
		{"ctl-factor", required_argument, NULL, OPT_CTL_FACTOR},
		{"ctl-low", required_argument, NULL, OPT_CTL_LOW},
		{"boost-min", required_argument, NULL, OPT_BOOST_MIN},
		{"boost-max", required_argument, NULL, OPT_BOOST_MAX},
		{"ctl-log", required_argument, NULL, OPT_CTL_LOG},
		{0},
	};
	int c;

	while ((c = getopt_long(argc, argv, "s:l:t:b:Pm:i:c:dh", longopts,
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
		case 'm':
			o->preempt_min_us = parse_us("preempt-min", optarg, 0,
						     10 * USEC_PER_SEC);
			o->has_preempt_min = true;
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
		case OPT_TARGET_US:
			o->target_us = parse_real("target-us", optarg, 0,
						  10 * USEC_PER_SEC, false);
			break;
		case OPT_TARGET_CGROUP:
			o->target_cgroup = optarg;
			o->target_cgid = cgroup_id(optarg);
			break;
		case OPT_CTL_INTERVAL:
			o->ctl_interval_ms = parse_num("ctl-interval", optarg,
						       1, 60000, "ms");
			break;
		case OPT_MIN_SAMPLES:
			o->min_samples = parse_num("min-samples", optarg, 1,
						   1000000000, "samples");
			break;
		case OPT_CTL_ALPHA:
			o->ctl_alpha =
				parse_real("ctl-alpha", optarg, 0, 1, false);
			break;
		case OPT_CTL_STEP:
			o->ctl_step_us = parse_us("ctl-step", optarg, 1,
						  10 * USEC_PER_SEC);
			break;
		case OPT_CTL_FACTOR:
			o->ctl_factor = parse_real("ctl-factor", optarg, 0,
						   0.999999, false);
			break;
		case OPT_CTL_LOW:
			o->ctl_low = parse_real("ctl-low", optarg, 0, 1, false);
			break;
		case OPT_BOOST_MIN:
			o->boost_min_us = parse_us("boost-min", optarg, 0,
						   10 * USEC_PER_SEC);
			break;
		case OPT_BOOST_MAX:
			o->boost_max_us = parse_us("boost-max", optarg, 0,
						   10 * USEC_PER_SEC);
			break;
		case OPT_CTL_LOG:
			o->ctl_log_path = optarg;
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
	if (o->boost_min_us > o->boost_max_us) {
		fprintf(stderr, "scx_alas: --boost-min is above --boost-max\n");
		exit(1);
	}
	if (o->ctl_log_path && !o->target_us) {
		fprintf(stderr, "scx_alas: --ctl-log needs --target-us\n");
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
	if (o->has_preempt_min)
		skel->rodata->preempt_min_ns =
			o->preempt_min_us * NSEC_PER_USEC;
	skel->rodata->target_cgid = o->target_cgid;
	skel->rodata->debug = o->debug;
}

static void print_config(struct scx_alas *skel, const struct opts *o)
{
	printf("scx_alas: slice=%lluus half_life=%lluus tmax=%lluus "
	       "boost=%lluus preempt=%d preempt_min=%lluus debug=%d\n",
	       (unsigned long long)(skel->rodata->slice_ns / NSEC_PER_USEC),
	       (unsigned long long)(skel->rodata->half_life_ns / NSEC_PER_USEC),
	       (unsigned long long)(skel->rodata->tmax_ns / NSEC_PER_USEC),
	       (unsigned long long)(skel->data->boost_ns / NSEC_PER_USEC),
	       !skel->rodata->no_preempt,
	       (unsigned long long)(skel->rodata->preempt_min_ns /
				    NSEC_PER_USEC),
	       skel->rodata->debug);
	if (o->target_cgroup)
		printf("scx_alas: target_cgroup=%s target_cgid=%llu\n",
		       o->target_cgroup, (unsigned long long)o->target_cgid);
	if (!o->target_us) {
		printf("scx_alas: controller off (fixed B)\n");
		return;
	}
	printf("scx_alas: controller target=%.1fus source=%s interval=%llums "
	       "min_samples=%llu alpha=%g step=%lluus factor=%g low=%g "
	       "boost_range=[%llu,%llu]us\n",
	       o->target_us, o->target_cgid ? "target_cgroup" : "all",
	       (unsigned long long)o->ctl_interval_ms,
	       (unsigned long long)o->min_samples, o->ctl_alpha,
	       (unsigned long long)o->ctl_step_us, o->ctl_factor, o->ctl_low,
	       (unsigned long long)o->boost_min_us,
	       (unsigned long long)o->boost_max_us);
}

static u64 now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

/* Wall-clock time of t=0 in the stats and controller logs. */
static void print_start_epoch(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_REALTIME, &ts);
	printf("scx_alas: start_epoch=%lld.%09ld\n", (long long)ts.tv_sec,
	       ts.tv_nsec);
	fflush(stdout);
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
	read_percpu(bpf_map__fd(skel->maps.target_hist), HIST_NR_BUCKETS,
		    s->target);
	read_percpu(bpf_map__fd(skel->maps.stats), ALAS_NR_STATS, s->stats);
}

static void hist_diff(const __u64 *cur, const __u64 *prev, __u64 *out)
{
	for (int i = 0; i < HIST_NR_BUCKETS; i++)
		out[i] = cur[i] - prev[i];
}

/* Print one window (cur - prev) and optionally append it to the CSV. */
static void report_window(struct scx_alas *skel, const struct snapshot *cur,
			  const struct snapshot *prev, double t, FILE *csv)
{
	struct snapshot d;
	u64 n, tn, boost_us = skel->data->boost_ns / NSEC_PER_USEC;
	double p50, p99, p999, tp99;

	hist_diff(cur->hist, prev->hist, d.hist);
	hist_diff(cur->target, prev->target, d.target);
	for (int i = 0; i < ALAS_NR_STATS; i++)
		d.stats[i] = cur->stats[i] - prev->stats[i];

	n = hist_total(d.hist);
	p50 = hist_quantile(d.hist, 0.50) / NSEC_PER_USEC;
	p99 = hist_quantile(d.hist, 0.99) / NSEC_PER_USEC;
	p999 = hist_quantile(d.hist, 0.999) / NSEC_PER_USEC;
	tn = hist_total(d.target);
	tp99 = hist_quantile(d.target, 0.99) / NSEC_PER_USEC;

	printf("stats: t=%.1fs n=%llu p50=%.1fus p99=%.1fus p999=%.1fus "
	       "tn=%llu tp99=%.1fus B=%lluus enq=%llu disp=%llu direct=%llu "
	       "keep=%llu urgent=%llu kick=%llu kick_idle=%llu "
	       "kick_wasted=%llu wakeup=%llu clamped=%llu\n",
	       t, (unsigned long long)n, p50, p99, p999, (unsigned long long)tn,
	       tp99, (unsigned long long)boost_us,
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
		"%.3f,%llu,%.1f,%.1f,%.1f,%llu,%.1f,%llu,%llu,%llu,%llu,%llu,"
		"%llu,%llu,%llu,%llu,%llu,%llu\n",
		t, (unsigned long long)n, p50, p99, p999,
		(unsigned long long)tn, tp99, (unsigned long long)boost_us,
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

static void print_totals(struct scx_alas *skel, const struct snapshot *s,
			 const struct opts *o)
{
	if (o->target_cgid)
		printf("scx_alas: target tsamples=%llu tp50_us=%.1f "
		       "tp99_us=%.1f tp999_us=%.1f\n",
		       (unsigned long long)hist_total(s->target),
		       hist_quantile(s->target, 0.50) / NSEC_PER_USEC,
		       hist_quantile(s->target, 0.99) / NSEC_PER_USEC,
		       hist_quantile(s->target, 0.999) / NSEC_PER_USEC);
	printf("scx_alas: total samples=%llu p50_us=%.1f p99_us=%.1f "
	       "p999_us=%.1f\n",
	       (unsigned long long)hist_total(s->hist),
	       hist_quantile(s->hist, 0.50) / NSEC_PER_USEC,
	       hist_quantile(s->hist, 0.99) / NSEC_PER_USEC,
	       hist_quantile(s->hist, 0.999) / NSEC_PER_USEC);
	printf("scx_alas: gen_switches=%llu gen_postponed=%llu nr_urgent=%llu "
	       "max_wait_us=%llu max_scan_us=%llu max_scan_tasks=%llu "
	       "kick_preempt=%llu kick_idle=%llu kick_wasted=%llu wakeups=%llu "
	       "clamped=%llu skip_waker=%llu protected=%llu\n",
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
	       (unsigned long long)s->stats[ALAS_STAT_CLAMPED],
	       (unsigned long long)s->stats[ALAS_STAT_SKIP_WAKER],
	       (unsigned long long)s->stats[ALAS_STAT_PROTECTED]);
}

static void ctl_setup(struct controller *c, const struct opts *o)
{
	u64 ticks_per_sec = 1000 / o->ctl_interval_ms;

	c->params = (struct ctl_params){
		.target_us = o->target_us,
		.low = o->ctl_low,
		.alpha = o->ctl_alpha,
		.factor = o->ctl_factor,
		.step_ns = o->ctl_step_us * NSEC_PER_USEC,
		.min_ns = o->boost_min_us * NSEC_PER_USEC,
		.max_ns = o->boost_max_us * NSEC_PER_USEC,
		.min_samples = o->min_samples,
		.max_wait_ticks = ticks_per_sec ? ticks_per_sec : 1,
	};
}

/* Start a fresh controller run for a newly attached scheduler. */
static void ctl_attach(struct controller *c, struct scx_alas *skel)
{
	ctl_init(&c->params, &c->state, skel->data->boost_ns);
	skel->data->boost_ns = c->state.boost_ns;
	memset(c->base, 0, sizeof(c->base));
	memset(c->counts, 0, sizeof(c->counts));
}

static void ctl_tick(struct controller *c, struct scx_alas *skel,
		     const struct opts *o, double t)
{
	__u64 cur[HIST_NR_BUCKETS], win[HIST_NR_BUCKETS];
	enum ctl_action act;
	double p99;
	__u64 n;

	read_percpu(bpf_map__fd(o->target_cgid ? skel->maps.target_hist
					       : skel->maps.lat_hist),
		    HIST_NR_BUCKETS, cur);
	hist_diff(cur, c->base, win);
	n = hist_total(win);
	p99 = hist_quantile(win, 0.99) / NSEC_PER_USEC;

	act = ctl_step(&c->params, &c->state, n, p99);
	if (act != CTL_WAIT)
		memcpy(c->base, cur, sizeof(cur));
	skel->data->boost_ns = c->state.boost_ns;
	c->counts[act]++;

	if (c->log) {
		fprintf(c->log, "%.3f,%llu,%.1f,%.1f,%llu,%s\n", t,
			(unsigned long long)n, p99, c->state.smoothed_us,
			(unsigned long long)(c->state.boost_ns / NSEC_PER_USEC),
			ctl_action_names[act]);
		fflush(c->log);
	}
}

static void ctl_report(const struct controller *c)
{
	printf("scx_alas: ctl up=%llu down=%llu hold=%llu wait=%llu "
	       "sparse=%llu final_boost_us=%llu smoothed_p99_us=%.1f\n",
	       (unsigned long long)c->counts[CTL_UP],
	       (unsigned long long)c->counts[CTL_DOWN],
	       (unsigned long long)c->counts[CTL_HOLD],
	       (unsigned long long)c->counts[CTL_WAIT],
	       (unsigned long long)c->counts[CTL_SPARSE],
	       (unsigned long long)(c->state.boost_ns / NSEC_PER_USEC),
	       c->state.smoothed_us);
}

static FILE *open_csv(const char *path, const char *header)
{
	FILE *f = fopen(path, "w");

	if (!f) {
		fprintf(stderr, "scx_alas: cannot open %s: %s\n", path,
			strerror(errno));
		exit(1);
	}
	fprintf(f, "%s\n", header);
	return f;
}

int main(int argc, char **argv)
{
	struct opts opts = {
		.stats_interval_ms = 1000,
		.ctl_interval_ms = 100,
		.min_samples = 200,
		.ctl_alpha = 0.5,
		.ctl_factor = 0.9,
		.ctl_low = 0.8,
		.ctl_step_us = 5000,
		.boost_min_us = 0,
		.boost_max_us = USEC_PER_SEC,
	};
	struct controller ctl = {0};
	struct snapshot cur, prev;
	struct scx_alas *skel;
	struct bpf_link *link;
	FILE *csv = NULL;
	u64 ecode, start, now, tick_ns, next_tick, next_stats;

	parse_opts(argc, argv, &opts);
	if (libbpf_num_possible_cpus() > ALAS_MAX_CPUS) {
		fprintf(stderr, "scx_alas: %d CPUs, at most %d supported\n",
			libbpf_num_possible_cpus(), ALAS_MAX_CPUS);
		return 1;
	}

	if (opts.csv_path)
		csv = open_csv(opts.csv_path,
			       "time_s,samples,p50_us,p99_us,p999_us,"
			       "target_samples,target_p99_us,boost_us,enqueue,"
			       "dispatch,direct,keep_prev,urgent,kick_preempt,"
			       "kick_idle,kick_wasted,wakeup,clamped");
	if (opts.ctl_log_path)
		ctl.log = open_csv(opts.ctl_log_path,
				   "time_s,samples,p99_us,smoothed_p99_us,"
				   "boost_us,action");
	if (opts.target_us)
		ctl_setup(&ctl, &opts);
	tick_ns = (opts.target_us ? opts.ctl_interval_ms : TICK_MS_NO_CTL) *
		  NSEC_PER_MSEC;

	libbpf_set_print(libbpf_print_fn);
	signal(SIGINT, sigint_handler);
	signal(SIGTERM, sigint_handler);

restart:
	skel = SCX_OPS_OPEN(alas_ops, scx_alas);
	apply_opts(skel, &opts);
	SCX_OPS_LOAD(skel, alas_ops, scx_alas, uei);
	if (opts.target_us)
		ctl_attach(&ctl, skel);
	link = SCX_OPS_ATTACH(skel, alas_ops, scx_alas);

	print_config(skel, &opts);
	printf("scx_alas: attached, Ctrl-C to exit\n");
	fflush(stdout);

	memset(&prev, 0, sizeof(prev));
	start = now_ns();
	print_start_epoch();
	next_tick = start + tick_ns;
	next_stats = start + opts.stats_interval_ms * NSEC_PER_MSEC;
	while (!exit_req && !UEI_EXITED(skel, uei)) {
		now = now_ns();
		if (now < next_tick) {
			usleep((next_tick - now) / NSEC_PER_USEC);
			continue;
		}
		next_tick += tick_ns;
		if (opts.target_us)
			ctl_tick(&ctl, skel, &opts,
				 (double)(now - start) / 1e9);
		if (opts.stats_interval_ms && now >= next_stats) {
			read_snapshot(skel, &cur);
			report_window(skel, &cur, &prev,
				      (double)(now - start) / 1e9, csv);
			prev = cur;
			next_stats += opts.stats_interval_ms * NSEC_PER_MSEC;
		}
	}

	read_snapshot(skel, &cur);
	print_totals(skel, &cur, &opts);
	if (opts.target_us)
		ctl_report(&ctl);
	bpf_link__destroy(link);
	ecode = UEI_REPORT(skel, uei);
	scx_alas__destroy(skel);

	if (UEI_ECODE_RESTART(ecode))
		goto restart;
	if (csv)
		fclose(csv);
	if (ctl.log)
		fclose(ctl.log);
	return 0;
}
