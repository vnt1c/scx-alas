/* SPDX-License-Identifier: GPL-2.0 */
/*
 * scx_alas: userspace loader. Loads and attaches the BPF scheduler, then
 * waits until SIGINT/SIGTERM or until the kernel ejects the scheduler.
 */
#include <signal.h>
#include <stdio.h>
#include <unistd.h>
#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <scx/common.h>
#include "scx_alas.bpf.skel.h"

static volatile sig_atomic_t exit_req;

static void sigint_handler(int sig)
{
	exit_req = 1;
}

static int libbpf_print_fn(enum libbpf_print_level level, const char *fmt,
			   va_list args)
{
	if (level == LIBBPF_DEBUG)
		return 0;
	return vfprintf(stderr, fmt, args);
}

int main(int argc, char **argv)
{
	struct scx_alas *skel;
	struct bpf_link *link;
	u64 ecode;

	libbpf_set_print(libbpf_print_fn);
	signal(SIGINT, sigint_handler);
	signal(SIGTERM, sigint_handler);

restart:
	skel = SCX_OPS_OPEN(alas_ops, scx_alas);
	SCX_OPS_LOAD(skel, alas_ops, scx_alas, uei);
	link = SCX_OPS_ATTACH(skel, alas_ops, scx_alas);

	printf("scx_alas: attached, Ctrl-C to exit\n");

	while (!exit_req && !UEI_EXITED(skel, uei))
		sleep(1);

	bpf_link__destroy(link);
	ecode = UEI_REPORT(skel, uei);
	scx_alas__destroy(skel);

	/* The kernel asks for a restart on e.g. CPU hotplug. */
	if (UEI_ECODE_RESTART(ecode))
		goto restart;
	return 0;
}
