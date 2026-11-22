#include <scx/common.bpf.h>

char _license[] SEC("license") = "GPL";

#define ALAS_DSQ    0
#define PRINT_EVERY 1000
#define ENOMEM	    12

#define NSEC_PER_USEC 1000ULL
#define NSEC_PER_MSEC (1000ULL * NSEC_PER_USEC)

/* Set by userspace before load. */
const volatile u64 slice_ns = 20 * NSEC_PER_MSEC;
const volatile u64 half_life_ns = 1000 * NSEC_PER_MSEC;
const volatile u64 tmax_ns = 250 * NSEC_PER_MSEC;
const volatile bool debug;

/* Wakeup head start B, can change while running. */
volatile u64 boost_ns = 20 * NSEC_PER_MSEC;

UEI_DEFINE(uei);

/* Score of the last task to start running; stands in for s_min. */
static u64 vtime_now;
static u64 nr_running_calls;

struct task_ctx {
	u64 score;
	u64 runnable_at;
	u64 started_at;
	u64 enq_at;
	bool is_new;
	bool woke;
};

struct {
	__uint(type, BPF_MAP_TYPE_TASK_STORAGE);
	__uint(map_flags, BPF_F_NO_PREALLOC);
	__type(key, int);
	__type(value, struct task_ctx);
} task_ctxs SEC(".maps");

static struct task_ctx *lookup_task_ctx(struct task_struct *p)
{
	return bpf_task_storage_get(&task_ctxs, p, 0, 0);
}

/* New tasks start at the front; others can be at most B ahead of it. */
static void place_task(struct task_ctx *tctx)
{
	u64 front = vtime_now;
	u64 floor = front - boost_ns;

	if (tctx->is_new) {
		tctx->score = front;
		tctx->is_new = false;
	} else if (time_before(tctx->score, floor)) {
		tctx->score = floor;
	}
	tctx->enq_at = scx_bpf_now();
}

s32 BPF_STRUCT_OPS(alas_select_cpu, struct task_struct *p, s32 prev_cpu,
		   u64 wake_flags)
{
	struct task_ctx *tctx;
	bool is_idle = false;
	s32 cpu;

	cpu = scx_bpf_select_cpu_dfl(p, prev_cpu, wake_flags, &is_idle);
	if (is_idle) {
		tctx = lookup_task_ctx(p);
		if (tctx)
			place_task(tctx);
		scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, slice_ns, 0);
	}
	return cpu;
}

void BPF_STRUCT_OPS(alas_enqueue, struct task_struct *p, u64 enq_flags)
{
	struct task_ctx *tctx = lookup_task_ctx(p);
	u64 vtime = vtime_now;

	if (tctx) {
		place_task(tctx);
		vtime = tctx->score;
	}
	scx_bpf_dsq_insert_vtime(p, ALAS_DSQ, slice_ns, vtime, enq_flags);
}

void BPF_STRUCT_OPS(alas_dispatch, s32 cpu, struct task_struct *prev)
{
	scx_bpf_dsq_move_to_local(ALAS_DSQ);
}

void BPF_STRUCT_OPS(alas_runnable, struct task_struct *p, u64 enq_flags)
{
	struct task_ctx *tctx = lookup_task_ctx(p);

	if (!tctx)
		return;
	tctx->runnable_at = scx_bpf_now();
	tctx->woke = true;
}

void BPF_STRUCT_OPS(alas_running, struct task_struct *p)
{
	struct task_ctx *tctx = lookup_task_ctx(p);
	u64 n;

	if (!tctx)
		return;
	tctx->started_at = scx_bpf_now();
	tctx->woke = false;

	if (time_before(vtime_now, tctx->score))
		vtime_now = tctx->score;

	if (!debug)
		return;
	n = __sync_fetch_and_add(&nr_running_calls, 1);
	if (n % PRINT_EVERY == 0)
		bpf_printk("alas: running #%llu pid=%d score=%llu", n, p->pid,
			   tctx->score);
}

/* Charge the time just run, scaled by weight. */
void BPF_STRUCT_OPS(alas_stopping, struct task_struct *p, bool runnable)
{
	struct task_ctx *tctx = lookup_task_ctx(p);
	u64 now = scx_bpf_now();

	if (!tctx || !tctx->started_at)
		return;
	if (time_before(tctx->started_at, now))
		tctx->score +=
			scale_by_task_weight_inverse(p, now - tctx->started_at);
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
	bpf_printk("alas: init slice=%lluus half_life=%lluus tmax=%lluus",
		   slice_ns / NSEC_PER_USEC, half_life_ns / NSEC_PER_USEC,
		   tmax_ns / NSEC_PER_USEC);
	bpf_printk("alas: init boost=%lluus debug=%d", boost_ns / NSEC_PER_USEC,
		   debug);
	return scx_bpf_create_dsq(ALAS_DSQ, -1);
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
