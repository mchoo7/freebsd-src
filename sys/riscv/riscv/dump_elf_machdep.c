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

void
dump_elf_machdep(struct bitset *pages)
{

	dump_select_pages(pages, kernel_vm_end, NULL);
	dump_elf_dmap(DMAP_MIN_ADDRESS, DMAP_MIN_PHYSADDR, DMAP_MAX_PHYSADDR);
	dump_elf_range(VM_MIN_KERNEL_ADDRESS, kernel_vm_end);
}

size_t
dump_elf_mapping(vm_offset_t va, vm_paddr_t *pa, int *flags)
{
	pd_entry_t *l1, *l2;
	pt_entry_t *l3, entry;
	size_t span;

	*flags = 0;
	if (!pmap_get_tables(pmap_kernel(), va, &l1, &l2, &l3))
		return (L2_SIZE - (va & (L2_SIZE - 1)));

	if (l2 == NULL) {
		entry = *l1;
		span = L1_SIZE;
	} else if (l3 == NULL) {
		entry = *l2;
		span = L2_SIZE;
	} else {
		entry = *l3;
		span = PAGE_SIZE;
	}

	if ((entry & PTE_V) != 0) {
		*pa = ((entry >> PTE_PPN0_S) << PAGE_SHIFT) | (va & (span - 1));
		*flags = ((entry & PTE_R) != 0 ? PF_R : 0) |
		    ((entry & PTE_W) != 0 ? PF_W : 0) |
		    ((entry & PTE_X) != 0 ? PF_X : 0);
	}

	return (span - (va & (span - 1)));
}

void *
dump_elf_map_chunk(vm_paddr_t pa, size_t len __unused)
{
	return (PHYS_TO_DMAP(pa));
}

void
dump_elf_thread(struct dump_elf_stream *s, struct thread *td, struct pcb *pcb,
    struct freebsd_kernel_pcb *ctx)
{
	struct reg regs = { 0 };

	if (pcb != NULL) {
		regs.sepc = regs.ra = pcb->pcb_ra;
		regs.sp = pcb->pcb_sp;
		memcpy(regs.s, pcb->pcb_s, sizeof(regs.s));
		ctx->valid = 3 | ((1ULL << 23) - (1ULL << 11)) | (1ULL << 31);
		if (ctx->source == FREEBSD_KERNEL_PCB_SAVECTX) {
			regs.gp = pcb->pcb_gp;
			regs.tp = pcb->pcb_tp;
			ctx->valid |= (1ULL << 2) | (1ULL << 3);
		}
	}

	dump_elf_thread_header(s, td, &regs, ctx, sizeof(*ctx));

	if (pcb != NULL && (ctx->source == FREEBSD_KERNEL_PCB_SAVECTX ||
	    (pcb->pcb_fpflags & PCB_FP_STARTED) != 0)) {
		struct fpreg fp = { 0 };

		/* fsd stores the low 64 bits in each 128-bit ABI slot. */
		for (u_int i = 0; i < nitems(fp.fp_x); i++)
			fp.fp_x[i][0] = pcb->pcb_x[i][0];
		fp.fp_fcsr = pcb->pcb_fcsr;
		dump_elf_note(s, NT_FPREGSET, &fp, sizeof(fp));
	}
}
