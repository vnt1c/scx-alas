#ifndef __SCX_ALAS_H
#define __SCX_ALAS_H

/* Per-CPU counters, shared by the BPF side and the loader. */
enum alas_stat {
	ALAS_STAT_ENQUEUE,
	ALAS_STAT_DISPATCH,
	ALAS_STAT_DIRECT,
	ALAS_STAT_KEEP_PREV,
	ALAS_STAT_URGENT,
	ALAS_NR_STATS,
};

#endif
