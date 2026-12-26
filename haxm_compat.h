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

struct haxm_vcpu_compat_ctx {
	struct hax_tunnel *tunnel;
	void *io_buffer;
	size_t tunnel_userva;
	size_t io_userva;
	uint32_t exc_bitmap;
	PMDL tunnel_mdl;
	uint32_t last_ex_vec;
	uint32_t last_ex_err;
};

int haxm_compat_ioctl(PDEVICE_OBJECT pDevObj, PIRP pIrp, ULONG ioctl);
void haxm_vcpu_cleanup(PDEVICE_OBJECT pDevObj);
int kvm_vcpu_ioctl_interrupt(struct kvm_vcpu *vcpu, struct kvm_interrupt *irq);
int kvm_vcpu_inject_hax_exception(struct kvm_vcpu *vcpu, u32 vec, u32 err_code, bool has_err);
