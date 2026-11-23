#include <scx/common.bpf.h>
#include "decay.h"
#include "hist.h"
#include "scx_alas.h"

char _license[] SEC("license") = "GPL";

#define URGENT_DSQ  2
#define SCAN_MAX    1024
#define PRINT_EVERY 1000
#define ENOMEM	    12

#define NSEC_PER_USEC 1000ULL
#define NSEC_PER_MSEC (1000ULL * NSEC_PER_USEC)

/* Set by userspace before load. */
const volatile u64 slice_ns = 20 * NSEC_PER_MSEC;
const volatile u64 half_life_ns = 1000 * NSEC_PER_MSEC;
const volatile u64 tmax_ns = 250 * NSEC_PER_MSEC;
const volatile u32 nr_cpus = 1;
const volatile bool no_preempt;
/* A running task can't be preempted until it has run this long. */
const volatile u64 preempt_min_ns = 50 * NSEC_PER_USEC;
/* cgroup v2 id whose wakeups also go to target_hist; 0 = none. */
const volatile u64 target_cgid;
const volatile bool debug;

/* Wakeup head start B, can change while running. */
volatile u64 boost_ns = 20 * NSEC_PER_MSEC;

u64 nr_gen_switches;
u64 nr_gen_postponed;
u64 max_wait_ns;
u64 max_scan_ns;
u64 max_scan_tasks;

UEI_DEFINE(uei);

/* Current generation and when generation 0 started. */
static u64 gen;
static u64 gen_base;
/* Score of the last task to start running, per generation slot. */
static u64 front[2];
/* Last time the DSQs were scanned for overdue tasks. */
static u64 last_scan;
/* Kept in memory so the verifier doesn't unroll the scan loop. */
static volatile u32 scan_walked;
static u64 nr_running_calls;

struct task_ctx {
	u64 score;
	u64 gen;
	u64 runnable_at;
	u64 started_at;
	u64 enq_at;
	bool is_new;
	bool woke;
	bool urgent;
	/* Set for a synchronous wakeup; the waker's CPU is not preempted. */
	bool sync_wake;
	s32 waker_cpu;
};

/* What each CPU is running, read by other CPUs to decide on preemption. */
struct cpu_run {
	u64 score;
	u64 gen;
	u64 started_at;
	u64 weight;
	bool valid;
	bool kicked;
};

static struct cpu_run cpu_runs[ALAS_MAX_CPUS];

struct {
	__uint(type, BPF_MAP_TYPE_TASK_STORAGE);
	__uint(map_flags, BPF_F_NO_PREALLOC);
	__type(key, int);
	__type(value, struct task_ctx);
} task_ctxs SEC(".maps");

/* Wakeup latency histogram, one copy per CPU. */
struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, HIST_NR_BUCKETS);
	__type(key, u32);
	__type(value, u64);
} lat_hist SEC(".maps");

/* Same as lat_hist, but only for tasks in the target cgroup. */
struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, HIST_NR_BUCKETS);
	__type(key, u32);
	__type(value, u64);
} target_hist SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, ALAS_NR_STATS);
	__type(key, u32);
	__type(value, u64);
} stats SEC(".maps");

static struct task_ctx *lookup_task_ctx(struct task_struct *p)
{
	return bpf_task_storage_get(&task_ctxs, p, 0, 0);
}

static void stat_inc(u32 idx)
{
	u64 *cnt = bpf_map_lookup_elem(&stats, &idx);

	if (cnt)
		(*cnt)++;
}

static void hist_inc(void *map, u32 idx)
{
	u64 *cnt = bpf_map_lookup_elem(map, &idx);

	if (cnt)
		(*cnt)++;
}

static void record_latency(struct task_struct *p, u64 lat)
{
	u32 idx = hist_bucket(lat);

	hist_inc(&lat_hist, idx);
	if (target_cgid &&
	    BPF_CORE_READ(p, cgroups, dfl_cgrp, kn, id) == target_cgid)
		hist_inc(&target_hist, idx);
}

/* One DSQ per generation parity. */
static u64 gen_dsq(u64 g)
{
	return g & 1;
}

static u64 gen_len(void)
{
	return GEN_SHIFT * half_life_ns;
}

static u64 now_ns(void)
{
	u64 now = scx_bpf_now();

	if (!gen_base)
		__sync_val_compare_and_swap(&gen_base, 0, now);
	return now;
}

static u64 gen_elapsed(u64 now, u64 g)
{
	u64 start = gen_base + g * gen_len();

	return now > start ? now - start : 0;
}

/* Move to a new generation once the older DSQ is empty. */
static void advance_gen(u64 now)
{
	u64 g = gen;
	u64 steps = gen_elapsed(now, g) / gen_len();
	u64 next;

	if (!steps)
		return;
	if (scx_bpf_dsq_nr_queued(gen_dsq(g + 1))) {
		__sync_fetch_and_add(&nr_gen_postponed, 1);
		return;
	}
	if (steps > 1 && scx_bpf_dsq_nr_queued(gen_dsq(g)))
		steps = 1;

	next = g + steps;
	front[gen_dsq(next)] = decay_shift_gens(front[gen_dsq(g)], steps);
	if (__sync_bool_compare_and_swap(&gen, g, next))
		__sync_fetch_and_add(&nr_gen_switches, 1);
}

/* Bring a task's score into generation g's units. */
static void sync_task_gen(struct task_ctx *tctx, u64 g)
{
	if (tctx->gen < g) {
		tctx->score = decay_shift_gens(tctx->score, g - tctx->gen);
		tctx->gen = g;
	}
}

/* New tasks start at the front; others can be at most B ahead of it. */
static void place_task(struct task_ctx *tctx, u64 now, u64 g, bool wakeup)
{
	u64 fr = front[gen_dsq(g)];
	u64 b = decay_scale_up(boost_ns, gen_elapsed(now, g), half_life_ns);
	u64 floor = fr > b ? fr - b : 0;

	sync_task_gen(tctx, g);
	if (tctx->is_new) {
		tctx->score = fr;
		tctx->gen = g;
		tctx->is_new = false;
	} else if (tctx->score < floor) {
		tctx->score = floor;
		if (wakeup)
			stat_inc(ALAS_STAT_CLAMPED);
	}
	if (wakeup)
		stat_inc(ALAS_STAT_WAKEUP);
	tctx->enq_at = now;
}

/* Charge the time run since started_at, scaled by weight and decay. */
static void charge_task(struct task_struct *p, struct task_ctx *tctx, u64 now,
			u64 g)
{
	u64 dt;

	sync_task_gen(tctx, g);
	if (!tctx->started_at || now <= tctx->started_at)
		return;

	dt = scale_by_task_weight_inverse(p, now - tctx->started_at);
	tctx->score += decay_scale_up(dt, gen_elapsed(now, g), half_life_ns);
	tctx->started_at = now;
	if (tctx->score > SCORE_LIMIT)
		scx_bpf_error("alas: score overflow pid=%d score=%llu", p->pid,
			      tctx->score);
}

/* Start a run now and advance the front. */
static void start_run(struct task_ctx *tctx, u64 now, u64 g)
{
	sync_task_gen(tctx, g);
	tctx->started_at = now;
	if (tctx->score > front[gen_dsq(g)])
		front[gen_dsq(g)] = tctx->score;
}

static struct cpu_run *cpu_run_of(s32 cpu)
{
	if (cpu < 0 || cpu >= ALAS_MAX_CPUS)
		return NULL;
	return &cpu_runs[cpu];
}

/* Record that p is now running on this CPU. */
static void set_cpu_run(struct task_struct *p, struct task_ctx *tctx)
{
	struct cpu_run *cr = cpu_run_of(bpf_get_smp_processor_id());

	if (!cr)
		return;
	cr->score = tctx->score;
	cr->gen = tctx->gen;
	cr->started_at = tctx->started_at;
	cr->weight = p->scx.weight ?: 1;
	cr->valid = true;
}

/* Score of the task running on a CPU, including time run so far. */
static u64 cpu_run_key(struct cpu_run *cr, u64 now, u64 g)
{
	u64 key = cr->score;

	if (cr->gen < g)
		key = decay_shift_gens(key, g - cr->gen);
	if (now > cr->started_at)
		key += decay_scale_up((now - cr->started_at) * 100 / cr->weight,
				      gen_elapsed(now, g), half_life_ns);
	return key;
}

#define CPU_WOKEN (~0ULL)

/* Running score on a CPU; 0 if p can't use it, CPU_WOKEN if it was idle. */
static u64 check_cpu(struct task_struct *p, s32 cpu, u64 now, u64 g)
{
	struct cpu_run *cr = cpu_run_of(cpu);

	if (!cr || !bpf_cpumask_test_cpu(cpu, p->cpus_ptr))
		return 0;
	if (!cr->valid) {
		scx_bpf_kick_cpu(cpu, SCX_KICK_IDLE);
		stat_inc(ALAS_STAT_KICK_IDLE);
		return CPU_WOKEN;
	}
	if (preempt_min_ns &&
	    time_before(now, cr->started_at + preempt_min_ns)) {
		stat_inc(ALAS_STAT_PROTECTED);
		return 0;
	}
	return cpu_run_key(cr, now, g);
}

/* Preempt prev or a random CPU if p sorts lower, but never skip_cpu. */
static void try_preempt(struct task_struct *p, u64 key, u64 now, u64 g,
			s32 skip_cpu)
{
	s32 prev_cpu = scx_bpf_task_cpu(p);
	s32 rand_cpu = nr_cpus ? bpf_get_prandom_u32() % nr_cpus : prev_cpu;
	s32 best = prev_cpu;
	struct cpu_run *cr;
	u64 k_prev = 0, k_rand = 0;

	if (skip_cpu >= 0 && (prev_cpu == skip_cpu || rand_cpu == skip_cpu))
		stat_inc(ALAS_STAT_SKIP_WAKER);
	if (prev_cpu != skip_cpu) {
		k_prev = check_cpu(p, prev_cpu, now, g);
		if (k_prev == CPU_WOKEN)
			return;
	}
	if (rand_cpu != prev_cpu && rand_cpu != skip_cpu) {
		k_rand = check_cpu(p, rand_cpu, now, g);
		if (k_rand == CPU_WOKEN)
			return;
	}
	if (k_rand > k_prev) {
		best = rand_cpu;
		k_prev = k_rand;
	}
	if (key < k_prev) {
		cr = cpu_run_of(best);
		if (cr)
			cr->kicked = true;
		scx_bpf_kick_cpu(best, SCX_KICK_PREEMPT);
		stat_inc(ALAS_STAT_KICK_PREEMPT);
	}
}

s32 BPF_STRUCT_OPS(alas_select_cpu, struct task_struct *p, s32 prev_cpu,
		   u64 wake_flags)
{
	struct task_ctx *tctx = lookup_task_ctx(p);
	bool is_idle = false;
	s32 cpu;

	if (tctx) {
		tctx->sync_wake = wake_flags & SCX_WAKE_SYNC;
		tctx->waker_cpu = bpf_get_smp_processor_id();
	}
	cpu = scx_bpf_select_cpu_dfl(p, prev_cpu, wake_flags, &is_idle);
	if (is_idle) {
		if (tctx)
			place_task(tctx, now_ns(), gen, true);
		scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, slice_ns, 0);
		stat_inc(ALAS_STAT_DIRECT);
	}
	return cpu;
}

void BPF_STRUCT_OPS(alas_enqueue, struct task_struct *p, u64 enq_flags)
{
	struct task_ctx *tctx = lookup_task_ctx(p);
	u64 now = now_ns();
	u64 g = gen;
	u64 vtime = front[gen_dsq(g)];
	s32 skip_cpu = -1;

	if (tctx) {
		if (tctx->sync_wake)
			skip_cpu = tctx->waker_cpu;
		tctx->sync_wake = false;
		place_task(tctx, now, g, enq_flags & SCX_ENQ_WAKEUP);
		vtime = tctx->score;
	}
	scx_bpf_dsq_insert_vtime(p, gen_dsq(g), slice_ns, vtime, enq_flags);
	stat_inc(ALAS_STAT_ENQUEUE);

	if (!no_preempt && (enq_flags & SCX_ENQ_WAKEUP))
		try_preempt(p, vtime, now, g, skip_cpu);
}

/* Move tasks that have waited at least T_max to the URGENT DSQ. */
static u32 scan_dsq(u64 dsq_id, u64 now)
{
	struct task_struct *p;
	struct task_ctx *tctx;
	u32 n;

	scan_walked = 0;
	bpf_for_each(scx_dsq, p, dsq_id, 0)
	{
		if (++scan_walked > SCAN_MAX)
			break;
		tctx = lookup_task_ctx(p);
		if (!tctx || !tctx->enq_at ||
		    time_before(now, tctx->enq_at + tmax_ns))
			continue;
		tctx->urgent = true;
		if (scx_bpf_dsq_move(BPF_FOR_EACH_ITER, p, URGENT_DSQ, 0))
			stat_inc(ALAS_STAT_URGENT);
		else
			tctx->urgent = false;
	}
	n = scan_walked;
	return n > SCAN_MAX ? SCAN_MAX : n;
}

/* Scan at most once every T_max / 2, on one CPU at a time. */
static void scan_overdue(u64 now)
{
	u64 last = last_scan;
	u64 t0, dt;
	u32 n;

	if (time_before(now, last + tmax_ns / 2))
		return;

	if (!__sync_bool_compare_and_swap(&last_scan, last, now))
		return;
	t0 = bpf_ktime_get_ns();
	n = scan_dsq(gen_dsq(0), now) + scan_dsq(gen_dsq(1), now);
	dt = bpf_ktime_get_ns() - t0;
	if (dt > max_scan_ns)
		max_scan_ns = dt;
	if (n > max_scan_tasks)
		max_scan_tasks = n;
}

/* Run overdue tasks first, then the lowest of prev and the two DSQ heads. */
void BPF_STRUCT_OPS(alas_dispatch, s32 cpu, struct task_struct *prev)
{
	struct task_struct *cur_p, *old_p;
	struct task_ctx *tctx;
	u64 now = now_ns();
	struct cpu_run *cr = cpu_run_of(cpu);
	u64 g, cur, old, head = ~0ULL;
	bool old_first, kicked = false;

	if (cr) {
		kicked = cr->kicked;
		cr->kicked = false;
	}
	stat_inc(ALAS_STAT_DISPATCH);
	advance_gen(now);
	scan_overdue(now);
	if (scx_bpf_dsq_move_to_local(URGENT_DSQ))
		return;

	g = gen;
	cur = gen_dsq(g);
	old = gen_dsq(g + 1);

	cur_p = __COMPAT_scx_bpf_dsq_peek(cur);
	old_p = __COMPAT_scx_bpf_dsq_peek(old);
	old_first =
		old_p && (!cur_p || decay_shift_gens(old_p->scx.dsq_vtime, 1) <=
					    cur_p->scx.dsq_vtime);
	if (old_first)
		head = decay_shift_gens(old_p->scx.dsq_vtime, 1);
	else if (cur_p)
		head = cur_p->scx.dsq_vtime;

	if (prev && (prev->scx.flags & SCX_TASK_QUEUED)) {
		tctx = lookup_task_ctx(prev);
		if (tctx) {
			charge_task(prev, tctx, now, g);
			if (tctx->score <= head) {
				start_run(tctx, now, g);
				set_cpu_run(prev, tctx);
				scx_bpf_task_set_slice(prev, slice_ns);
				stat_inc(ALAS_STAT_KEEP_PREV);
				if (kicked)
					stat_inc(ALAS_STAT_KICK_WASTED);
				return;
			}
		}
	}

	if (old_first && scx_bpf_dsq_move_to_local(old))
		return;
	if (!scx_bpf_dsq_move_to_local(cur))
		scx_bpf_dsq_move_to_local(old);
}

void BPF_STRUCT_OPS(alas_runnable, struct task_struct *p, u64 enq_flags)
{
	struct task_ctx *tctx = lookup_task_ctx(p);

	if (!tctx)
		return;
	tctx->woke = enq_flags & SCX_ENQ_WAKEUP;
	if (tctx->woke)
		tctx->runnable_at = bpf_ktime_get_ns();
}

void BPF_STRUCT_OPS(alas_running, struct task_struct *p)
{
	struct task_ctx *tctx = lookup_task_ctx(p);
	u64 now = now_ns();
	u64 g = gen;
	u64 n;

	if (!tctx)
		return;

	if (tctx->enq_at) {
		if (now > tctx->enq_at && now - tctx->enq_at > max_wait_ns)
			max_wait_ns = now - tctx->enq_at;
		tctx->enq_at = 0;
	}

	/* Rescued tasks don't move the front. */
	if (tctx->urgent) {
		tctx->urgent = false;
		sync_task_gen(tctx, g);
		tctx->started_at = now;
	} else {
		start_run(tctx, now, g);
	}
	set_cpu_run(p, tctx);
	if (tctx->woke) {
		record_latency(p, bpf_ktime_get_ns() - tctx->runnable_at);
		tctx->woke = false;
	}

	if (!debug)
		return;
	n = __sync_fetch_and_add(&nr_running_calls, 1);
	if (n % PRINT_EVERY == 0)
		bpf_printk("alas: gen=%llu switches=%llu postponed=%llu", g,
			   nr_gen_switches, nr_gen_postponed);
}

void BPF_STRUCT_OPS(alas_stopping, struct task_struct *p, bool runnable)
{
	struct task_ctx *tctx = lookup_task_ctx(p);
	struct cpu_run *cr = cpu_run_of(bpf_get_smp_processor_id());
	u64 now = now_ns();

	if (cr)
		cr->valid = false;
	advance_gen(now);
	if (!tctx)
		return;
	charge_task(p, tctx, now, gen);
	tctx->started_at = 0;
}

s32 BPF_STRUCT_OPS(alas_init_task, struct task_struct *p,
		   struct scx_init_task_args *args)
{
	struct task_ctx *tctx;

	tctx = bpf_task_storage_get(&task_ctxs, p, 0,
				    BPF_LOCAL_STORAGE_GET_F_CREATE);
	if (!tctx)
		return -ENOMEM;
	tctx->is_new = true;
	return 0;
}

s32 BPF_STRUCT_OPS_SLEEPABLE(alas_init)
{
	s32 ret;

	bpf_printk("alas: init slice=%lluus half_life=%lluus tmax=%lluus",
		   slice_ns / NSEC_PER_USEC, half_life_ns / NSEC_PER_USEC,
		   tmax_ns / NSEC_PER_USEC);
	bpf_printk("alas: init boost=%lluus debug=%d", boost_ns / NSEC_PER_USEC,
		   debug);

	ret = scx_bpf_create_dsq(gen_dsq(0), -1);
	if (ret)
		return ret;
	ret = scx_bpf_create_dsq(gen_dsq(1), -1);
	if (ret)
		return ret;
	return scx_bpf_create_dsq(URGENT_DSQ, -1);
}

void BPF_STRUCT_OPS(alas_exit, struct scx_exit_info *ei)
{
	UEI_RECORD(uei, ei);
}

// clang-format off
SCX_OPS_DEFINE(alas_ops,
	       .select_cpu	= (void *)alas_select_cpu,
	       .enqueue		= (void *)alas_enqueue,
	       .dispatch	= (void *)alas_dispatch,
	       .runnable	= (void *)alas_runnable,
	       .running		= (void *)alas_running,
	       .stopping	= (void *)alas_stopping,
	       .init_task	= (void *)alas_init_task,
	       .init		= (void *)alas_init,
	       .exit		= (void *)alas_exit,
	       .name		= "alas");
// clang-format on
