/*
 * HAXM compatibility layer for AEHD (NTVDMx64 support on AMD and Intel)
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#pragma once

#include <ntddk.h>
#include <aehd_main.h>
#include <linux/kvm_host.h>
#include "hax_interface_windows.h"
#include "vcpu_state.h"
#include "defines.h"
#include "hax_interface.h"

#define HAXM_STATS_NR_EXIT	16
#define HAXM_STATS_INTERVAL_S	5

/*
 * Performance counters, reported every HAXM_STATS_INTERVAL_S seconds via
 * DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL) - visible in DebugView
 * with "Capture Kernel" + "Enable Verbose Kernel Output".
 */
struct haxm_vcpu_stats {
	LONGLONG last_report;		/* QPC of the last report, 0 = not started */
	u64 runs;			/* RUN ioctls */
	u64 run_ticks;			/* QPC ticks spent inside them */
	u64 exit[HAXM_STATS_NR_EXIT];	/* by HAX exit status handed to user mode */
	u64 get_regs;
	u64 set_regs;
	u64 interrupts;	/* HAX_VCPU_IOCTL_INTERRUPT */
	u64 kicks;	/* HAX_VCPU_IOCTL_KICKOFF */
	/* snapshots of the KVM/VM counters at the last report */
	struct kvm_vcpu_stat kvm_base;
	ulong zapped_base;
	struct haxm_vm_stats vm_base;
};

struct haxm_vcpu_compat_ctx {
	struct hax_tunnel *tunnel;
	void *io_buffer;
	size_t tunnel_userva;
	size_t io_userva;
	uint32_t exc_bitmap;
	PMDL tunnel_mdl;
	uint32_t last_ex_vec;
	uint32_t last_ex_err;
	struct haxm_vcpu_stats stats;
};

int haxm_compat_ioctl(PDEVICE_OBJECT pDevObj, PIRP pIrp, ULONG ioctl);
void haxm_vcpu_cleanup(PDEVICE_OBJECT pDevObj);
int kvm_vcpu_ioctl_interrupt(struct kvm_vcpu *vcpu, struct kvm_interrupt *irq);
int kvm_vcpu_inject_hax_exception(struct kvm_vcpu *vcpu, u32 vec, u32 err_code, bool has_err);
