#ifndef __ALAS_DECAY_H
#define __ALAS_DECAY_H

/* Half-lives per generation; scores shift right by this on a switch. */
#define GEN_SHIFT 16
/* Cap on the multiplier's whole-number shift if a switch is late. */
#define DECAY_MAX_SHIFT	 (GEN_SHIFT + 2)
#define DECAY_TABLE_BITS 6
#define DECAY_TABLE_SIZE (1 << DECAY_TABLE_BITS)
#define DECAY_Q_SHIFT	 16
/* Largest value decay_scale_up() accepts. */
#define DECAY_MAX_INPUT ((1ULL << 40) - 1)
/* Scores above this are treated as overflow. */
#define SCORE_LIMIT (1ULL << 62)

/* round(2^16 * 2^(i/64)) for i = 0..64. */
static const __u32 decay_table[DECAY_TABLE_SIZE + 1] = {
	65536,	66250,	66971,	67700,	68438,	69183,	69936,	70698,	71468,
	72246,	73032,	73828,	74632,	75444,	76266,	77096,	77936,	78785,
	79642,	80510,	81386,	82273,	83169,	84074,	84990,	85915,	86851,
	87796,	88752,	89719,	90696,	91684,	92682,	93691,	94711,	95743,
	96785,	97839,	98905,	99982,	101070, 102171, 103283, 104408, 105545,
	106694, 107856, 109031, 110218, 111418, 112631, 113858, 115098, 116351,
	117618, 118899, 120194, 121502, 122825, 124163, 125515, 126882, 128263,
	129660, 131072,
};

/* 2^(elapsed / h) split into a Q16 mantissa and a left shift. */
static inline __u64 decay_mult_q16(__u64 elapsed, __u64 h, __u32 *shift)
{
	__u64 n = elapsed / h;
	__u64 pos = ((elapsed % h) << (DECAY_TABLE_BITS + 16)) / h;
	__u32 i = (pos >> 16) & (DECAY_TABLE_SIZE - 1);
	__u64 f = pos & 0xffff;
	__u64 lo = decay_table[i];
	__u64 hi = decay_table[i + 1];

	if (n > DECAY_MAX_SHIFT)
		n = DECAY_MAX_SHIFT;
	*shift = n;
	return lo + (((hi - lo) * f) >> 16);
}

/* value * 2^(elapsed / h). */
static inline __u64 decay_scale_up(__u64 value, __u64 elapsed, __u64 h)
{
	__u32 shift;
	__u64 m = decay_mult_q16(elapsed, h, &shift);

	if (value > DECAY_MAX_INPUT)
		value = DECAY_MAX_INPUT;
	return ((value * m) >> DECAY_Q_SHIFT) << shift;
}

/* Score scaled down by n generations. */
static inline __u64 decay_shift_gens(__u64 score, __u64 n)
{
	if (n >= 64 / GEN_SHIFT)
		return 0;
	return score >> (n * GEN_SHIFT);
}

#endif
