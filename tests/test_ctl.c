#include <linux/types.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "ctl.h"

#define MS 1000000ULL

static int failures;

#define CHECK(cond, ...)                                                       \
	do {                                                                   \
		if (!(cond)) {                                                 \
			printf("FAIL: " __VA_ARGS__);                          \
			printf("\n");                                          \
			failures++;                                            \
		}                                                              \
	} while (0)

static const struct ctl_params defaults = {
	.target_us = 150,
	.low = 0.8,
	.alpha = 0.5,
	.factor = 0.9,
	.step_ns = 5 * MS,
	.min_ns = 0,
	.max_ns = 1000 * MS,
	.min_samples = 200,
	.max_wait_ticks = 10,
};

static __u64 rng_state = 88172645463325252ULL;

static double noise(double spread)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 7;
	rng_state ^= rng_state << 17;
	return 1 + spread * ((double)(rng_state % 2001) / 1000 - 1);
}

static double smooth_plant_p99(__u64 boost_ns)
{
	static const double x[] = {3.0, 4.322, 6.0};
	static const double y[] = {510, 54, 25};
	double bx = log10(boost_ns / 1000.0 + 1000);
	int i = bx < x[1] ? 0 : 1;
	double f = (bx - x[i]) / (x[i + 1] - x[i]);

	if (f > 1)
		f = 1;
	return pow(10, log10(y[i]) + f * (log10(y[i + 1]) - log10(y[i])));
}

static double step_plant_p99(__u64 boost_ns)
{
	return boost_ns < 100000 ? 470 : 20;
}

static void test_always_high(void)
{
	struct ctl_state s;

	ctl_init(&defaults, &s, 0);
	for (int i = 0; i < 300; i++)
		CHECK(ctl_step(&defaults, &s, 1000, 1000) == CTL_UP,
		      "always high: tick %d not UP", i);
	CHECK(s.boost_ns == defaults.max_ns, "always high: B=%llu, not at max",
	      (unsigned long long)s.boost_ns);
}

static void test_always_low(void)
{
	struct ctl_state s;

	ctl_init(&defaults, &s, defaults.max_ns);
	for (int i = 0; i < 300; i++)
		ctl_step(&defaults, &s, 1000, 10);
	CHECK(s.boost_ns == defaults.min_ns, "always low: B=%llu, not at min",
	      (unsigned long long)s.boost_ns);
}

static void test_deadband(void)
{
	struct ctl_state s;

	ctl_init(&defaults, &s, 20 * MS);
	for (int i = 0; i < 50; i++)
		CHECK(ctl_step(&defaults, &s, 1000, 135) == CTL_HOLD,
		      "deadband: tick %d not HOLD", i);
	CHECK(s.boost_ns == 20 * MS, "deadband: B moved");
}

static void test_sparse(void)
{
	struct ctl_state s;
	int sparse = 0;

	ctl_init(&defaults, &s, 20 * MS);
	for (int i = 0; i < 50; i++) {
		enum ctl_action a = ctl_step(&defaults, &s, 10, 5000);

		CHECK(a == CTL_WAIT || a == CTL_SPARSE,
		      "sparse: tick %d acted with 10 samples", i);
		sparse += a == CTL_SPARSE;
	}
	CHECK(s.boost_ns == 20 * MS, "sparse: B moved");
	CHECK(sparse == 5, "sparse: %d give-ups in 50 ticks, want 5", sparse);
}

static void test_clamp_start(void)
{
	struct ctl_params p = defaults;
	struct ctl_state s;

	p.min_ns = 2 * MS;
	p.max_ns = 50 * MS;
	ctl_init(&p, &s, 0);
	CHECK(s.boost_ns == 2 * MS, "start below min not clamped");
	ctl_init(&p, &s, 900 * MS);
	CHECK(s.boost_ns == 50 * MS, "start above max not clamped");
}

static void test_plant(__u64 start_ns, int settle_limit)
{
	const int ticks = 600, tail = 200;
	struct ctl_state s;
	int settled = -1, outside = 0, flips = 0;
	enum ctl_action last = CTL_HOLD;

	ctl_init(&defaults, &s, start_ns);
	for (int i = 0; i < ticks; i++) {
		double p99 = smooth_plant_p99(s.boost_ns) * noise(0.2);
		enum ctl_action a = ctl_step(&defaults, &s, 1000, p99);
		bool in_band =
			s.smoothed_us <= defaults.target_us &&
			s.smoothed_us >= defaults.low * defaults.target_us;

		if (settled < 0 && in_band)
			settled = i;
		if (i >= ticks - tail) {
			outside += s.smoothed_us > 1.5 * defaults.target_us ||
				   s.smoothed_us < 0.5 * defaults.target_us;
			if ((a == CTL_UP && last == CTL_DOWN) ||
			    (a == CTL_DOWN && last == CTL_UP))
				flips++;
		}
		if (a == CTL_UP || a == CTL_DOWN)
			last = a;
	}
	printf("plant from B=%llums: settled at tick %d, final B=%.2fms, "
	       "last %d ticks: %d outside 0.5-1.5x target, %d up/down flips\n",
	       (unsigned long long)(start_ns / MS), settled,
	       (double)s.boost_ns / MS, tail, outside, flips);
	CHECK(settled >= 0 && settled <= settle_limit,
	      "plant from B=%llums: settled at tick %d, limit %d",
	      (unsigned long long)(start_ns / MS), settled, settle_limit);
	CHECK(outside <= tail / 10, "plant from B=%llums: %d/%d ticks outside",
	      (unsigned long long)(start_ns / MS), outside, tail);
}

static int cmp_double(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;

	return x < y ? -1 : x > y;
}

static void test_step_plant(__u64 start_ns)
{
	const int ticks = 600, tail = 50;
	double smoothed[50];
	struct ctl_state s;
	int above = 0;

	ctl_init(&defaults, &s, start_ns);
	for (int i = 0; i < ticks; i++) {
		double p99 = step_plant_p99(s.boost_ns) * noise(0.2);

		ctl_step(&defaults, &s, 1000, p99);
		if (i >= ticks - tail) {
			smoothed[i - (ticks - tail)] = s.smoothed_us;
			above += s.smoothed_us > defaults.target_us;
		}
	}
	qsort(smoothed, tail, sizeof(smoothed[0]), cmp_double);
	printf("step plant from B=%llums: final B=%.2fms, last %d ticks: "
	       "median smoothed p99 %.1fus, %d above target\n",
	       (unsigned long long)(start_ns / MS), (double)s.boost_ns / MS,
	       tail, smoothed[tail / 2], above);
	CHECK(smoothed[tail / 2] <= defaults.target_us,
	      "step plant from B=%llums: median %.1fus above target",
	      (unsigned long long)(start_ns / MS), smoothed[tail / 2]);
	CHECK(above * 100 <= tail * 15,
	      "step plant from B=%llums: %d/%d ticks above target",
	      (unsigned long long)(start_ns / MS), above, tail);
	CHECK(s.boost_ns < defaults.max_ns,
	      "step plant from B=%llums: B stuck at max",
	      (unsigned long long)(start_ns / MS));
}

int main(void)
{
	test_always_high();
	test_always_low();
	test_deadband();
	test_sparse();
	test_clamp_start();
	test_plant(0, 30);
	test_plant(1000 * MS, 100);
	test_step_plant(0);
	test_step_plant(1000 * MS);

	if (failures) {
		printf("CTL TEST FAILED (%d)\n", failures);
		return 1;
	}
	printf("CTL TEST PASSED\n");
	return 0;
}
