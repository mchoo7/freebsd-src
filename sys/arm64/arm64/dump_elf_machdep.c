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
#include <machine/vfp.h>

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
	pd_entry_t *l0, *l1, *l2;
	pt_entry_t *l3, entry;
	size_t span;

	*flags = 0;
	if (!pmap_get_tables(pmap_kernel(), va, &l0, &l1, &l2, &l3))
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

	if ((entry & ATTR_DESCR_VALID) != 0) {
		*pa = PTE_TO_PHYS(entry) | (va & (span - 1));
		*flags = PF_R | ((entry & ATTR_S1_AP(ATTR_S1_AP_RO)) == 0 ? PF_W : 0) |
		    ((entry & ATTR_S1_PXN) == 0 ? PF_X : 0);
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
		memcpy(&regs.x[19], pcb->pcb_x, 11 * sizeof(regs.x[0]));
		regs.elr = regs.lr = pcb->pcb_x[11];
		regs.sp = pcb->pcb_sp;
		ctx->valid = (1ULL << 33) - (1ULL << 19);
	}

	dump_elf_thread_header(s, td, &regs, ctx, sizeof(*ctx));

	if (pcb != NULL)
		dump_elf_note(s, NT_ARM_TLS, &pcb->pcb_tpidr_el0,
		    sizeof(pcb->pcb_tpidr_el0));

#ifdef VFP
	if (pcb != NULL &&
	    (pcb->pcb_fpflags & (PCB_FP_STARTED | PCB_FP_NOSAVE |
	    PCB_FP_KERN | PCB_FP_SVEVALID)) == (PCB_FP_STARTED |
	    PCB_FP_SVEVALID) && pcb->pcb_svesaved != NULL) {
		struct svereg_header header;
		size_t size = sve_buf_size(td);

		sve_fill_regset_header(&header, pcb, size, SVEREG_FLAG_SVE);
		dump_elf_note_parts(s, NT_ARM_SVE, &header, sizeof(header),
		    pcb->pcb_svesaved, size);
	}
#endif

	if (pcb != NULL &&
	    (pcb->pcb_fpflags & (PCB_FP_STARTED | PCB_FP_NOSAVE |
	    PCB_FP_SVEVALID)) == PCB_FP_STARTED && pcb->pcb_fpusaved != NULL) {
		struct fpreg fp = { 0 };

		memcpy(fp.fp_q, pcb->pcb_fpusaved->vfp_regs, sizeof(fp.fp_q));
		fp.fp_cr = pcb->pcb_fpusaved->vfp_fpcr;
		fp.fp_sr = pcb->pcb_fpusaved->vfp_fpsr;
		dump_elf_note(s, NT_FPREGSET, &fp, sizeof(fp));
	}
}
