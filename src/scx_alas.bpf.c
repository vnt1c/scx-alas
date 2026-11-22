#include <scx/common.bpf.h>

char _license[] SEC("license") = "GPL";

#define ALAS_DSQ    0
#define PRINT_EVERY 1000

UEI_DEFINE(uei);

/* Largest vtime of any task that has started running. */
static u64 vtime_now;
static u64 nr_running_calls;

void BPF_STRUCT_OPS(alas_enqueue, struct task_struct *p, u64 enq_flags)
{
	u64 vtime = p->scx.dsq_vtime;

	/* Clamp a CPU's vtime to one to at most one slice behind vtime_now.
	 * Prevents long-sleeping tasks from hogging a CPU.*/
	if (time_before(vtime, vtime_now - SCX_SLICE_DFL))
		vtime = vtime_now - SCX_SLICE_DFL;

	scx_bpf_dsq_insert_vtime(p, ALAS_DSQ, SCX_SLICE_DFL, vtime, enq_flags);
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

	/* Charge a full weighted slice up front until ops.stopping() exists. */
	p->scx.dsq_vtime += scale_by_task_weight_inverse(p, SCX_SLICE_DFL);

	n = __sync_fetch_and_add(&nr_running_calls, 1);
	if (n % PRINT_EVERY == 0)
		bpf_printk("alas: running #%llu pid=%d comm=%s", n, p->pid,
			   p->comm);
}

s32 BPF_STRUCT_OPS_SLEEPABLE(alas_init)
{
	bpf_printk("alas: init");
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
