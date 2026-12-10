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
#include <sys/malloc.h>
#include <sys/proc.h>
#include <sys/procfs.h>

#include <vm/vm.h>
#include <vm/vm_param.h>
#include <vm/pmap.h>
#include <vm/vm_dumpset.h>
#include <vm/vm_extern.h>
#include <vm/vm_page.h>
#include <vm/vm_phys.h>

#include <machine/cpu.h>
#include <machine/elf.h>
#include <machine/fpu.h>
#include <machine/md_var.h>
#include <machine/pcb.h>
#include <machine/dump.h>
#include <machine/mmuvar.h>
#include <machine/platform.h>

static vm_paddr_t installed_ram[PHYS_AVAIL_COUNT];
#if MINIDUMP_PAGE_TRACKING == 1
static struct bitset *tracked;
#endif
static vm_offset_t window;
static bool direct;
static pmap_dump_lookup_mapping_t lookup;

const vm_paddr_t *
dump_elf_ram(void)
{
	struct mem_region *phys, *avail;
	int i, nphys, navail;

	lookup = PMAP_RESOLVE_FUNC(dump_lookup_mapping);
	if (lookup == NULL)
		return (NULL);

	direct = hw_direct_map;
	mem_regions(&phys, &nphys, &avail, &navail);
	for (i = 0; i < nphys; i++) {
		if (phys[i].mr_start + phys[i].mr_size - 1 >
		    DMAP_MAX_ADDRESS - DMAP_BASE_ADDRESS)
			direct = false;
	}

	if (!direct) {
		window = (vm_offset_t)kva_alloc(MAXDUMPPGS * PAGE_SIZE);
		if (window == 0)
			return (NULL);
	}

	if (nphys > (nitems(installed_ram) - 2) / 2)
		return (NULL);
	for (i = 0; i < nphys; i++) {
		installed_ram[2 * i] = phys[i].mr_start;
		installed_ram[2 * i + 1] = phys[i].mr_start + phys[i].mr_size;
	}

#if MINIDUMP_PAGE_TRACKING == 1
	if (dump_pmap_supported()) {
		if (memcmp(installed_ram, dump_avail, sizeof(installed_ram)) == 0)
			return (dump_avail);

		/*
		 * Firmware can reserve the loaded kernel outside dump_avail.
		 * Keep the VM snapshot in its native bitmap coordinates.
		 */
		tracked = BITSET_ALLOC(vm_page_dump_pages, M_TEMP, M_WAITOK);
	}
#endif

	return (installed_ram);
}

/* Select resident RAM in a mapped VA range. */
static void
select_range(uint64_t start, uint64_t end)
{
	uint64_t va;
	vm_paddr_t pa;
	vm_page_t m;
	size_t span, off;
	vm_prot_t prot;

	for (va = start; va < end; va += span) {
		if (va >= kmi.buffer_sva && va < kmi.buffer_eva) {
			span = kmi.buffer_eva - va;
			continue;
		}

		span = lookup(va, &pa, &prot);
		span = MIN(span, end - va);
		if (prot == VM_PROT_NONE)
			continue;

		for (off = 0; off < span; off += PAGE_SIZE) {
			m = vm_phys_paddr_to_vm_page(pa + off);
			if (m == NULL || (m->flags & PG_NODUMP) == 0)
				dump_elf_select(pa + off);
		}
	}
}

void
dump_elf_machdep(struct bitset *pages)
{
	extern vm_offset_t __startkernel, __endkernel;
	uint64_t start, end;

	start = trunc_page(__startkernel);
	end = round_page(__endkernel);
	if (direct)
		dump_elf_dmap(DMAP_BASE_ADDRESS, 0,
		    (uint64_t)DMAP_MAX_ADDRESS - DMAP_BASE_ADDRESS + 1);
	if (!(direct && start >= DMAP_BASE_ADDRESS &&
	    end - 1 <= DMAP_MAX_ADDRESS))
		dump_elf_range(start, end);
	dump_elf_range(VM_MIN_KERNEL_ADDRESS,
	    (uint64_t)VM_MAX_SAFE_KERNEL_ADDRESS + 1);

#if MINIDUMP_PAGE_TRACKING == 1
	if (dump_pmap_supported()) {
		extern char _etext[];
		vm_paddr_t pa;

		if (tracked != NULL) {
			BIT_COPY_STORE_REL(vm_page_dump_pages, vm_page_dump, tracked);
			dump_select_pages(tracked, 0, NULL);
			VM_PAGE_DUMP_FOREACH(tracked, pa)
				dump_elf_select(pa);
		} else
			dump_select_pages(pages, 0, NULL);

		select_range(trunc_page((vm_offset_t)_etext), end);
		return;
	}
#endif

	select_range(start, end);
	select_range(VM_MIN_KERNEL_ADDRESS,
	    (uint64_t)VM_MAX_SAFE_KERNEL_ADDRESS + 1);
}

size_t
dump_elf_mapping(vm_offset_t va, vm_paddr_t *pa, int *flags)
{
	vm_prot_t prot;
	size_t span;

	span = lookup(va, pa, &prot);
	*flags = ((prot & VM_PROT_READ) != 0 ? PF_R : 0) |
	    ((prot & VM_PROT_WRITE) != 0 ? PF_W : 0) |
	    ((prot & VM_PROT_EXECUTE) != 0 ? PF_X : 0);

	return (span);
}

void *
dump_elf_map_chunk(vm_paddr_t pa, size_t len)
{
	size_t off;

#ifdef __powerpc64__
	if (direct)
		return (PHYS_TO_DMAP(pa));
#else
	if (direct)
		return ((void *)(uintptr_t)pa);
#endif

	for (off = 0; off < len; off += PAGE_SIZE) {
		pmap_kremove(window + off);
		pmap_kenter(window + off, pa + off);
	}
	return ((void *)window);
}

void
dump_elf_thread(struct dump_elf_stream *s, struct thread *td, struct pcb *pcb,
    struct freebsd_kernel_pcb *ctx)
{
	struct reg regs = { 0 };

	if (pcb != NULL) {
		memcpy(&regs.fixreg[12], pcb->pcb_context,
		    sizeof(pcb->pcb_context));
		regs.fixreg[1] = pcb->pcb_sp;
		regs.cr = pcb->pcb_cr;
		regs.pc = regs.lr = pcb->pcb_lr;
		ctx->valid = (1ULL << 1) | ((1ULL << 34) - (1ULL << 12)) |
		    (1ULL << 36);
#ifdef __powerpc64__
		regs.fixreg[2] = pcb->pcb_toc;
		ctx->valid |= 1ULL << 2;
		if (ctx->source == FREEBSD_KERNEL_PCB_SWITCH)
			ctx->valid &= ~(1ULL << 13);
#endif
	}

	dump_elf_thread_header(s, td, &regs, ctx, sizeof(*ctx));

	if (ctx->source != FREEBSD_KERNEL_PCB_SWITCH ||
	    (pcb->pcb_flags & PCB_KERN_FPU_NOSAVE) != 0)
		return;

	if ((pcb->pcb_flags & PCB_FPREGS) != 0) {
		struct fpreg fp;
		bool writing;

		writing = dump_elf_writing(s);
		if (writing)
			fill_fpregs(td, &fp);
		dump_elf_note(s, NT_FPREGSET, &fp, sizeof(fp));

		if ((cpu_features & PPC_FEATURE_HAS_VSX) != 0) {
			uint64_t vsr_low[32];

			/* FP and VMX notes carry the overlapping registers. */
			if (writing) {
				for (u_int i = 0; i < nitems(vsr_low); i++)
					memcpy(&vsr_low[i],
					    &pcb->pcb_fpu.fpr[i].vsr[2],
					    sizeof(vsr_low[i]));
			}
			dump_elf_note(s, NT_PPC_VSX, vsr_low, sizeof(vsr_low));
		}
	}

	if ((pcb->pcb_flags & PCB_VECREGS) != 0)
		dump_elf_note(s, NT_PPC_VMX, &pcb->pcb_vec, sizeof(pcb->pcb_vec));
}
