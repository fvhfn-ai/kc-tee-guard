// SPDX-License-Identifier: GPL-2.0-only
// kc_tee_guard: keep Honor rootagent (rootscan.ko) quiescent after temporary root.
//
// Previous version blocked TEEK_InvokeCommand for every command, which made
// rootscan's request_challenge() fail 3 times and drove do_work() into
// root_monitor_finalize() (TEEK_CloseSession/FinalizeContext + timer deletion).
// The vault then started returning NULL.
//
// New approach: let rootscan/EIMA believe each round succeeded, but never let
// them talk to the TEE rootagent or upload scan results:
//   - request_challenge(): stub success (no TEEK cmd2, no challenge config)
//   - feedback_response(): stub success (no TEEK cmd3, no scan upload, no finalize)
//   - send_eima_data():    stub success (no TEEK cmd4/cmd5, no EIMA upload)
// The TEE session opened at boot stays alive and rootscan's timer keeps running.

#include <linux/module.h>
#include <linux/kprobes.h>
#include <linux/kernel.h>
#include <linux/ptrace.h>

static int stub_ok(struct kprobe *p, struct pt_regs *regs, const char *what)
{
	pr_info("kc_guard: %s -> 0\n", what);
	regs->regs[0] = 0;
	instruction_pointer_set(regs, regs->regs[30]);
	return 1;
}

static int req_pre(struct kprobe *p, struct pt_regs *regs)
{
	return stub_ok(p, regs, "request_challenge");
}

static int fb_pre(struct kprobe *p, struct pt_regs *regs)
{
	return stub_ok(p, regs, "feedback_response");
}

static int eima_pre(struct kprobe *p, struct pt_regs *regs)
{
	pr_info("kc_guard: send_eima_data(type=%lu) -> 0\n",
		(unsigned long)regs->regs[0]);
	regs->regs[0] = 0;
	instruction_pointer_set(regs, regs->regs[30]);
	return 1;
}

static struct kprobe kp_req = {
	.symbol_name = "request_challenge",
	.pre_handler = req_pre,
};
static struct kprobe kp_fb = {
	.symbol_name = "feedback_response",
	.pre_handler = fb_pre,
};
static struct kprobe kp_eima = {
	.symbol_name = "send_eima_data",
	.pre_handler = eima_pre,
};

static int __init kc_guard_init(void)
{
	int ret;

	ret = register_kprobe(&kp_req);
	if (ret) {
		pr_err("kc_guard: request_challenge probe failed: %d\n", ret);
		return ret;
	}
	pr_info("kc_guard: hooked request_challenge at %px\n", kp_req.addr);

	ret = register_kprobe(&kp_fb);
	if (ret) {
		pr_err("kc_guard: feedback_response probe failed: %d\n", ret);
		unregister_kprobe(&kp_req);
		return ret;
	}
	pr_info("kc_guard: hooked feedback_response at %px\n", kp_fb.addr);

	ret = register_kprobe(&kp_eima);
	if (ret) {
		pr_err("kc_guard: send_eima_data probe failed: %d\n", ret);
		unregister_kprobe(&kp_fb);
		unregister_kprobe(&kp_req);
		return ret;
	}
	pr_info("kc_guard: hooked send_eima_data at %px\n", kp_eima.addr);

	pr_info("kc_guard: armed (quiet rootagent mode)\n");
	return 0;
}

static void __exit kc_guard_exit(void)
{
	unregister_kprobe(&kp_eima);
	unregister_kprobe(&kp_fb);
	unregister_kprobe(&kp_req);
	pr_info("kc_guard: unhooked\n");
}

module_init(kc_guard_init);
module_exit(kc_guard_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Keep Honor rootagent quiet after temporary root");
