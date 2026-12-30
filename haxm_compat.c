#include <ntddk.h>
#include <aehd_main.h>
#include <ntkrutils.h>
#include <linux/kvm_host.h>
#include <intrin.h>
#include "haxm_compat.h"


//#define MAX_HIGH_SLOTS 9
//#define FIRST_HIGH_SLOT 500

#define MAX_HIGH_SLOTS HAXM_MAX_HIGH_SLOTS
#define FIRST_HIGH_SLOT 416



/* Внешние функции ядра AEHD/KVM из virt/kvm/kvm_main.c и arch/x86/kvm/x86.c */
extern struct kvm *kvm_create_vm(unsigned long type);
extern int kvm_vm_ioctl_set_memory_region(struct kvm *kvm,
					  struct kvm_userspace_memory_region *mem);
extern int kvm_arch_vcpu_ioctl_get_regs(struct kvm_vcpu *vcpu, struct kvm_regs *regs);
extern int kvm_arch_vcpu_ioctl_set_regs(struct kvm_vcpu *vcpu, struct kvm_regs *regs);
extern int kvm_arch_vcpu_ioctl_get_sregs(struct kvm_vcpu *vcpu, struct kvm_sregs *sregs);
extern int kvm_arch_vcpu_ioctl_set_sregs(struct kvm_vcpu *vcpu, struct kvm_sregs *sregs);
extern int kvm_arch_vcpu_set_sregs_delta(struct kvm_vcpu *vcpu, const struct kvm_sregs *cur,
					 struct kvm_sregs *sregs);
extern int kvm_arch_vcpu_ioctl_get_fpu(struct kvm_vcpu *vcpu, struct kvm_fpu *fpu);
extern int kvm_arch_vcpu_ioctl_set_fpu(struct kvm_vcpu *vcpu, struct kvm_fpu *fpu);
extern int kvm_arch_vcpu_ioctl_translate(struct kvm_vcpu *vcpu, struct kvm_translation *tr);
//extern int kvm_vcpu_ioctl_interrupt(struct kvm_vcpu *vcpu, struct kvm_interrupt *irq);
//extern void kvm_queue_interrupt(struct kvm_vcpu *vcpu, u8 vector, bool soft);
extern u64 svm_get_cs_base(struct kvm_vcpu *vcpu);
extern u64 vmx_get_cs_base(struct kvm_vcpu *vcpu);
extern void vmx_set_haxm_excbmp(struct kvm_vcpu *vcpu, u32 bmp);
extern void vmx_acquire(struct kvm_vcpu *vcpu);
extern void vmx_release(struct kvm_vcpu *vcpu);


// прототипы функций
static int hax_set_ram_helper(struct kvm *kvm, u64 pa_start, u64 size, u64 va, u32 flags);

static int haxm_set_region(struct kvm *kvm, struct kvm_userspace_memory_region *region)
{
	kvm->haxm.stats.slot_updates++;
	return kvm_vm_ioctl_set_memory_region(kvm, region);
}

// Переменные
#ifndef RELEASE
int ex_trace_cnt = 0;
#endif

static bool is_amd_cpu(void)
{
	return is_AMD();
}

/* 1. Обработчик уровня главного устройства (\\.\HAXM / AEHD_DEVICE_TOP) */
static int haxm_top_ioctl(PDEVICE_OBJECT pDevObj, PIRP pIrp, ULONG ioctl)
{
	UNREFERENCED_PARAMETER(pDevObj);

	switch (ioctl) {
	case HAX_IOCTL_VERSION: {
		struct hax_module_version ver;
		ver.compat_version = 3;
		ver.cur_version = 4;
		return aehdUpdateReturnBuffer(pIrp, 0, &ver, sizeof(ver));
	}
	case HAX_IOCTL_CAPABILITY: {
		struct hax_capabilityinfo cap;
		RtlZeroMemory(&cap, sizeof(cap));

		// проверка процессора (поддерживаются ветки AMD/Hygon и Intel/VIA/Zhaoxin)
		if (!is_AMD() && !is_Intel()) {
			cap.wstatus = 0; /* Неподдерживаемый CPU — сообщаем клиенту, что драйвер не активен */
			return aehdUpdateReturnBuffer(pIrp, 0, &cap, sizeof(cap));
		}

		cap.wstatus = HAX_CAP_STATUS_WORKING;

		cap.winfo = HAX_CAP_EPT | HAX_CAP_FASTMMIO | HAX_CAP_UG |
			    HAX_CAP_64BIT_RAMBLOCK | HAX_CAP_64BIT_SETRAM |
			    HAX_CAP_TUNNEL_PAGE | HAX_CAP_RAM_FAULTISMMIO |
			    HAX_CAP_MMIO_DONE_EXIT | HAX_CAP_IO_DONE_EXIT;

		cap.mem_quota = 0; /* Без жесткого лимита памяти */
		return aehdUpdateReturnBuffer(pIrp, 0, &cap, sizeof(cap));
	}
	case HAX_IOCTL_SET_MEMLIMIT:
		return 0;

	case HAX_IOCTL_CREATE_VM: {
		struct kvm *kvm;
		uint32_t vm_id;
		NTSTATUS rc;

		// проверка: если процессор не AMD - выход!
//		if (!is_amd_cpu())
		if (!is_AMD() && !is_Intel())
			return -ENODEV;

		kvm = kvm_create_vm(0);
		if (IS_ERR(kvm))
			return PTR_ERR(kvm);

		/* Передаем pHandle = NULL: создастся \Device\AEHD_vmX и \DosDevices\hax_vmXX */
		rc = aehdCreateVMDevice(NULL, kvm->vm_id, -1, kvm);
		if (!NT_SUCCESS(rc)) {
			kvm_put_kvm(kvm);
			return -ENOMEM;
		}

		vm_id = (uint32_t)kvm->vm_id;
		return aehdUpdateReturnBuffer(pIrp, 0, &vm_id, sizeof(vm_id));
	}
	default:
		DbgPrint("HAXM_COMPAT: Unknown TOP ioctl 0x%x\n", ioctl);
		return -EINVAL;
	}
}

/* 2. Обработчик уровня виртуальной машины (\\.\hax_vm00 / AEHD_DEVICE_VM) */
static int haxm_vm_ioctl(PDEVICE_OBJECT pDevObj, PIRP pIrp, ULONG ioctl)
{
	struct aehd_device_extension *devext = pDevObj->DeviceExtension;
	struct kvm *kvm = devext->PrivData;
	void *pin = pIrp->AssociatedIrp.SystemBuffer;

	if (!kvm || kvm->process != IoGetCurrentProcess())
		return -EIO;

	switch (ioctl) {
	case HAX_VM_IOCTL_NOTIFY_QEMU_VERSION:
		return 0;

	case HAX_VM_IOCTL_VCPU_CREATE: {
		uint32_t vcpu_id = *(uint32_t *)pin;
		struct kvm_vcpu *vcpu;
		int r;

		mutex_lock(&kvm->lock);
		if (vcpu_id >= AEHD_MAX_VCPU_ID || kvm->created_vcpus >= AEHD_MAX_VCPUS) {
			mutex_unlock(&kvm->lock);
			return -EINVAL;
		}
		kvm->created_vcpus++;
		mutex_unlock(&kvm->lock);

		vcpu = kvm_arch_vcpu_create(kvm, vcpu_id);
		if (IS_ERR(vcpu)) {
			mutex_lock(&kvm->lock);
			kvm->created_vcpus--;
			mutex_unlock(&kvm->lock);
			return PTR_ERR(vcpu);
		}

		r = kvm_arch_vcpu_setup(vcpu);
		if (r) {
			kvm_arch_vcpu_destroy(vcpu);
			mutex_lock(&kvm->lock);
			kvm->created_vcpus--;
			mutex_unlock(&kvm->lock);
			return r;
		}

		mutex_lock(&kvm->lock);
		kvm_get_kvm(kvm);
		/* Создаст \Device\AEHD_vmX_vcpuY и \DosDevices\hax_vmXX_vcpuYY */
		r = aehdCreateVMDevice(NULL, kvm->vm_id, vcpu_id, vcpu);
		if (!NT_SUCCESS(r)) {
			kvm_put_kvm(kvm);
			mutex_unlock(&kvm->lock);
			kvm_arch_vcpu_destroy(vcpu);
			return -ENOMEM;
		}

		kvm->vcpus[atomic_read(&kvm->online_vcpus)] = vcpu;
		smp_wmb();
		atomic_inc(&kvm->online_vcpus);
		mutex_unlock(&kvm->lock);

		kvm_arch_vcpu_postcreate(vcpu);
		pIrp->IoStatus.Information = 0;
		return 0;
	}

	case HAX_VM_IOCTL_ALLOC_RAM:
	case HAX_VM_IOCTL_ADD_RAMBLOCK:
	case HAX_VM_IOCTL_PROTECT_RAM:
		/* KVM управляет слотами памяти напрямую через SET_RAM / SET_RAM2 */
		return 0;

	case HAX_VM_IOCTL_SET_RAM: {
		struct hax_set_ram_info *info = (struct hax_set_ram_info *)pin;
		int r;

		LARGE_INTEGER t0 = KeQueryPerformanceCounter(NULL);

		mutex_lock(&kvm->lock);
		r = hax_set_ram_helper(kvm, info->pa_start, info->size, info->va, info->flags);
		kvm->haxm.stats.set_ram_calls++;
		kvm->haxm.stats.set_ram_ticks += KeQueryPerformanceCounter(NULL).QuadPart - t0.QuadPart;
		mutex_unlock(&kvm->lock);
		return r;
	}

	case HAX_VM_IOCTL_SET_RAM2: {
		struct hax_set_ram_info2 *info = (struct hax_set_ram_info2 *)pin;
		int r;

		LARGE_INTEGER t0 = KeQueryPerformanceCounter(NULL);

		mutex_lock(&kvm->lock);
		r = hax_set_ram_helper(kvm, info->pa_start, info->size, info->va, info->flags);
		kvm->haxm.stats.set_ram_calls++;
		kvm->haxm.stats.set_ram_ticks += KeQueryPerformanceCounter(NULL).QuadPart - t0.QuadPart;
		mutex_unlock(&kvm->lock);
		return r;
	}

	default:
		DbgPrint("HAXM_COMPAT: Unknown VM ioctl 0x%x\n", ioctl);
		return -EINVAL;
	}
}

/* Вспомогательные функции конвертации сегментных регистров HAXM <-> KVM */
static void haxm_seg_to_kvm(const struct segment_desc_t *hseg, struct kvm_segment *kseg)
{
	kseg->base = hseg->base;
	kseg->limit = hseg->limit;
	kseg->selector = hseg->selector;
	kseg->type = (u8)hseg->type;
	kseg->s = (u8)hseg->desc;
	kseg->dpl = (u8)hseg->dpl;
	kseg->present = (u8)hseg->present;
	kseg->avl = (u8)hseg->available;
	kseg->l = (u8)hseg->long_mode;
	kseg->db = (u8)hseg->operand_size;
	kseg->g = (u8)hseg->granularity;
	kseg->unusable = (u8)hseg->is_null;
	kseg->padding = 0;

	if (is_amd_cpu()) {
		/* Для AMD SVM: обычные сегменты (s == 1) не должны помечаться unusable
		   при нулевом селекторе в Real Mode, а бит Accessed (bit 0 в type) должен быть 1 */
		if (kseg->s) {
			kseg->unusable = 0;
			kseg->present = 1;
			if ((kseg->type & 1) == 0)
				kseg->type |= 1;
		}

		/* Для системных сегментов (TR / LDT, s == 0): если селектор не нулевой или type != 0,
		   сбрасываем unusable, иначе AMD SVM выдаст Shutdown (Triple Fault) в Protected Mode */
		if (!kseg->s && kseg->type != 0) {
			kseg->unusable = 0;
			kseg->present = 1;
		}
	} else {
		/* Для Intel VMX: сохраняем is_null/present как есть, но гарантируем бит Accessed
		   для активных сегментов, иначе VMENTRY отклонит дескриптор */
		if (kseg->s && !kseg->unusable && (kseg->type & 1) == 0)
			kseg->type |= 1;
	}
}

static void kvm_seg_to_haxm(const struct kvm_segment *kseg, struct segment_desc_t *hseg)
{
	RtlZeroMemory(hseg, sizeof(*hseg));
	hseg->base = kseg->base;
	hseg->limit = kseg->limit;
	hseg->selector = kseg->selector;
	hseg->type = kseg->type;
	hseg->desc = kseg->s;
	hseg->dpl = kseg->dpl;
	hseg->present = kseg->present;
	hseg->available = kseg->avl;
	hseg->long_mode = kseg->l;
	hseg->operand_size = kseg->db;
	hseg->granularity = kseg->g;
	hseg->is_null = kseg->unusable;
}

/* Чтение состояния vCPU (KVM -> HAXM vcpu_state_t) */
static int haxm_get_regs(struct kvm_vcpu *vcpu, struct vcpu_state_t *state)
{
	struct kvm_regs kregs;
	struct kvm_sregs ksregs;
	bool intel = !is_amd_cpu();
	int r;

	RtlZeroMemory(&kregs, sizeof(kregs));
	RtlZeroMemory(&ksregs, sizeof(ksregs));

	if (intel)
		vmx_acquire(vcpu);

	r = kvm_arch_vcpu_ioctl_get_regs(vcpu, &kregs);
	if (!r)
		r = kvm_arch_vcpu_ioctl_get_sregs(vcpu, &ksregs);

	if (intel)
		vmx_release(vcpu);

	if (r)
		return r;

	RtlZeroMemory(state, sizeof(*state));
	state->_rax = kregs.rax;
	state->_rbx = kregs.rbx;
	state->_rcx = kregs.rcx;
	state->_rdx = kregs.rdx;
	state->_rsi = kregs.rsi;
	state->_rdi = kregs.rdi;
	state->_rsp = kregs.rsp;
	state->_rbp = kregs.rbp;
	state->_r8  = kregs.r8;
	state->_r9  = kregs.r9;
	state->_r10 = kregs.r10;
	state->_r11 = kregs.r11;
	state->_r12 = kregs.r12;
	state->_r13 = kregs.r13;
	state->_r14 = kregs.r14;
	state->_r15 = kregs.r15;
	state->_rip = kregs.rip;
	state->_rflags = kregs.rflags;

	kvm_seg_to_haxm(&ksregs.cs, &state->_cs);
	kvm_seg_to_haxm(&ksregs.ss, &state->_ss);
	kvm_seg_to_haxm(&ksregs.ds, &state->_ds);
	kvm_seg_to_haxm(&ksregs.es, &state->_es);
	kvm_seg_to_haxm(&ksregs.fs, &state->_fs);
	kvm_seg_to_haxm(&ksregs.gs, &state->_gs);
	kvm_seg_to_haxm(&ksregs.ldt, &state->_ldt);
	kvm_seg_to_haxm(&ksregs.tr, &state->_tr);

	state->_gdt.base = ksregs.gdt.base;
	state->_gdt.limit = ksregs.gdt.limit;
	state->_idt.base = ksregs.idt.base;
	state->_idt.limit = ksregs.idt.limit;

	state->_cr0 = ksregs.cr0;
	state->_cr2 = ksregs.cr2;
	state->_cr3 = ksregs.cr3;
	state->_cr4 = ksregs.cr4;
	state->_efer = (uint32_t)ksregs.efer;

	return 0;
}

/* Запись состояния vCPU (HAXM vcpu_state_t -> KVM) */
static int haxm_set_regs(struct kvm_vcpu *vcpu, const struct vcpu_state_t *state)
{
	struct kvm_regs kregs;
	struct kvm_sregs ksregs, cur;

	bool intel = !is_amd_cpu();
	int r;
#ifndef RELEASE
	if (state->_cr0 & 1) {
		DbgPrint("PM_SET_REGS: cr0=0x%llx cs=0x%x (base=0x%llx db=%u) rip=0x%llx rsp=0x%llx tr=0x%x (type=%u)\n",
		state->_cr0, state->_cs.selector, state->_cs.base, state->_cs.operand_size,
		state->_rip, state->_rsp, state->_tr.selector, state->_tr.type);
	}
#endif
	if (intel)
		vmx_acquire(vcpu);

	/* 1. Сначала читаем текущие sregs, чтобы сохранить apic_base и interrupt_bitmap */
	r = kvm_arch_vcpu_ioctl_get_sregs(vcpu, &ksregs);
	if (r) {
		if (intel)
			vmx_release(vcpu);
		return r;
	}

	RtlZeroMemory(ksregs.interrupt_bitmap, sizeof(ksregs.interrupt_bitmap));
	cur = ksregs;

	haxm_seg_to_kvm(&state->_cs, &ksregs.cs);
	haxm_seg_to_kvm(&state->_ss, &ksregs.ss);
	haxm_seg_to_kvm(&state->_ds, &ksregs.ds);
	haxm_seg_to_kvm(&state->_es, &ksregs.es);
	haxm_seg_to_kvm(&state->_fs, &ksregs.fs);
	haxm_seg_to_kvm(&state->_gs, &ksregs.gs);
	haxm_seg_to_kvm(&state->_ldt, &ksregs.ldt);
	haxm_seg_to_kvm(&state->_tr, &ksregs.tr);

	ksregs.gdt.base = state->_gdt.base;
	ksregs.gdt.limit = state->_gdt.limit;
	ksregs.idt.base = state->_idt.base;
	ksregs.idt.limit = state->_idt.limit;

	ksregs.cr0 = state->_cr0;
	ksregs.cr2 = state->_cr2;
	ksregs.cr3 = state->_cr3;
	ksregs.cr4 = state->_cr4;
	ksregs.efer = state->_efer;

	/* 2. Применяем sregs ПЕРВЫМИ, чтобы включить CR0.PE и 32-битный CS до записи 32-битного RIP */
	/* only touches what NTVDM actually changed; see x86.c */
	r = kvm_arch_vcpu_set_sregs_delta(vcpu, &cur, &ksregs);
	if (r) {
		if (intel)
			vmx_release(vcpu);
		return r;
	}

	/* 3. Записываем регистры общего назначения и 32-битный RIP */
	RtlZeroMemory(&kregs, sizeof(kregs));
	kregs.rax = state->_rax;
	kregs.rbx = state->_rbx;
	kregs.rcx = state->_rcx;
	kregs.rdx = state->_rdx;
	kregs.rsi = state->_rsi;
	kregs.rdi = state->_rdi;
	kregs.rsp = state->_rsp;
	kregs.rbp = state->_rbp;
	kregs.r8  = state->_r8;
	kregs.r9  = state->_r9;
	kregs.r10 = state->_r10;
	kregs.r11 = state->_r11;
	kregs.r12 = state->_r12;
	kregs.r13 = state->_r13;
	kregs.r14 = state->_r14;
	kregs.r15 = state->_r15;
	kregs.rip = state->_rip;
	kregs.rflags = state->_rflags;
	if (intel && !(ksregs.cr0 & 1)) {
		kregs.rflags &= ~(1ULL << 17); /* Intel VMX forbids RFLAGS.VM=1 when CR0.PE=0 */
	}

	r = kvm_arch_vcpu_ioctl_set_regs(vcpu, &kregs);

	if (intel)
		vmx_release(vcpu);

	return r;
}

/* Константы статусов и причин выхода HAXM (из haxmvm.h) */
#define HAX_EXIT_IO             1
#define HAX_EXIT_MMIO           2
#define HAX_EXIT_REALMODE       3
#define HAX_EXIT_INTERRUPT      4
#define HAX_EXIT_UNKNOWN        5
#define HAX_EXIT_HLT            6
#define HAX_EXIT_STATECHANGE    7
#define HAX_EXIT_PAUSED         8
#define HAX_EXIT_FAST_MMIO      9
#define HAX_EXIT_PAGEFAULT      10
#define HAX_EXIT_DEBUG          11
#define HAX_EXIT_NMI            12
#define HAX_EXIT_COALESCED_MMIO 13
#define HAX_EXIT_STRING_MMIO    14
#define HAX_EXIT_TIMER          15
#define HAX_EXIT_MMIO_DONE      16

#define VMX_EXIT_INT_EXCEPTION_NMI 0
#define HAX_EXCEPTION_TYPE         3

/* Внешняя функция из arch/x86/kvm/svm.c и memory mapper из AEHD */
extern void svm_set_haxm_excbmp(struct kvm_vcpu *vcpu, u32 bmp);

/*
 * RUN failures end NTVDM with a bare "HAXM cannot run CPU".  Say why, at
 * error level (visible in DebugView with just "Capture Kernel"); these are
 * fatal for the VM, so a small cap keeps a misbehaving guest from flooding.
 */
static void haxm_report_run_failure(struct kvm_vcpu *vcpu, const char *what, int r)
{
	static LONG reports;
	struct kvm_run *krun = vcpu->run;
	struct kvm_regs kr;
	struct kvm_sregs ksr;

	if (InterlockedIncrement(&reports) > 16)
		return;
	RtlZeroMemory(&kr, sizeof(kr));
	RtlZeroMemory(&ksr, sizeof(ksr));
	kvm_arch_vcpu_ioctl_get_regs(vcpu, &kr);
	kvm_arch_vcpu_ioctl_get_sregs(vcpu, &ksr);
	DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
		   "aehd-haxm vm%llu/%d: %s (r=%d exit_reason=%u suberror=%u data=%llx,%llx) "
		   "cs=%04x base=%llx rip=%llx ss=%04x rsp=%llx rflags=%llx cr0=%llx cr3=%llx "
		   "cr4=%llx efer=%llx last_exc=%u/%x\n",
		   vcpu->kvm->vm_id, vcpu->vcpu_id, what, r, krun->exit_reason,
		   krun->internal.suberror, krun->internal.data[0], krun->internal.data[1],
		   ksr.cs.selector, ksr.cs.base, kr.rip, ksr.ss.selector, kr.rsp, kr.rflags,
		   ksr.cr0, ksr.cr3, ksr.cr4, ksr.efer,
		   vcpu->arch.exception.nr, vcpu->arch.exception.error_code);
}

#define STAT_DELTA(f) (ks->f - st->kvm_base.f)
#define TICKS_MS(t) ((u64)(t) * 1000 / (u64)freq.QuadPart)

/* Print the counters of the last interval (or of the tail on teardown). */
static void haxm_stats_report(struct kvm_vcpu *vcpu, struct haxm_vcpu_stats *st, bool final)
{
	LARGE_INTEGER freq, now;
	struct kvm_vcpu_stat *ks = &vcpu->stat;
	struct haxm_vm_stats *vs = &vcpu->kvm->haxm.stats;
	const u64 *x = st->exit;
	u64 other;

	now = KeQueryPerformanceCounter(&freq);
	if (!st->last_report) {
		st->last_report = now.QuadPart;
		return;
	}
	if (!final && now.QuadPart - st->last_report < freq.QuadPart * HAXM_STATS_INTERVAL_S)
		return;

	other = x[0] + x[HAX_EXIT_MMIO] + x[HAX_EXIT_REALMODE] + x[HAX_EXIT_UNKNOWN] +
		x[HAX_EXIT_STATECHANGE] + x[HAX_EXIT_PAGEFAULT] + x[HAX_EXIT_DEBUG] +
		x[HAX_EXIT_COALESCED_MMIO] + x[HAX_EXIT_TIMER];
	DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_INFO_LEVEL,
		   "aehd-haxm vm%llu/%d %llums: runs=%llu in_run=%llums | io=%llu mmio=%llu "
		   "exc=%llu intr=%llu hlt=%llu paused=%llu strmmio=%llu mmiodone=%llu other=%llu | "
		   "getregs=%llu setregs=%llu\n",
		   vcpu->kvm->vm_id, vcpu->vcpu_id, TICKS_MS(now.QuadPart - st->last_report),
		   st->runs, TICKS_MS(st->run_ticks), x[HAX_EXIT_IO], x[HAX_EXIT_FAST_MMIO],
		   x[HAX_EXIT_NMI], x[HAX_EXIT_INTERRUPT], x[HAX_EXIT_HLT], x[HAX_EXIT_PAUSED],
		   x[HAX_EXIT_STRING_MMIO], x[HAX_EXIT_MMIO_DONE], other,
		   st->get_regs, st->set_regs);
	DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_INFO_LEVEL,
		   "aehd-haxm vm%llu/%d kvm: exits=%llu pf_fixed=%llu emul=%llu tlb_flush=%llu "
		   "host_reload=%llu zapped=%lu | set_ram=%llu (%llums) slot_updates=%llu\n",
		   vcpu->kvm->vm_id, vcpu->vcpu_id, STAT_DELTA(exits), STAT_DELTA(pf_fixed),
		   STAT_DELTA(insn_emulation), STAT_DELTA(tlb_flush), STAT_DELTA(host_state_reload),
		   vcpu->kvm->stat.mmu_shadow_zapped - st->zapped_base,
		   vs->set_ram_calls - st->vm_base.set_ram_calls,
		   TICKS_MS(vs->set_ram_ticks - st->vm_base.set_ram_ticks),
		   vs->slot_updates - st->vm_base.slot_updates);

		if (!final && (!vcpu->thread || vcpu->thread == PsGetCurrentThread())) {
		/*
		 * Where the guest is: a hang shows as the same CS:EIP every 5 s.
		 * Called on the vCPU thread between two RUNs, so reading is safe.
		 * No report at all while NTVDM runs means its CPU thread is blocked
		 * in user mode.
		 */
		struct kvm_regs kr;
		struct kvm_sregs ksr;
		u8 code[12];


		kvm_arch_vcpu_ioctl_get_regs(vcpu, &kr);
		kvm_arch_vcpu_ioctl_get_sregs(vcpu, &ksr);
		RtlZeroMemory(code, sizeof(code));
		kvm_read_guest(vcpu->kvm, ksr.cs.base + kr.rip, code, sizeof(code));
		DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_INFO_LEVEL,
			   "aehd-haxm vm%llu/%d guest: cs=%04x eip=%llx flags=%llx cr0=%llx | irq_inj=%llu "
			   "kicks=%llu irq_pending=%d/%x req_win=%u ready=%u if_flag=%u\n",
			   vcpu->kvm->vm_id, vcpu->vcpu_id, ksr.cs.selector, kr.rip, kr.rflags, ksr.cr0,
			   st->interrupts, st->kicks, vcpu->arch.interrupt.pending, vcpu->arch.interrupt.nr,
			   vcpu->run->request_interrupt_window, vcpu->run->ready_for_interrupt_injection,
			   vcpu->run->if_flag);
		DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_INFO_LEVEL,
			   "aehd-haxm vm%llu/%d code: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x "
			   "| ax=%llx bx=%llx cx=%llx dx=%llx si=%llx di=%llx sp=%llx ds=%04x es=%04x ss=%04x\n",
			   vcpu->kvm->vm_id, vcpu->vcpu_id, code[0], code[1], code[2], code[3], code[4],
			   code[5], code[6], code[7], code[8], code[9], code[10], code[11],
			   kr.rax, kr.rbx, kr.rcx, kr.rdx, kr.rsi, kr.rdi, kr.rsp,
			   ksr.ds.selector, ksr.es.selector, ksr.ss.selector);
	}

	st->last_report = now.QuadPart;
	st->runs = st->run_ticks = st->get_regs = st->set_regs = 0;
	st->interrupts = st->kicks = 0;
	RtlZeroMemory(st->exit, sizeof(st->exit));
	st->kvm_base = *ks;
	st->zapped_base = vcpu->kvm->stat.mmu_shadow_zapped;
	st->vm_base = *vs;
}

#undef STAT_DELTA
#undef TICKS_MS

/* Получить или создать контекст туннеля для vCPU */
static struct haxm_vcpu_compat_ctx *haxm_get_vcpu_ctx(struct aehd_device_extension *devext)
{
	struct haxm_vcpu_compat_ctx *ctx = devext->HaxmPrivData;
	if (!ctx) {
		ctx = ExAllocatePoolWithTag(NonPagedPool, sizeof(*ctx), AEHD_POOL_TAG);
		if (ctx) {
			RtlZeroMemory(ctx, sizeof(*ctx));
			devext->HaxmPrivData = ctx;
		}
	}
	return ctx;
}

/* 3. Обработчик уровня виртуального процессора (\\.\hax_vm00_vcpu00 / AEHD_DEVICE_VCPU) */
static int haxm_vcpu_ioctl(PDEVICE_OBJECT pDevObj, PIRP pIrp, ULONG ioctl)
{
	struct aehd_device_extension *devext = pDevObj->DeviceExtension;
	struct kvm_vcpu *vcpu = devext->PrivData;
	struct haxm_vcpu_compat_ctx *ctx;
	void *pin = pIrp->AssociatedIrp.SystemBuffer;
	int r = 0;


	if (!vcpu || vcpu->kvm->process != IoGetCurrentProcess())
		return -EIO;

	ctx = haxm_get_vcpu_ctx(devext);
	if (!ctx)
		return -ENOMEM;

// для отладки
#ifndef RELEASE
	static int run_seq = 0;

	if (ioctl == HAX_VCPU_IOCTL_SETUP_TUNNEL)
		run_seq = 0;
//#ifndef RELEASE
	if (run_seq < 40) {
		run_seq++;
		DbgPrint("VCPU_SEQ #%d: ioctl=0x%x\n", run_seq, ioctl);
	}
#endif
	switch (ioctl) {

	case HAX_VCPU_IOCTL_SETUP_TUNNEL: {
		struct hax_tunnel_info info;

		if (!ctx->tunnel) {
			void *kmem = ExAllocatePoolWithTag(NonPagedPool, 2 * PAGE_SIZE, AEHD_POOL_TAG);
			if (!kmem)
				return -ENOMEM;
			RtlZeroMemory(kmem, 2 * PAGE_SIZE);

			PMDL mdl = IoAllocateMdl(kmem, 2 * PAGE_SIZE, FALSE, FALSE, NULL);
			if (!mdl) {
				ExFreePoolWithTag(kmem, AEHD_POOL_TAG);
				return -ENOMEM;
			}
			MmBuildMdlForNonPagedPool(mdl);

			PVOID uva = NULL;
			__try {
				uva = MmMapLockedPagesSpecifyCache(mdl, UserMode, MmCached,
								   NULL, FALSE, NormalPagePriority);
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				uva = NULL;
			}

			if (!uva) {
				IoFreeMdl(mdl);
				ExFreePoolWithTag(kmem, AEHD_POOL_TAG);
				return -ENOMEM;
			}

			ctx->tunnel_mdl = mdl;
			ctx->tunnel = (struct hax_tunnel *)kmem;
			ctx->io_buffer = (uint8_t *)kmem + PAGE_SIZE;
			ctx->tunnel_userva = (size_t)uva;
			ctx->io_userva = (size_t)uva + PAGE_SIZE;
		}
		vcpu->arch.haxm_mode = true;

		RtlZeroMemory(&info, sizeof(info));
		info.va = ctx->tunnel_userva;
		info.io_va = ctx->io_userva;
		info.size = sizeof(struct hax_tunnel);
		return aehdUpdateReturnBuffer(pIrp, 0, &info, sizeof(info));
	}

	case HAX_VCPU_GET_REGS: {
		struct vcpu_state_t state;
// для отладки		
#ifndef RELEASE
		static int get_regs_cnt = 0;
#endif
		ctx->stats.get_regs++;
		r = haxm_get_regs(vcpu, &state);
		if (r)
			return r;
// для отладки
#ifndef RELEASE
		if (get_regs_cnt < 5) {
			get_regs_cnt++;
			DbgPrint("HAX_GET_REGS #%d: cs=0x%x base=0x%llx rip=0x%llx cr0=0x%llx\n",
				 get_regs_cnt, state._cs.selector, state._cs.base,
				 state._rip, state._cr0);
		}
#endif
		return aehdUpdateReturnBuffer(pIrp, 0, &state, sizeof(state));
	}

	case HAX_VCPU_SET_REGS: {
		struct vcpu_state_t *state = (struct vcpu_state_t *)pin;
		
// для отладки
#ifndef RELEASE
		static int set_regs_cnt = 0;
		if (set_regs_cnt < 5) {
			set_regs_cnt++;
			DbgPrint("HAX_SET_REGS #%d: cs=0x%x base=0x%llx rip=0x%llx cr0=0x%llx\n",
				 set_regs_cnt, state->_cs.selector, state->_cs.base,
				 state->_rip, state->_cr0);
		}
#endif
		ctx->stats.set_regs++;
		return haxm_set_regs(vcpu, state);
	}

	case HAX_VCPU_IOCTL_GET_FPU: {
		struct kvm_fpu kfpu;
		struct fx_layout hfpu;
		r = kvm_arch_vcpu_ioctl_get_fpu(vcpu, &kfpu);
		if (r)
			return r;
		RtlZeroMemory(&hfpu, sizeof(hfpu));
		hfpu.fcw = kfpu.fcw;
		hfpu.fsw = kfpu.fsw;
		hfpu.ftw = kfpu.ftwx;
		hfpu.fop = kfpu.last_opcode;
		hfpu.fpu_ip = kfpu.last_ip;
		hfpu.fpu_dp = kfpu.last_dp;
		hfpu.mxcsr = kfpu.mxcsr;
		RtlCopyMemory(hfpu.st_mm, kfpu.fpr, sizeof(hfpu.st_mm));
		RtlCopyMemory(hfpu.mmx_1, kfpu.xmm, sizeof(hfpu.mmx_1));
		return aehdUpdateReturnBuffer(pIrp, 0, &hfpu, sizeof(hfpu));
	}

	case HAX_VCPU_IOCTL_SET_FPU: {
		struct fx_layout *hfpu = (struct fx_layout *)pin;
		struct kvm_fpu kfpu;
		RtlZeroMemory(&kfpu, sizeof(kfpu));
		kfpu.fcw = hfpu->fcw;
		kfpu.fsw = hfpu->fsw;
		kfpu.ftwx = hfpu->ftw;
		kfpu.last_opcode = hfpu->fop;
		kfpu.last_ip = hfpu->fpu_ip;
		kfpu.last_dp = hfpu->fpu_dp;
		kfpu.mxcsr = hfpu->mxcsr;
		RtlCopyMemory(kfpu.fpr, hfpu->st_mm, sizeof(kfpu.fpr));
		RtlCopyMemory(kfpu.xmm, hfpu->mmx_1, sizeof(kfpu.xmm));
		return kvm_arch_vcpu_ioctl_set_fpu(vcpu, &kfpu);
	}

	case HAX_VCPU_IOCTL_GET_MSRS:
	case HAX_VCPU_IOCTL_SET_MSRS: {
		struct hax_msr_data *msr = (struct hax_msr_data *)pin;
		msr->done = msr->nr_msr;
		return aehdUpdateReturnBuffer(pIrp, 0, msr, sizeof(*msr));
	}

	case HAX_VCPU_IOCTL_INTERRUPT: {
		PIO_STACK_LOCATION irpSp = IoGetCurrentIrpStackLocation(pIrp);
		uint32_t vec = 0;
		struct kvm_interrupt irq;

		if (!pin || irpSp->Parameters.DeviceIoControl.InputBufferLength < sizeof(uint32_t))
			return -EINVAL;

		vec = *(uint32_t *)pin;
#ifndef RELEASE
		if (ex_trace_cnt >= 50 && ex_trace_cnt <= 62) {
			DbgPrint("POST50_IRQ: vec=0x%x old_pending=%d old_nr=0x%x\n",
				 vec, vcpu->arch.interrupt.pending, vcpu->arch.interrupt.nr);
		}
#endif
		irq.irq = vec;
		ctx->stats.interrupts++;
		return kvm_vcpu_ioctl_interrupt(vcpu, &irq);
	}

	case HAX_VCPU_IOCTL_SET_EXCBMP: {
		uint32_t bmp = *(uint32_t *)pin;
		ctx->exc_bitmap = bmp;
		if (is_amd_cpu())
			svm_set_haxm_excbmp(vcpu, bmp);
		else
			vmx_set_haxm_excbmp(vcpu, bmp);
		return 0;
	}

	case HAX_VCPU_IOCTL_VA2GPA: {
		struct kvm_translation tr;
		uint64_t gva = *(uint64_t *)pin;
		uint64_t gpa = 0;

		RtlZeroMemory(&tr, sizeof(tr));
		tr.linear_address = gva;
		r = kvm_arch_vcpu_ioctl_translate(vcpu, &tr);
		if (r)
			return r;
		if (!tr.valid)
			return -EFAULT;

		gpa = tr.physical_address;
		return aehdUpdateReturnBuffer(pIrp, 0, &gpa, sizeof(gpa));
	}

	case HAX_VCPU_IOCTL_KICKOFF:
		/*
		 * NTVDM kicks when a worker thread raised an IRQ while the vCPU
		 * runs, and needs RUN to return so it can arm the interrupt window.
		 * kvm_vcpu_kick() alone only forces a VM exit, after which vcpu_run()
		 * re-enters the guest: the IRQ then waited for an unrelated exit to
		 * user mode, or for the 1 s run timer. user_event_pending makes
		 * vcpu_run() return (AEHD_EXIT_INTR -> HAX_EXIT_PAUSED).
		 */
		vcpu->run->user_event_pending = 1;
		smp_mb();
		InterlockedIncrement64((LONG64 *)&ctx->stats.kicks);	/* worker thread */
		kvm_vcpu_kick(vcpu);
		return 0;
	case HAX_VCPU_IOCTL_RUN: {
		struct hax_tunnel *tun = ctx->tunnel;
		struct kvm_run *krun = vcpu->run;
		LARGE_INTEGER t0;

		if (!tun || !krun)
			return -EINVAL;

		/* account the exit user mode has just handled */
		ctx->stats.exit[tun->_exit_status < HAXM_STATS_NR_EXIT ? tun->_exit_status : 0]++;
		haxm_stats_report(vcpu, &ctx->stats, false);

		/* 1. Если предыдущий выход был чтением из порта (IN), возвращаем данные в KVM */
		if (tun->_exit_status == HAX_EXIT_IO && tun->io._direction == 1) {
			uint32_t bytes = (uint32_t)tun->io._size * (uint32_t)tun->io._count;
			if (bytes > PAGE_SIZE)
				bytes = PAGE_SIZE;
			RtlCopyMemory((uint8_t *)krun + krun->io.data_offset,
				      ctx->io_buffer, bytes);
		}

		/* 2. Если предыдущий выход был чтением из MMIO (direction == 0),
		 * возвращаем прочитанное ntvdm.exe значение из fastmmio->value обратно в krun->mmio.data,
		 * чтобы KVM завершил инструкцию чтения и сдвинул RIP! */
		if (tun->_exit_status == HAX_EXIT_FAST_MMIO) {
			struct hax_fastmmio *fmmio = (struct hax_fastmmio *)ctx->io_buffer;
			if (fmmio->direction == 0 && krun->mmio.len <= 8) {
				RtlCopyMemory(krun->mmio.data, &fmmio->value, krun->mmio.len);
			}
		}

		/* HAX_CAP_MMIO_DONE_EXIT / HAX_CAP_IO_DONE_EXIT: only right after a
		 * FAST_MMIO or a non-string port I/O exit */
		vcpu->arch.haxm_mmio_done = tun->mmio_done_exit &&
			(tun->_exit_status == HAX_EXIT_FAST_MMIO ||
			 (tun->_exit_status == HAX_EXIT_IO && !(tun->io._flags & 1)));
		tun->mmio_done_exit = 0;

		krun->request_interrupt_window = (u8)tun->request_interrupt_window;
		/* never clear a pending kick/run-timer event here, only add to it */
		if (tun->user_event_pending)
			krun->user_event_pending = 1;

		t0 = KeQueryPerformanceCounter(NULL);
		r = kvm_vcpu_fast_ioctl_run(pDevObj);
		ctx->stats.run_ticks += KeQueryPerformanceCounter(NULL).QuadPart - t0.QuadPart;
		ctx->stats.runs++;

		tun->ready_for_interrupt_injection = krun->ready_for_interrupt_injection;
		tun->apic_base = krun->apic_base;

		if (r == -EINTR || r == -EAGAIN) {
			tun->_exit_status = HAX_EXIT_PAUSED;
			return 0;
		}
		if (r < 0) {
// отладка
#ifndef RELEASE
			DbgPrint("HAX_RUN ERR: r=%d\n", r);
#endif
			haxm_report_run_failure(vcpu, "RUN failed", r);
			tun->_exit_status = HAX_EXIT_UNKNOWN;
			return r;
		}

//		ctx->last_ex_vec = 0xFFFFFFFF;

		/*
		 * vcpu_run() returned because user_event_pending was set (KICKOFF or
		 * the periodic run timer): not an error, NTVDM just re-iterates.
		 * This used to be tested as "== 10" below and ended the VM with a
		 * bogus triple fault whenever a guest ran 1 s without other exits.
		 */
		if (krun->exit_reason == AEHD_EXIT_HAXM_MMIO_DONE) {
			tun->_exit_status = HAX_EXIT_MMIO_DONE;
			return 0;
		}

		if (krun->exit_reason == AEHD_EXIT_HAXM_STRING_MMIO) {
			struct hax_string_mmio *sm = (struct hax_string_mmio *)ctx->io_buffer;

			sm->op = krun->haxm_string_mmio.op;
			sm->size = krun->haxm_string_mmio.size;
			sm->df = krun->haxm_string_mmio.df;
			sm->pad = 0;
			sm->count = krun->haxm_string_mmio.count;
			sm->dst_gpa = krun->haxm_string_mmio.dst_gpa;
			sm->src_gpa = krun->haxm_string_mmio.src_gpa;
			sm->value = krun->haxm_string_mmio.value;
			tun->_exit_status = HAX_EXIT_STRING_MMIO;
			return 0;
		}

		if (krun->exit_reason == AEHD_EXIT_HOST_INTR) {
			tun->_exit_status = HAX_EXIT_INTERRUPT;
			return 0;
		}

		if (krun->exit_reason == AEHD_EXIT_INTR) {
			tun->_exit_status = HAX_EXIT_PAUSED;
			return 0;
		}

		if (krun->exit_reason == AEHD_EXIT_SHUTDOWN) {
#ifndef RELEASE
			static int sd_cnt = 0;
			if (sd_cnt < 1) {
				struct kvm_regs kr;
				struct kvm_sregs ksr;
				char msg[96] = { 0 };
				sd_cnt++;
				kvm_arch_vcpu_ioctl_get_regs(vcpu, &kr);
				kvm_arch_vcpu_ioctl_get_sregs(vcpu, &ksr);
				kvm_read_guest(vcpu->kvm, ksr.cs.base + kr.rip + 7, msg, 80);
				msg[80] = '\0';
				DbgPrint("SHUTDOWN MSG: %s\n", msg);
			}
#endif
			haxm_report_run_failure(vcpu, "guest shutdown (triple fault)", 0);
			tun->_exit_status = HAX_EXIT_UNKNOWN;
			return -EFAULT;
		}

		switch (krun->exit_reason) {

		case AEHD_EXIT_EXCEPTION: {
			uint32_t vec = krun->ex.exception & 0xFF;
			uint32_t has_err = (vec == 8 || (vec >= 10 && vec <= 14) || vec == 17) ? (1U << 11) : 0;

			ctx->last_ex_vec = vec;
			ctx->last_ex_err = krun->ex.error_code;

			RtlZeroMemory(ctx->io_buffer, 16);


			if (vec == 6) {
				struct kvm_regs kregs;
				u64 cs_base = is_amd_cpu() ? svm_get_cs_base(vcpu) : vmx_get_cs_base(vcpu);
				u64 rip = vcpu->arch.regs[VCPU_REGS_RIP];
				if (kvm_arch_vcpu_ioctl_get_regs(vcpu, &kregs) == 0)
					rip = kregs.rip;
				u64 lin_addr = cs_base + rip;

				if (vcpu->arch.cr0 & (1ULL << 31)) {
					struct kvm_translation tr;
					RtlZeroMemory(&tr, sizeof(tr));
					tr.linear_address = lin_addr;
					if (kvm_arch_vcpu_ioctl_translate(vcpu, &tr) == 0 && tr.valid)
						lin_addr = tr.physical_address;
				}
				kvm_read_guest(vcpu->kvm, lin_addr, ctx->io_buffer, 4);
			} else {
				struct kvm_regs kregs;
				struct kvm_sregs ksregs;

				if (kvm_arch_vcpu_ioctl_get_regs(vcpu, &kregs) == 0 &&
				    kvm_arch_vcpu_ioctl_get_sregs(vcpu, &ksregs) == 0) {
					u64 lin_addr = ksregs.cs.base + kregs.rip;

					if (ksregs.cr0 & (1ULL << 31)) {
						struct kvm_translation tr;
						RtlZeroMemory(&tr, sizeof(tr));
						tr.linear_address = lin_addr;
						if (kvm_arch_vcpu_ioctl_translate(vcpu, &tr) == 0 && tr.valid)
							lin_addr = tr.physical_address;
					}
					kvm_read_guest(vcpu->kvm, lin_addr, ctx->io_buffer, 16);
				}
			}

			tun->_exit_status = HAX_EXIT_NMI;
			tun->_exit_reason = VMX_EXIT_INT_EXCEPTION_NMI;
			tun->nmi.exit_intr_info = vec | (3U << 8) | has_err | (1U << 31);
			tun->nmi.exit_exception_error_code = krun->ex.error_code;

			break;
		}

		case AEHD_EXIT_IO: {
			uint32_t bytes = (uint32_t)krun->io.size * (uint32_t)krun->io.count;
			if (bytes > PAGE_SIZE)
				bytes = PAGE_SIZE;

			tun->_exit_status = HAX_EXIT_IO;
			tun->io._direction = (krun->io.direction == AEHD_EXIT_IO_IN) ? 1 : 0;
			/*
			 * HAXM ABI: _flags bit0 = string I/O, _count elements in io_buffer.
			 * NTVDM tests (_flags & 1) to pick EventVdmStringIo(); the old 0x02
			 * made it handle only the first element of a batched REP INS.
			 * KVM's PIO read-ahead buffer is filled and consumed in port order
			 * for either DF, while _df tells NTVDM the buffer is in reversed
			 * (memory) order - so _df must stay 0 here.
			 */
			tun->io._df = 0;
			tun->io._size = krun->io.size;
			tun->io._port = krun->io.port;
			tun->io._count = (uint16_t)krun->io.count;
			tun->io._flags = (krun->io.count > 1) ? 0x01 : 0x00;
//			tun->io._vaddr = ctx->io_userva;

			if (krun->io.direction == AEHD_EXIT_IO_OUT) {
				RtlCopyMemory(ctx->io_buffer,
					      (uint8_t *)krun + krun->io.data_offset,
					      bytes);
			}
			break;
		}

		case AEHD_EXIT_MMIO: {
			struct hax_fastmmio *fmmio = (struct hax_fastmmio *)ctx->io_buffer;
			RtlZeroMemory(fmmio, sizeof(*fmmio));

			tun->_exit_status = HAX_EXIT_FAST_MMIO;
			fmmio->gpa = krun->mmio.phys_addr;
			fmmio->size = (uint8_t)krun->mmio.len;
			fmmio->direction = krun->mmio.is_write ? 1 : 0;
			if (krun->mmio.is_write && krun->mmio.len <= 8) {
				RtlCopyMemory(&fmmio->value, krun->mmio.data, krun->mmio.len);
			}
			break;
		}

		case AEHD_EXIT_HLT:
			tun->_exit_status = HAX_EXIT_HLT;
			break;

		case AEHD_EXIT_IRQ_WINDOW_OPEN:
			tun->_exit_status = HAX_EXIT_INTERRUPT;
			tun->request_interrupt_window = 0;
			break;
		default:
#ifndef RELEASE
			DbgPrint("HAXM_UNKNOWN_EXIT: krun_exit=%d suberror=%u data0=0x%llx data1=0x%llx cr0=0x%llx rip=0x%llx\n",
				 krun->exit_reason,
				 krun->internal.suberror,
				 krun->internal.data[0],
				 krun->internal.data[1],
				 vcpu->arch.cr0,
				 vcpu->arch.regs[VCPU_REGS_RIP]);
#endif
			haxm_report_run_failure(vcpu, "unhandled exit", 0);
			tun->_exit_status = HAX_EXIT_UNKNOWN;
			break;

		}
		
// для отладки
#ifndef RELEASE
		if (ex_trace_cnt >= 50 && ex_trace_cnt <= 62) {
			DbgPrint("POST50_RUN: hax_status=%d port=0x%x dir=%u val=0x%x ready=%d req_win=%d\n",
				 tun->_exit_status, tun->io._port, tun->io._direction,
				 *(uint8_t *)ctx->io_buffer,
				 tun->ready_for_interrupt_injection,
				 tun->request_interrupt_window);
		}

		if (r < 0 || (vcpu->arch.cr0 & 1)) {
			static int pm_log_cnt = 0;
			if (pm_log_cnt < 40) {
				pm_log_cnt++;
				DbgPrint("PM_RUN #%d: r=%d exit_reason=%d hax_status=%d cr0=0x%llx rip=0x%llx\n",
					 pm_log_cnt, r, krun->exit_reason, tun->_exit_status,
					 vcpu->arch.cr0, vcpu->arch.regs[VCPU_REGS_RIP]);
			}
		}

//		return r;
#endif

		return 0;
	}


	default:
		DbgPrint("HAXM_COMPAT: Unknown VCPU ioctl 0x%x\n", ioctl);
		return -EINVAL;
	}
}

/* Главная точка входа из aehdDeviceControl (aehd_main.c) */
int haxm_compat_ioctl(PDEVICE_OBJECT pDevObj, PIRP pIrp, ULONG ioctl)
{
	struct aehd_device_extension *pDevExt = pDevObj->DeviceExtension;
	int ret;

	switch (pDevExt->DevType) {
	case AEHD_DEVICE_TOP:
		ret = haxm_top_ioctl(pDevObj, pIrp, ioctl);
		break;
	case AEHD_DEVICE_VM:
		ret = haxm_vm_ioctl(pDevObj, pIrp, ioctl);
		break;
	case AEHD_DEVICE_VCPU:
		ret = haxm_vcpu_ioctl(pDevObj, pIrp, ioctl);
		break;
	default:
		ret = -EINVAL;
		break;
	}

	return ret;
}

static int hax_set_ram_helper(struct kvm *kvm, u64 pa_start, u64 size, u64 va, u32 flags)
{
	struct kvm_userspace_memory_region region;
	int ret = 0;
	u64 offset = 0;
	bool is_invalid = (flags & (HAX_RAM_INFO_INVALID | HAX_RAM_INFO_FAULTISMMIO)) != 0;
//	bool is_invalid = (flags & HAX_RAM_INFO_INVALID) != 0;

	u32 mem_flags = (flags & HAX_RAM_INFO_ROM) ? AEHD_MEM_READONLY : 0;
	struct haxm_high_slot *hs = kvm->haxm.high_slots;

	/* Если пришёл точечный запрос внутри 0..640 КБ (например, EMS-окно лоадера Draft_l.exe на 0x40000),
	 * переводим нижнюю память в постраничный режим */
	if (!kvm->haxm.low_ram_split && pa_start > 0 && pa_start < 0xA0000ULL) {
		u32 s;
		RtlZeroMemory(&region, sizeof(region));
		region.slot = 0;
		region.guest_phys_addr = 0;
		region.memory_size = 0;
		haxm_set_region(kvm, &region);

		for (s = 1; s <= 352; s++) {
			RtlZeroMemory(&region, sizeof(region));
			region.slot = s;
			region.guest_phys_addr = 0xA0000ULL + ((u64)(s - 1) << 12);
			region.memory_size = 0;
			haxm_set_region(kvm, &region);
		}
		kvm->haxm.low_ram_split = true;
	}

	if (!kvm->haxm.low_ram_split) {
		/* РЕЖИМ ПО УМОЛЧАНИЮ (1-в-1 как в рабочей версии от 23.12):
		 * 1. Базовые 640 КБ (0x00000000..0x0009FFFF) одним сплошным слотом 0 */
		if (pa_start == 0 && size >= 0xA0000ULL) {
			RtlZeroMemory(&region, sizeof(region));
			region.slot = 0;
			region.guest_phys_addr = 0;
			region.memory_size = 0;
			haxm_set_region(kvm, &region);

			if (!is_invalid) {
				RtlZeroMemory(&region, sizeof(region));
				region.slot = 0;
				region.guest_phys_addr = 0;
				region.memory_size = 0xA0000ULL;
				region.userspace_addr = va;
				region.flags = mem_flags;

				ret = haxm_set_region(kvm, &region);
				if (ret < 0)
					return ret;
			}
			offset = 0xA0000ULL;
		}

		/* 2. Область 0x000A0000..0x001FFFFF (видеопамять, BIOS, UMB, HMA): слоты 1..352 по 4 КБ */
		while (offset < size && (pa_start + offset) < 0x200000ULL) {
			u64 cur_pa = pa_start + offset;
			u32 slot_id = 1 + (u32)((cur_pa - 0xA0000ULL) >> 12);

			RtlZeroMemory(&region, sizeof(region));
			region.slot = slot_id;
			region.guest_phys_addr = cur_pa;
			region.memory_size = 0;
			haxm_set_region(kvm, &region);

			if (!is_invalid) {
				RtlZeroMemory(&region, sizeof(region));
				region.slot = slot_id;
				region.guest_phys_addr = cur_pa;
				region.memory_size = 0x1000ULL;
				region.userspace_addr = va + offset;
				region.flags = mem_flags;

				ret = haxm_set_region(kvm, &region);
				if (ret < 0)
					return ret;
			}

			offset += 0x1000ULL;
		}
	} else {
		/* ПОСТРАНИЧНЫЙ РЕЖИМ ДЛЯ ЛОАДЕРА EMS (0x00000000..0x0019FFFF -> слоты 0..415) */
		while (offset < size && (pa_start + offset) < 0x1A0000ULL) {
			u64 cur_pa = pa_start + offset;
			u32 slot_id = (u32)(cur_pa >> 12);

			RtlZeroMemory(&region, sizeof(region));
			region.slot = slot_id;
			region.guest_phys_addr = cur_pa;
			region.memory_size = 0;
			haxm_set_region(kvm, &region);

			if (!is_invalid) {
				RtlZeroMemory(&region, sizeof(region));
				region.slot = slot_id;
				region.guest_phys_addr = cur_pa;
				region.memory_size = 0x1000ULL;
				region.userspace_addr = va + offset;
				region.flags = mem_flags;

				ret = haxm_set_region(kvm, &region);
				if (ret < 0)
					return ret;
			}

			offset += 0x1000ULL;
		}
	}

	/* 3. Области от 0x00200000 (2 МБ) и выше: слоты 416..508 с расщеплением */
	if (offset < size) {
		u64 rem_pa = pa_start + offset;
		u64 rem_size = ((size - offset) + 0xFFFULL) & ~0xFFFULL;
		u64 rem_end = rem_pa + rem_size;
		u64 rem_va = va + offset;
		int i;

		for (i = 0; i < MAX_HIGH_SLOTS; i++) {
			if (!hs[i].used)
				continue;

			u64 s_pa = hs[i].pa;
			u64 s_size = hs[i].size;
			u64 s_end = s_pa + s_size;
			u64 s_va = hs[i].va;
			u32 s_flags = hs[i].flags;

			if (s_end <= rem_pa || s_pa >= rem_end)
				continue;

			RtlZeroMemory(&region, sizeof(region));
			region.slot = FIRST_HIGH_SLOT + i;
			region.guest_phys_addr = s_pa;
			region.memory_size = 0;
			haxm_set_region(kvm, &region);
			hs[i].used = false;

			if (s_pa < rem_pa) {
				u64 left_sz = rem_pa - s_pa;
				RtlZeroMemory(&region, sizeof(region));
				region.slot = FIRST_HIGH_SLOT + i;
				region.guest_phys_addr = s_pa;
				region.memory_size = left_sz;
				region.userspace_addr = s_va;
				region.flags = s_flags;
				if (haxm_set_region(kvm, &region) == 0) {
					hs[i].used = true;
					hs[i].pa = s_pa;
					hs[i].size = left_sz;
					hs[i].va = s_va;
					hs[i].flags = s_flags;
				}
			}

			if (s_end > rem_end) {
				u64 right_sz = s_end - rem_end;
				u64 right_va = s_va + (rem_end - s_pa);
				int r_idx = -1, j;
				for (j = 0; j < MAX_HIGH_SLOTS; j++) {
					if (!hs[j].used) {
						r_idx = j;
						break;
					}
				}
				if (r_idx != -1) {
					RtlZeroMemory(&region, sizeof(region));
					region.slot = FIRST_HIGH_SLOT + r_idx;
					region.guest_phys_addr = rem_end;
					region.memory_size = right_sz;
					region.userspace_addr = right_va;
					region.flags = s_flags;
					if (haxm_set_region(kvm, &region) == 0) {
						hs[r_idx].used = true;
						hs[r_idx].pa = rem_end;
						hs[r_idx].size = right_sz;
						hs[r_idx].va = right_va;
						hs[r_idx].flags = s_flags;
					}
				}
			}
		}

		if (is_invalid)
			return 0;

		u64 add_pa = rem_pa;
		u64 add_va = rem_va;
		u64 add_size = rem_size;

		while (add_size > 0) {
			u64 chunk = (add_size > 0x800000ULL) ? 0x800000ULL : add_size;
			int idx = -1;

			for (i = 0; i < MAX_HIGH_SLOTS; i++) {
				if (!hs[i].used) {
					idx = i;
					break;
				}
			}
			if (idx == -1)
				return -ENOMEM;

			RtlZeroMemory(&region, sizeof(region));
			region.slot = FIRST_HIGH_SLOT + idx;
			region.guest_phys_addr = add_pa;
			region.memory_size = chunk;
			region.userspace_addr = add_va;
			region.flags = mem_flags;

			ret = haxm_set_region(kvm, &region);
			if (ret < 0)
				return ret;

			hs[idx].used = true;
			hs[idx].pa = add_pa;
			hs[idx].size = chunk;
			hs[idx].va = add_va;
			hs[idx].flags = mem_flags;

			add_pa += chunk;
			add_va += chunk;
			add_size -= chunk;
		}
	}

	return ret;
}

void haxm_vcpu_cleanup(PDEVICE_OBJECT pDevObj)
{
	struct aehd_device_extension *devext = pDevObj->DeviceExtension;
	struct kvm_vcpu *vcpu = devext ? devext->PrivData : NULL;
	struct haxm_vcpu_compat_ctx *ctx = devext ? haxm_get_vcpu_ctx(devext) : NULL;

	if (!ctx)
		return;

	if (vcpu && vcpu->kvm && ctx->stats.last_report)
		haxm_stats_report(vcpu, &ctx->stats, true);

	if (ctx->tunnel_mdl) {
		if (ctx->tunnel_userva && vcpu && vcpu->kvm &&
		    vcpu->kvm->process == IoGetCurrentProcess()) {
			MmUnmapLockedPages((PVOID)ctx->tunnel_userva, ctx->tunnel_mdl);
		}
		ctx->tunnel_userva = 0;
		IoFreeMdl(ctx->tunnel_mdl);
		ctx->tunnel_mdl = NULL;
	}
	if (ctx->tunnel) {
		ExFreePoolWithTag(ctx->tunnel, AEHD_POOL_TAG);
		ctx->tunnel = NULL;
	}
}
