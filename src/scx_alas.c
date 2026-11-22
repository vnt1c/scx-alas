#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <scx/common.h>
#include "scx_alas.bpf.skel.h"

#define NSEC_PER_USEC 1000ULL
#define USEC_PER_SEC  1000000ULL

/* Command-line overrides; unset (has_* false) keeps the BPF-side default. */
struct opts {
	bool has_slice, has_half_life, has_tmax, has_boost;
	u64 slice_us, half_life_us, tmax_us, boost_us;
	bool debug;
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
		"All durations are in microseconds.\n"
		"  -s, --slice US       time slice (default 20000)\n"
		"  -l, --half-life US   score half-life h (default 1000000)\n"
		"  -t, --tmax US        starvation bound T_max (default "
		"250000)\n"
		"  -b, --boost US       wakeup head start B (default 20000)\n"
		"  -d, --debug          periodic bpf_printk from ops.running\n"
		"  -h, --help           show this help\n",
		prog);
}

/* Parse a duration in microseconds within [min, max]. Exits on error. */
static u64 parse_us(const char *name, const char *arg, u64 min, u64 max)
{
	unsigned long long v;
	char *end;

	errno = 0;
	v = strtoull(arg, &end, 10);
	if (errno || end == arg || *end || arg[0] == '-' || v < min ||
	    v > max) {
		fprintf(stderr,
			"scx_alas: invalid --%s '%s' (expected integer in "
			"[%llu, %llu] us)\n",
			name, arg, (unsigned long long)min,
			(unsigned long long)max);
		exit(1);
	}
	return v;
}

static void parse_opts(int argc, char **argv, struct opts *o)
{
	static const struct option longopts[] = {
		{"slice", required_argument, NULL, 's'},
		{"half-life", required_argument, NULL, 'l'},
		{"tmax", required_argument, NULL, 't'},
		{"boost", required_argument, NULL, 'b'},
		{"debug", no_argument, NULL, 'd'},
		{"help", no_argument, NULL, 'h'},
		{0},
	};
	int c;

	while ((c = getopt_long(argc, argv, "s:l:t:b:dh", longopts, NULL)) !=
	       -1) {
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
	skel->rodata->debug = o->debug;
}

static void print_config(struct scx_alas *skel)
{
	printf("scx_alas: slice=%lluus half_life=%lluus tmax=%lluus "
	       "boost=%lluus debug=%d\n",
	       (unsigned long long)(skel->rodata->slice_ns / NSEC_PER_USEC),
	       (unsigned long long)(skel->rodata->half_life_ns / NSEC_PER_USEC),
	       (unsigned long long)(skel->rodata->tmax_ns / NSEC_PER_USEC),
	       (unsigned long long)(skel->data->boost_ns / NSEC_PER_USEC),
	       skel->rodata->debug);
}

int main(int argc, char **argv)
{
	struct opts opts = {0};
	struct scx_alas *skel;
	struct bpf_link *link;
	u64 ecode;

	parse_opts(argc, argv, &opts);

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

	while (!exit_req && !UEI_EXITED(skel, uei))
		sleep(1);

	printf("scx_alas: gen_switches=%llu gen_postponed=%llu nr_urgent=%llu "
	       "max_wait_us=%llu\n",
	       (unsigned long long)skel->bss->nr_gen_switches,
	       (unsigned long long)skel->bss->nr_gen_postponed,
	       (unsigned long long)skel->bss->nr_urgent,
	       (unsigned long long)(skel->bss->max_wait_ns / NSEC_PER_USEC));
	bpf_link__destroy(link);
	ecode = UEI_REPORT(skel, uei);
	scx_alas__destroy(skel);

	if (UEI_ECODE_RESTART(ecode))
		goto restart;
	return 0;
}
