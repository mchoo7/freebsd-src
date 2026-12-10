/*
 * Copyright (c) 2026 FreeBSD Foundation
 *
 * This software was developed by Minsoo Choo under sponsorship from the
 * FreeBSD Foundation.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/elf_kernel.h>
#include <sys/kernel.h>
#include <sys/kerneldump.h>
#include <sys/proc.h>
#include <sys/procfs.h>

#include <vm/vm.h>
#include <vm/vm_param.h>
#include <vm/pmap.h>

#include <machine/elf.h>
#include <machine/md_var.h>
#include <machine/pcb.h>
#include <machine/fpu.h>
#include <machine/reg.h>

CTASSERT(sizeof(struct freebsd_kernel_pcb_amd64) == 288);

/* Bit range of an inclusive register group within the PCB descriptor. */
#define PCB_BITNO(reg) ((offsetof(struct freebsd_kernel_pcb_amd64, reg) - \
    offsetof(struct freebsd_kernel_pcb_amd64, cr0)) / sizeof(uint64_t))
#define PCB_MASK(first, last) ((2ULL << PCB_BITNO(last)) - \
    (1ULL << PCB_BITNO(first)))

static struct savefpu *fpstate;

static void
dump_elf_fp_init(void *unused __unused)
{
	fpstate = fpu_save_area_alloc();
}
SYSINIT(dump_elf_fp, SI_SUB_VM_CONF, SI_ORDER_ANY, dump_elf_fp_init, NULL);

void
dump_elf_thread(struct dump_elf_stream *s, struct thread *td, struct pcb *pcb,
    struct freebsd_kernel_pcb *hdr)
{
	struct freebsd_kernel_pcb_amd64 ctx = { .hdr = *hdr };
	struct reg regs = { 0 };

	if (pcb != NULL) {
		regs.r_rip = pcb->pcb_rip;
		regs.r_rsp = pcb->pcb_rsp;
		regs.r_rbp = pcb->pcb_rbp;
		regs.r_rbx = pcb->pcb_rbx;
		regs.r_r12 = pcb->pcb_r12;
		regs.r_r13 = pcb->pcb_r13;
		regs.r_r14 = pcb->pcb_r14;
		regs.r_r15 = pcb->pcb_r15;

		if (ctx.hdr.source == FREEBSD_KERNEL_PCB_SAVECTX ||
		    (pcb->pcb_flags & PCB_DBREGS) != 0) {
			ctx.hdr.valid |= PCB_MASK(dr0, dr7);
			ctx.dr0 = pcb->pcb_dr0;
			ctx.dr1 = pcb->pcb_dr1;
			ctx.dr2 = pcb->pcb_dr2;
			ctx.dr3 = pcb->pcb_dr3;
			ctx.dr6 = pcb->pcb_dr6;
			ctx.dr7 = pcb->pcb_dr7;
		}

		if (ctx.hdr.source == FREEBSD_KERNEL_PCB_SAVECTX) {
			ctx.hdr.valid |= PCB_MASK(cr0, tr);
			ctx.cr0 = pcb->pcb_cr0;
			ctx.cr2 = pcb->pcb_cr2;
			ctx.cr3 = pcb->pcb_cr3;
			ctx.cr4 = pcb->pcb_cr4;
			ctx.fsbase = pcb->pcb_fsbase;
			ctx.gsbase = pcb->pcb_gsbase;
			ctx.kgsbase = pcb->pcb_kgsbase;
			ctx.efer = pcb->pcb_efer;
			ctx.star = pcb->pcb_star;
			ctx.lstar = pcb->pcb_lstar;
			ctx.cstar = pcb->pcb_cstar;
			ctx.sfmask = pcb->pcb_sfmask;
			ctx.gdtbase = pcb->pcb_gdt.rd_base;
			ctx.gdtlimit = pcb->pcb_gdt.rd_limit;
			ctx.ldt = pcb->pcb_ldt.rd_limit;
			ctx.tr = pcb->pcb_tr;
			if (fred) {
				ctx.hdr.valid |= PCB_MASK(fred_rsp0, fred_config);
				ctx.fred_rsp0 = pcb->pcb_fred_rsp0;
				ctx.fred_rsp1 = pcb->pcb_fred_rsp1;
				ctx.fred_rsp2 = pcb->pcb_fred_rsp2;
				ctx.fred_rsp3 = pcb->pcb_fred_rsp3;
				ctx.fred_stklvls = pcb->pcb_fred_stklvls;
				ctx.fred_config = pcb->pcb_fred_config;
			} else {
				ctx.hdr.valid |= PCB_MASK(idtbase, idtlimit);
				ctx.idtbase = pcb->pcb_idt.rd_base;
				ctx.idtlimit = pcb->pcb_idt.rd_limit;
			}
		}
	}

	dump_elf_thread_header(s, td, &regs, &ctx, sizeof(ctx));

	/* savectx does not spill a running CPU's live FPU registers. */
	if (ctx.hdr.source == FREEBSD_KERNEL_PCB_SWITCH && pcb->pcb_save != NULL &&
	    (pcb->pcb_flags & (PCB_FPUINITDONE | PCB_FPUNOSAVE)) ==
	    PCB_FPUINITDONE) {
		struct fpreg fp;

		if (dump_elf_writing(s)) {
			memcpy(fpstate, pcb->pcb_save, cpu_max_ext_state_size);
			fpu_complete_xstate(fpstate);
			fill_fpregs_xmm(fpstate, &fp);
		}
		dump_elf_note(s, NT_FPREGSET, &fp, sizeof(fp));

		if (use_xsave) {
			if (dump_elf_writing(s))
				memcpy((char *)fpstate + X86_XSTATE_XCR0_OFFSET,
				    &xsave_mask, sizeof(xsave_mask));
			dump_elf_note(s, NT_X86_XSTATE, fpstate, cpu_max_ext_state_size);
		}
	}
}

size_t
dump_elf_mapping(vm_offset_t va, vm_paddr_t *pa, int *flags)
{
	uint64_t entry, *table;
	size_t span;
	int shift;

	shift = la57 ? PML5SHIFT : PML4SHIFT;
	table = PHYS_TO_DMAP(la57 ? KPML5phys : KPML4phys);
	*flags = PF_R | PF_W | PF_X;
	for (;; shift -= 9) {
		span = 1ul << shift;
		entry = table[(va >> shift) & (NPTEPG - 1)];
		if ((entry & X86_PG_V) == 0) {
			*flags = 0;
			break;
		}
		if ((entry & X86_PG_RW) == 0)
			*flags &= ~PF_W;
		if ((entry & PG_NX) != 0)
			*flags &= ~PF_X;
		if (shift == PAGE_SHIFT ||
		    (shift <= PDPSHIFT && (entry & PG_PS) != 0)) {
			*pa = (entry & PG_FRAME & ~(span - 1)) |
			    (va & (span - 1));
			break;
		}
		table = PHYS_TO_DMAP(entry & PG_FRAME);
	}

	return (span - (va & (span - 1)));
}

void
dump_elf_machdep(struct bitset *pages)
{
	vm_offset_t end;

	end = MAX(KERNBASE + nkpt * NBPDR, kernel_vm_end);
	dump_select_pages(pages, end, NULL);
	dump_elf_dmap(kva_layout.dmap_low, 0, dmaplimit);
	dump_elf_range(kva_layout.km_low, end);
}

void *
dump_elf_map_chunk(vm_paddr_t pa, size_t len __unused)
{
	return (PHYS_TO_DMAP(pa));
}
