#include <scx/common.bpf.h>

char _license[] SEC("license") = "GPL";

#define ALAS_DSQ    0
#define PRINT_EVERY 1000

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

/* Largest vtime of any task that has started running. */
static u64 vtime_now;
static u64 nr_running_calls;

void BPF_STRUCT_OPS(alas_enqueue, struct task_struct *p, u64 enq_flags)
{
	u64 vtime = p->scx.dsq_vtime;

	/* Don't let a task get more than B ahead of the front. */
	if (time_before(vtime, vtime_now - boost_ns))
		vtime = vtime_now - boost_ns;

	scx_bpf_dsq_insert_vtime(p, ALAS_DSQ, slice_ns, vtime, enq_flags);
}

void BPF_STRUCT_OPS(alas_dispatch, s32 cpu, struct task_struct *prev)
{
	scx_bpf_dsq_move_to_local(ALAS_DSQ);
}

void BPF_STRUCT_OPS(alas_running, struct task_struct *p)
{
	u64 n;

	if (time_before(vtime_now, p->scx.dsq_vtime))
		vtime_now = p->scx.dsq_vtime;

	/* Placeholder: charge a full slice up front. */
	p->scx.dsq_vtime += scale_by_task_weight_inverse(p, slice_ns);

	if (!debug)
		return;
	n = __sync_fetch_and_add(&nr_running_calls, 1);
	if (n % PRINT_EVERY == 0)
		bpf_printk("alas: running #%llu pid=%d comm=%s", n, p->pid,
			   p->comm);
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
	       .enqueue		= (void *)alas_enqueue,
	       .dispatch	= (void *)alas_dispatch,
	       .running		= (void *)alas_running,
	       .init		= (void *)alas_init,
	       .exit		= (void *)alas_exit,
	       .name		= "alas");
// clang-format on
