#include <linux/types.h>
#include <math.h>
#include <stdio.h>
#include "decay.h"

#define NSEC_PER_MSEC 1000000ULL
#define NSEC_PER_SEC  1000000000ULL

static int failures;

#define CHECK(cond, ...)                                                       \
	do {                                                                   \
		if (!(cond)) {                                                 \
			printf("FAIL: " __VA_ARGS__);                          \
			printf("\n");                                          \
			failures++;                                            \
		}                                                              \
	} while (0)

static double mult(__u64 elapsed, __u64 h)
{
	__u32 shift;
	__u64 m = decay_mult_q16(elapsed, h, &shift);

	return ldexp((double)m, (int)shift - DECAY_Q_SHIFT);
}

static void test_precision(__u64 h)
{
	const int samples = 100003;
	double worst = 0;

	for (int i = 0; i < samples; i++) {
		__u64 e = (__u64)((double)h * (DECAY_MAX_SHIFT + 1) * i /
				  samples);
		double want = exp2((double)e / h);
		double err = fabs(mult(e, h) / want - 1);

		if (err > worst)
			worst = err;
	}
	printf("h=%lluns: worst relative error %.2e\n", (unsigned long long)h,
	       worst);
	CHECK(worst < 1e-3, "h=%llu error %.2e >= 1e-3", (unsigned long long)h,
	      worst);
}

static void test_monotonic(__u64 h)
{
	__u64 prev = 0;
	__u64 step = h / 997 + 1;

	for (__u64 e = 0; e < h * (DECAY_MAX_SHIFT + 1); e += step) {
		__u64 v = decay_scale_up(1ULL << 30, e, h);

		CHECK(v >= prev, "h=%llu not monotonic at elapsed=%llu",
		      (unsigned long long)h, (unsigned long long)e);
		prev = v;
	}
}

static void test_overflow(void)
{
	__u64 h = 10 * NSEC_PER_SEC;
	__u64 huge = 1000 * h;
	double max_score = (double)h / M_LN2 * 100;
	double max_mult = ldexp(1, DECAY_MAX_SHIFT + 1);

	CHECK(decay_scale_up(DECAY_MAX_INPUT, huge, h) < SCORE_LIMIT,
	      "largest charge overflows");
	CHECK(decay_scale_up(~0ULL, huge, h) < SCORE_LIMIT,
	      "clamped input overflows");
	CHECK(decay_scale_up(10 * NSEC_PER_SEC, huge, h) < SCORE_LIMIT,
	      "largest B overflows");
	printf("worst-case key at h=10s: 2^%.1f (limit 2^62)\n",
	       log2(max_score * max_mult));
	CHECK(max_score * max_mult < (double)SCORE_LIMIT,
	      "worst-case decayed score overflows");
}

static void test_shift_gens(void)
{
	__u64 s = 0x123456789abcdefULL;

	CHECK(decay_shift_gens(s, 0) == s, "n=0 changed score");
	CHECK(decay_shift_gens(s, 1) == s >> GEN_SHIFT, "n=1 wrong");
	CHECK(decay_shift_gens(s, 2) == s >> (2 * GEN_SHIFT), "n=2 wrong");
	CHECK(decay_shift_gens(s, 64 / GEN_SHIFT) == 0, "full shift not 0");
	CHECK(decay_shift_gens(s, 1000) == 0, "large n not 0");
}

int main(void)
{
	test_precision(NSEC_PER_MSEC);
	test_precision(NSEC_PER_SEC);
	test_precision(10 * NSEC_PER_SEC);
	test_monotonic(NSEC_PER_MSEC);
	test_monotonic(10 * NSEC_PER_SEC);
	test_overflow();
	test_shift_gens();

	if (failures) {
		printf("DECAY TEST FAILED (%d)\n", failures);
		return 1;
	}
	printf("DECAY TEST PASSED\n");
	return 0;
}
