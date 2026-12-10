/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2002 Marcel Moolenaar
 * Copyright (c) 2019 Leandro Lupori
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

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kerneldump.h>

#include <vm/vm.h>
#include <vm/vm_extern.h>
#include <vm/vm_param.h>
#include <vm/pmap.h>

#include <machine/dump.h>
#include <machine/md_var.h>
#include <machine/mmuvar.h>

bool
dump_pmap_supported(void)
{
	if (mmu_obj == NULL)
		return (false);

#if MINIDUMP_PAGE_TRACKING == 1
	return (PMAP_RESOLVE_FUNC(dump_pmap_scan) != NULL &&
	    PMAP_RESOLVE_FUNC(dump_pmap_iter_init) != NULL &&
	    PMAP_RESOLVE_FUNC(dump_pmap_next) != NULL);
#else
	/* The legacy reduced dump walks mapped ranges. */
	return (true);
#endif
}

#if MINIDUMP_PAGE_TRACKING == 1
uint32_t
dump_select_pages_machdep(struct bitset *bits, vm_offset_t kva_end __unused)
{

	/* Build set of dumpable pages from kernel pmap */
	return (dump_pmap_scan(bits));
}
#endif

void *
dump_map_pages(const vm_paddr_t *pa, u_int count, bool contiguous)
{
	vm_offset_t va;
	u_int i;

	if (contiguous && hw_direct_map &&
	    pa[count - 1] <= DMAP_MAX_ADDRESS - DMAP_BASE_ADDRESS)
		return ((void *)(uintptr_t)(DMAP_BASE_ADDRESS + pa[0]));

	for (i = 0; i < count; i++) {
		va = (vm_offset_t)crashdumpmap + i * PAGE_SIZE;
		pmap_kremove(va);
		pmap_kenter(va, pa[i]);
	}
	return (crashdumpmap);
}
