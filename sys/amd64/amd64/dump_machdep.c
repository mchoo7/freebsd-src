/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2006 Peter Wemm
 * All rights reserved.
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
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 * NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "opt_pmap.h"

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
dump_select_pages_machdep(struct bitset *bitset, vm_offset_t kva_end)
{
	uint64_t *pml4, *pdp, *pd, *pt, pa, pdpe, pde, pte;
	vm_offset_t va;
	uint32_t pmapsize;
	int ii, k, n;

	/*
	 * Walk the kernel page table pages, setting the active entries in the
	 * dump bitmap.
	 *
	 * NB: for a live dump, we may be racing with updates to the page
	 * tables, so care must be taken to read each entry only once.
	 */
	pmapsize = 0;
	for (va = kva_layout.km_low; va < kva_end; ) {
		/*
		 * We always write a page, even if it is zero. Each
		 * page written corresponds to 1GB of space
		 */
		pmapsize += PAGE_SIZE;
		ii = pmap_pml4e_index(va);
		pml4 = PHYS_TO_DMAP(KPML4phys);
		pdp = PHYS_TO_DMAP(pml4[ii] & PG_FRAME);
		pdpe = atomic_load_64(&pdp[pmap_pdpe_index(va)]);
		if ((pdpe & PG_V) == 0) {
			va += NBPDP;
			continue;
		}

		/*
		 * 1GB page is represented as 512 2MB pages in a dump.
		 */
		if ((pdpe & PG_PS) != 0) {
			va += NBPDP;
			pa = pdpe & PG_PS_FRAME;
			for (n = 0; n < NPDEPG * NPTEPG; n++) {
				if (vm_phys_is_dumpable(pa))
					vm_page_dump_add(bitset, pa);
				pa += PAGE_SIZE;
			}
			continue;
		}

		pd = PHYS_TO_DMAP(pdpe & PG_FRAME);
		for (n = 0; n < NPDEPG; n++, va += NBPDR) {
			pde = atomic_load_64(&pd[pmap_pde_index(va)]);

			if ((pde & PG_V) == 0)
				continue;

			if ((pde & PG_PS) != 0) {
				/* This is an entire 2M page. */
				pa = pde & PG_PS_FRAME;
				for (k = 0; k < NPTEPG; k++) {
					if (vm_phys_is_dumpable(pa))
						vm_page_dump_add(bitset, pa);
					pa += PAGE_SIZE;
				}
				continue;
			}

			pa = pde & PG_FRAME;
			/* set bit for this PTE page */
			if (vm_phys_is_dumpable(pa))
				vm_page_dump_add(bitset, pa);
			/* and for each valid page in this 2MB block */
			pt = PHYS_TO_DMAP(pde & PG_FRAME);
			for (k = 0; k < NPTEPG; k++) {
				pte = atomic_load_64(&pt[k]);
				if ((pte & PG_V) == 0)
					continue;
				pa = pte & PG_FRAME;
				if (PHYS_IN_DMAP(pa) && vm_phys_is_dumpable(pa))
					vm_page_dump_add(bitset, pa);
			}
		}
	}

	return (pmapsize);
}

void *
dump_map_pages(const vm_paddr_t *pa, u_int count, bool contiguous)
{
	void *va;
	u_int i;

	if (contiguous)
		return (PHYS_TO_DMAP(pa[0]));

	va = NULL;
	for (i = 0; i < count; i++)
		va = pmap_kenter_temporary(pa[i], i);
	return (va);
}
