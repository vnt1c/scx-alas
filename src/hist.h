#ifndef __ALAS_HIST_H
#define __ALAS_HIST_H

/* Latency histogram in ns: 8 buckets per power of two, ~1us to ~2s. */
#define HIST_SUB_BITS	3
#define HIST_SUBS	(1 << HIST_SUB_BITS)
#define HIST_MIN_SHIFT	10
#define HIST_MAX_SHIFT	31
#define HIST_NR_BUCKETS ((HIST_MAX_SHIFT - HIST_MIN_SHIFT) * HIST_SUBS + 2)

/* Index of the highest set bit; v must be non-zero. */
static inline __u32 hist_msb(__u64 v)
{
	__u32 r = 0;

	if (v >> 32) {
		v >>= 32;
		r += 32;
	}
	if (v >> 16) {
		v >>= 16;
		r += 16;
	}
	if (v >> 8) {
		v >>= 8;
		r += 8;
	}
	if (v >> 4) {
		v >>= 4;
		r += 4;
	}
	if (v >> 2) {
		v >>= 2;
		r += 2;
	}
	if (v >> 1)
		r += 1;
	return r;
}

static inline __u32 hist_bucket(__u64 v)
{
	__u32 k;

	if (v < (1ULL << HIST_MIN_SHIFT))
		return 0;
	if (v >= (1ULL << HIST_MAX_SHIFT))
		return HIST_NR_BUCKETS - 1;
	k = hist_msb(v);
	return 1 + (k - HIST_MIN_SHIFT) * HIST_SUBS +
	       ((v >> (k - HIST_SUB_BITS)) & (HIST_SUBS - 1));
}

#ifndef __bpf__

/* Lowest value in a bucket. */
static inline __u64 hist_bucket_lo(__u32 idx)
{
	__u32 k, sub;

	if (idx == 0)
		return 0;
	if (idx >= HIST_NR_BUCKETS - 1)
		return 1ULL << HIST_MAX_SHIFT;
	k = (idx - 1) / HIST_SUBS + HIST_MIN_SHIFT;
	sub = (idx - 1) % HIST_SUBS;
	return (__u64)(HIST_SUBS + sub) << (k - HIST_SUB_BITS);
}

/* One past the highest value in a bucket; the overflow bucket has no end. */
static inline __u64 hist_bucket_hi(__u32 idx)
{
	if (idx >= HIST_NR_BUCKETS - 1)
		return 1ULL << HIST_MAX_SHIFT;
	return hist_bucket_lo(idx + 1);
}

static inline __u64 hist_total(const __u64 *counts)
{
	__u64 total = 0;

	for (__u32 i = 0; i < HIST_NR_BUCKETS; i++)
		total += counts[i];
	return total;
}

/* q-th quantile (0..1) in ns, interpolated within its bucket. */
static inline double hist_quantile(const __u64 *counts, double q)
{
	__u64 total = hist_total(counts);
	double rank, cum = 0;

	if (!total)
		return 0;
	rank = q * total;
	for (__u32 i = 0; i < HIST_NR_BUCKETS; i++) {
		double lo, hi;

		if (!counts[i])
			continue;
		if (cum + counts[i] < rank) {
			cum += counts[i];
			continue;
		}
		lo = hist_bucket_lo(i);
		hi = hist_bucket_hi(i);
		return lo + (hi - lo) * (rank - cum) / counts[i];
	}
	return hist_bucket_lo(HIST_NR_BUCKETS - 1);
}

#endif
#endif
