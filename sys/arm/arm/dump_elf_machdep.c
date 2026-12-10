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
#include <machine/pte.h>

void
dump_elf_machdep(struct bitset *pages)
{

	dcache_wbinv_poc_all();
	dump_select_pages(pages, kernel_vm_end, NULL);
	dump_elf_range(KERNBASE, kernel_vm_end);
}

size_t
dump_elf_mapping(vm_offset_t va, vm_paddr_t *pa, int *flags)
{
	pt2_entry_t pte;

	*pa = pmap_dump_kextract(va, &pte);
	*flags = 0;
	if ((pte & PTE2_V) != 0)
		*flags = PF_R | ((pte & PTE2_RO) == 0 ? PF_W : 0) |
		    ((pte & PTE2_NX) == 0 ? PF_X : 0);

	return (PAGE_SIZE);
}

void *
dump_elf_map_chunk(vm_paddr_t pa, size_t len)
{
	void *va;

	dump_full_map_chunk(pa, atop(len), &va);

	return (va);
}

void
dump_elf_thread(struct dump_elf_stream *s, struct thread *td, struct pcb *pcb,
    struct freebsd_kernel_pcb *ctx)
{
	struct reg regs = { 0 };

	if (pcb != NULL) {
		memcpy(&regs.r[4], &pcb->pcb_regs.sf_r4, 9 * sizeof(regs.r[0]));
		regs.r_sp = pcb->pcb_regs.sf_sp;
		regs.r_lr = pcb->pcb_regs.sf_lr;
		regs.r_pc = pcb->pcb_regs.sf_pc;
		ctx->valid = (1ULL << 16) - (1ULL << 4);
	}

	dump_elf_thread_header(s, td, &regs, ctx, sizeof(*ctx));

	if (ctx->source == FREEBSD_KERNEL_PCB_SWITCH &&
	    (pcb->pcb_fpflags & (PCB_FP_STARTED | PCB_FP_NOSAVE)) ==
	    PCB_FP_STARTED && pcb->pcb_vfpsaved != NULL) {
		struct fpreg fp = { 0 };

		memcpy(fp.fpr_r, pcb->pcb_vfpsaved->reg, sizeof(fp.fpr_r));
		fp.fpr_fpscr = pcb->pcb_vfpsaved->fpscr;
		dump_elf_note(s, NT_ARM_VFP, &fp, sizeof(fp));
	}
}
