/*-
 * Copyright (c) 2006 Peter Wemm
 * Copyright (c) 2015 The FreeBSD Foundation
 * All rights reserved.
 *
 * This software was developed by Andrew Turner under
 * sponsorship from the FreeBSD Foundation.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kerneldump.h>

#include <vm/vm.h>
#include <vm/vm_param.h>
#include <vm/pmap.h>
#include <vm/vm_dumpset.h>
#include <vm/vm_phys.h>

#include <machine/atomic.h>

bool
dump_pmap_supported(void)
{
	return (true);
}

uint32_t
dump_select_pages_machdep(struct bitset *bits, vm_offset_t kva_end)
{
	pd_entry_t *l0, *l1, l1e, *l2, l2e;
	pt_entry_t *l3, l3e;
	vm_offset_t va;
	vm_paddr_t pa;
	int i;
	uint32_t pmapsize;

	pmapsize = 0;
	/*
	 * Walk the kernel page table pages, setting the active entries in the
	 * dump bitmap.
	 *
	 * NB: for a live dump, we may be racing with updates to the page
	 * tables, so care must be taken to read each entry only once.
	 */
	for (va = VM_MIN_KERNEL_ADDRESS; va < kva_end; va += L2_SIZE) {
		pmapsize += PAGE_SIZE;
		if (!pmap_get_tables(pmap_kernel(), va, &l0, &l1, &l2, &l3))
			continue;

		l1e = atomic_load_64(l1);
		l2e = l2 != NULL ? atomic_load_64(l2) : 0;
		if ((l1e & ATTR_DESCR_MASK) == L1_BLOCK) {
			pa = PTE_TO_PHYS(l1e);
			for (i = 0; i < Ln_ENTRIES * Ln_ENTRIES;
			    i++, pa += PAGE_SIZE)
				if (vm_phys_is_dumpable(pa))
					vm_page_dump_add(bits,
					    pa);
			pmapsize += (Ln_ENTRIES - 1) * PAGE_SIZE;
			va += L1_SIZE - L2_SIZE;
		} else if ((l2e & ATTR_DESCR_MASK) == L2_BLOCK) {
			pa = PTE_TO_PHYS(l2e);
			for (i = 0; i < Ln_ENTRIES; i++, pa += PAGE_SIZE) {
				if (vm_phys_is_dumpable(pa))
					vm_page_dump_add(bits,
					    pa);
			}
		} else if ((l2e & ATTR_DESCR_MASK) == L2_TABLE) {
			for (i = 0; i < Ln_ENTRIES; i++) {
				l3e = atomic_load_64(&l3[i]);
				if ((l3e & ATTR_DESCR_MASK) != L3_PAGE)
					continue;
				pa = PTE_TO_PHYS(l3e);
				if (PHYS_IN_DMAP_RANGE(pa) &&
				    vm_phys_is_dumpable(pa))
					vm_page_dump_add(bits,
					    pa);
			}
		}
	}

	return (pmapsize);
}
