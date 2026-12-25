// SPDX-License-Identifier: GPL-2.0
/*
 * bcmdhd: send again as soon as a roam has failed
 *
 * The driver holds back all data packets while the firmware tries to move to
 * another access point. The result of the attempt should end that. A failure
 * is reported by WLC_E_ROAM, but the driver turns this event off once it has
 * seen WLC_E_BSSID. So every failed attempt runs into a timeout of three
 * seconds. Nothing is sent until then, and because the driver takes the held
 * queues for unfinished work, its tasklet schedules itself again without a
 * pause and keeps one CPU busy all the time.
 *
 * The firmware also writes the result into its event log, about 25 ms after
 * the start of the attempt. The driver prints that entry. Look at it on the
 * way and call the driver's own timeout handler when the attempt has failed.
 *
 * bcmdhd is a prebuilt vendor module, so this is done with kprobes. If one of
 * the functions is missing or the handler has another type, the driver works as
 * it did before.
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/cfi.h>
#include <linux/kprobes.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>

static bool enabled = true;
module_param(enabled, bool, 0644);
MODULE_PARM_DESC(enabled, "Send again when a roam has failed, not after the driver's timeout");

static unsigned int released;
module_param(released, uint, 0444);
MODULE_PARM_DESC(released, "Number of failed roams that were ended early");

/* The driver's roam_log_cmplt_v1_t, as far as it is needed */
struct bcm_roam_result {
	u32 hdr;
	u32 status;			/* WLC_E_STATUS_*, 0 is success */
};

/* The driver's prcd_event_log_hdr_t, as far as it is needed */
struct bcm_log_hdr {
	u32 other[5];
	struct bcm_roam_result *entry;
};

static void (*bcm_roam_timeout)(unsigned long cfg);
static unsigned long bcm_cfg;		/* set while an attempt is running */

/* The timeout handler expects to run in softirq context, like its timer */
static void bcm_roam_release(struct work_struct *work)
{
	unsigned long cfg = xchg(&bcm_cfg, 0);

	if (!cfg)
		return;

	bcm_roam_timeout(cfg);
	released++;
}

static DECLARE_WORK(bcm_roam_work, bcm_roam_release);

/* wl_notify_roam_prep_status(cfg, ...): an attempt begins */
static int bcm_roam_start(struct kprobe *p, struct pt_regs *regs)
{
	WRITE_ONCE(bcm_cfg, regs_get_kernel_argument(regs, 0));

	return 0;
}

/* pr_roam_cmpl_v1(hdr): the result has arrived */
static int bcm_roam_done(struct kprobe *p, struct pt_regs *regs)
{
	struct bcm_log_hdr *hdr = (void *)regs_get_kernel_argument(regs, 0);
	struct bcm_roam_result *entry;
	u32 status;

	if (get_kernel_nofault(entry, &hdr->entry) ||
	    get_kernel_nofault(status, &entry->status))
		return 0;

	if (!status)
		WRITE_ONCE(bcm_cfg, 0);	/* the driver takes care of it */
	else if (READ_ONCE(enabled) && READ_ONCE(bcm_cfg))
		queue_work(system_bh_wq, &bcm_roam_work);

	return 0;
}

static struct kprobe bcm_start_probe = { .pre_handler = bcm_roam_start };
static struct kprobe bcm_done_probe = { .pre_handler = bcm_roam_done };
static struct module *bcm_module;

/* What the driver's timeout handler has to look like */
static void bcm_timeout_type(unsigned long cfg)
{
}

static bool bcm_attach(struct module *mod)
{
	unsigned long start, done, timeout;

	start = find_kallsyms_symbol_value(mod, "wl_notify_roam_prep_status");
	done = find_kallsyms_symbol_value(mod, "pr_roam_cmpl_v1");
	timeout = find_kallsyms_symbol_value(mod, "wl_roam_timeout");
	if (!start || !done || !timeout)
		return false;

	/* An indirect call to a function of another type is a panic */
	if (cfi_get_func_hash((void *)timeout) !=
	    cfi_get_func_hash(bcm_timeout_type))
		return false;

	bcm_roam_timeout = (void (*)(unsigned long))timeout;

	bcm_start_probe.addr = (kprobe_opcode_t *)start;
	if (register_kprobe(&bcm_start_probe))
		return false;

	bcm_done_probe.addr = (kprobe_opcode_t *)done;
	if (register_kprobe(&bcm_done_probe)) {
		unregister_kprobe(&bcm_start_probe);
		return false;
	}

	return true;
}

static void bcm_detach(void)
{
	unregister_kprobe(&bcm_done_probe);
	unregister_kprobe(&bcm_start_probe);
	cancel_work_sync(&bcm_roam_work);
	bcm_cfg = 0;
}

static int bcm_module_notify(struct notifier_block *nb, unsigned long state,
			     void *data)
{
	struct module *mod = data;

	if (state == MODULE_STATE_LIVE && !bcm_module &&
	    strstarts(mod->name, "bcmdhd")) {
		if (bcm_attach(mod)) {
			bcm_module = mod;
			pr_info("watching %s\n", mod->name);
		} else {
			pr_info("%s is not supported\n", mod->name);
		}
	} else if (state == MODULE_STATE_GOING && mod == bcm_module) {
		bcm_detach();
		bcm_module = NULL;
	}

	return NOTIFY_DONE;
}

static struct notifier_block bcm_module_nb = {
	.notifier_call = bcm_module_notify,
};

static int __init bcm_roam_init(void)
{
	return register_module_notifier(&bcm_module_nb);
}
device_initcall(bcm_roam_init);
