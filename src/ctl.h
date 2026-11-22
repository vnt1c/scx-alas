#ifndef __ALAS_CTL_H
#define __ALAS_CTL_H

#include <stdbool.h>

/* AIMD controller for B, run in userspace once per window. */
struct ctl_params {
	double target_us;
	double low;
	double alpha;
	double factor;
	__u64 step_ns;
	__u64 min_ns;
	__u64 max_ns;
	__u64 min_samples;
	unsigned int max_wait_ticks;
};

struct ctl_state {
	double smoothed_us;
	bool have_smoothed;
	__u64 boost_ns;
	unsigned int waited_ticks;
};

enum ctl_action {
	CTL_WAIT,
	CTL_SPARSE,
	CTL_UP,
	CTL_DOWN,
	CTL_HOLD,
	NR_CTL_ACTIONS,
};

static const char *const ctl_action_names[NR_CTL_ACTIONS] = {
	"wait", "sparse", "up", "down", "hold",
};

static inline void ctl_init(const struct ctl_params *p, struct ctl_state *s,
			    __u64 boost_ns)
{
	s->smoothed_us = 0;
	s->have_smoothed = false;
	s->waited_ticks = 0;
	if (boost_ns < p->min_ns)
		boost_ns = p->min_ns;
	if (boost_ns > p->max_ns)
		boost_ns = p->max_ns;
	s->boost_ns = boost_ns;
}

/* One tick; CTL_WAIT keeps gathering samples, anything else uses them. */
static inline enum ctl_action ctl_step(const struct ctl_params *p,
				       struct ctl_state *s, __u64 samples,
				       double p99_us)
{
	__u64 b;

	if (samples < p->min_samples) {
		if (++s->waited_ticks < p->max_wait_ticks)
			return CTL_WAIT;
		s->waited_ticks = 0;
		return CTL_SPARSE;
	}
	s->waited_ticks = 0;

	if (s->have_smoothed)
		s->smoothed_us =
			p->alpha * p99_us + (1 - p->alpha) * s->smoothed_us;
	else
		s->smoothed_us = p99_us;
	s->have_smoothed = true;

	if (s->smoothed_us > p->target_us) {
		b = s->boost_ns + p->step_ns;
		s->boost_ns = b > p->max_ns ? p->max_ns : b;
		return CTL_UP;
	}
	if (s->smoothed_us < p->low * p->target_us) {
		b = (__u64)(s->boost_ns * p->factor);
		s->boost_ns = b < p->min_ns ? p->min_ns : b;
		return CTL_DOWN;
	}
	return CTL_HOLD;
}

#endif
