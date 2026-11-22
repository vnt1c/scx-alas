#include <linux/types.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "hist.h"

static int failures;

#define CHECK(cond, ...)                                                       \
	do {                                                                   \
		if (!(cond)) {                                                 \
			printf("FAIL: " __VA_ARGS__);                          \
			printf("\n");                                          \
			failures++;                                            \
		}                                                              \
	} while (0)

static __u64 rng_state = 88172645463325252ULL;

static __u64 rng(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 7;
	rng_state ^= rng_state << 17;
	return rng_state;
}

static void check_value(__u64 v)
{
	__u32 idx = hist_bucket(v);

	CHECK(idx < HIST_NR_BUCKETS, "v=%llu idx %u out of range",
	      (unsigned long long)v, idx);
	if (idx == HIST_NR_BUCKETS - 1) {
		CHECK(v >= hist_bucket_lo(idx), "v=%llu below overflow bucket",
		      (unsigned long long)v);
		return;
	}
	CHECK(hist_bucket_lo(idx) <= v && v < hist_bucket_hi(idx),
	      "v=%llu not in bucket %u [%llu, %llu)", (unsigned long long)v,
	      idx, (unsigned long long)hist_bucket_lo(idx),
	      (unsigned long long)hist_bucket_hi(idx));
}

static void test_msb(void)
{
	for (int i = 0; i < 100000; i++) {
		__u64 v = rng() >> (rng() % 64);

		if (!v)
			continue;
		CHECK(hist_msb(v) == 63 - __builtin_clzll(v), "msb(%llu) wrong",
		      (unsigned long long)v);
	}
}

static void test_buckets(void)
{
	__u64 prev_idx = 0;

	for (int k = 0; k < 40; k++) {
		__u64 p = 1ULL << k;

		check_value(p - 1);
		check_value(p);
		check_value(p + 1);
	}
	for (int i = 0; i < 1000000; i++)
		check_value(rng() >> (rng() % 64));

	for (__u64 v = 0; v < (1ULL << 33); v += v / 64 + 1) {
		__u32 idx = hist_bucket(v);

		CHECK(idx >= prev_idx, "bucket order broken at v=%llu",
		      (unsigned long long)v);
		prev_idx = idx;
	}

	for (__u32 i = 1; i < HIST_NR_BUCKETS - 1; i++) {
		double lo = hist_bucket_lo(i), hi = hist_bucket_hi(i);

		CHECK(hi > lo, "bucket %u empty", i);
		CHECK((hi - lo) / lo <= 0.125 + 1e-9,
		      "bucket %u wider than 12.5%%", i);
	}
	CHECK(hist_bucket_lo(1) == 1024, "first bucket does not start at 1024");
	CHECK(hist_bucket_hi(HIST_NR_BUCKETS - 2) == 1ULL << HIST_MAX_SHIFT,
	      "last bucket does not end at 2^%d", HIST_MAX_SHIFT);
}

static void check_quantile(const char *name, const __u64 *counts, double q,
			   double want)
{
	double got = hist_quantile(counts, q);
	double err = fabs(got - want) / want;

	printf("%s q=%.3f: want %.0fns got %.0fns (%.1f%%)\n", name, q, want,
	       got, err * 100);
	CHECK(err <= 0.125, "%s q=%.3f off by %.1f%%", name, q, err * 100);
}

static void test_quantiles(void)
{
	static __u64 counts[HIST_NR_BUCKETS];
	const __u64 n = 1000000;

	memset(counts, 0, sizeof(counts));
	CHECK(hist_quantile(counts, 0.99) == 0, "empty histogram not 0");

	for (__u64 i = 0; i < n; i++)
		counts[hist_bucket(10000 + i * 990000 / n)]++;
	check_quantile("uniform 10us-1ms", counts, 0.50, 505000);
	check_quantile("uniform 10us-1ms", counts, 0.99, 990100);
	check_quantile("uniform 10us-1ms", counts, 0.999, 999010);

	memset(counts, 0, sizeof(counts));
	counts[hist_bucket(20000)] += n * 9 / 10;
	counts[hist_bucket(5000000)] += n / 10;
	check_quantile("bimodal 20us/5ms", counts, 0.50, 20000);
	check_quantile("bimodal 20us/5ms", counts, 0.99, 5000000);
}

int main(void)
{
	test_msb();
	test_buckets();
	test_quantiles();

	if (failures) {
		printf("HIST TEST FAILED (%d)\n", failures);
		return 1;
	}
	printf("HIST TEST PASSED\n");
	return 0;
}
