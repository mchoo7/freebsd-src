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

#include <sys/cdefs.h>
#include "opt_pmap.h"

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/kernel.h>
#include <sys/kerneldump.h>
#include <sys/msgbuf.h>
#include <sys/sysctl.h>
#include <sys/vmmeter.h>
#include <vm/vm.h>
#include <vm/vm_param.h>
#include <vm/vm_page.h>
#include <vm/vm_phys.h>
#include <vm/vm_dumpset.h>
#include <vm/pmap.h>
#include <machine/atomic.h>
#include <machine/elf.h>
#include <machine/md_var.h>
#include <machine/minidump.h>
#include <machine/vmparam.h>

CTASSERT(sizeof(struct kerneldumpheader) == 512);

static struct kerneldumpheader kdh;
static size_t dumpsize;

static int dump_retry_count = 5;
SYSCTL_INT(_machdep, OID_AUTO, dump_retry_count, CTLFLAG_RWTUN,
    &dump_retry_count, 0, "Number of times dump has to retry before bailing out");

/* A fake page table page, to avoid having to handle both 4K and 2M pages */
static pd_entry_t fakepd[NPDEPG];

int
dump_mini_machdep(struct dumperinfo *di, const struct minidumpstate *state)
{
	uint32_t pmapsize;
	vm_offset_t va, kva_end;
	int error;
	uint64_t *pml4, *pdp, *pd, pa;
	uint64_t pdpe;
	int ii, j;
	int retry_count;
	size_t pages;
	struct minidumphdr mdhdr;
	struct msgbuf *mbp;

	retry_count = 0;
 retry:
	retry_count++;

	/* Snapshot the KVA upper bound in case it grows. */
	kva_end = MAX(KERNBASE + nkpt * NBPDR, kernel_vm_end);

	pages = dump_select_pages(state->dump_bitset, kva_end,
	    &pmapsize);

	/* Calculate dump size. */
	mbp = state->msgbufp;
	dumpsize = pmapsize;
	dumpsize += round_page(mbp->msg_size);
	dumpsize += round_page(sizeof(dump_avail));
	dumpsize += round_page(BITSET_SIZE(vm_page_dump_pages));
	dumpsize += pages * PAGE_SIZE;
	dumpsize += PAGE_SIZE;

	dump_pb_init(dumpsize);

	/* Initialize mdhdr */
	bzero(&mdhdr, sizeof(mdhdr));
	strcpy(mdhdr.magic, MINIDUMP_MAGIC);
	mdhdr.version = MINIDUMP_VERSION;
	mdhdr.msgbufsize = mbp->msg_size;
	mdhdr.bitmapsize = round_page(BITSET_SIZE(vm_page_dump_pages));
	mdhdr.pmapsize = pmapsize;
	mdhdr.kernbase = kva_layout.km_low;
	mdhdr.dmapbase = kva_layout.dmap_low;
	mdhdr.dmapend = kva_layout.dmap_high;
	mdhdr.dumpavailsize = round_page(sizeof(dump_avail));

	dump_init_header(di, &kdh, KERNELDUMPMAGIC, KERNELDUMP_AMD64_VERSION,
	    dumpsize);

	error = dump_start(di, &kdh);
	if (error != 0)
		goto fail;

	printf("Dumping %llu out of %ju MB:", (long long)dumpsize >> 20,
	    ptoa((uintmax_t)physmem) / 1048576);

	/* Dump my header */
	bzero(&fakepd, sizeof(fakepd));
	bcopy(&mdhdr, &fakepd, sizeof(mdhdr));
	error = dump_write_buf(di, fakepd, PAGE_SIZE);
	if (error)
		goto fail;

	/* Dump msgbuf up front */
	error = dump_write_buf(di, mbp->msg_ptr, round_page(mbp->msg_size));
	if (error)
		goto fail;

	/* Dump dump_avail */
	_Static_assert(sizeof(dump_avail) <= sizeof(fakepd),
	    "Large dump_avail not handled");
	bzero(&fakepd, sizeof(fakepd));
	memcpy(fakepd, dump_avail, sizeof(dump_avail));
	error = dump_write_buf(di, fakepd, PAGE_SIZE);
	if (error)
		goto fail;

	/* Dump bitmap */
	error = dump_write_buf(di, state->dump_bitset,
	    round_page(BITSET_SIZE(vm_page_dump_pages)));
	if (error)
		goto fail;

	/* Dump kernel page directory pages */
	bzero(fakepd, sizeof(fakepd));
	for (va = kva_layout.km_low; va < kva_end; va += NBPDP) {
		ii = pmap_pml4e_index(va);
		pml4 = PHYS_TO_DMAP(KPML4phys);
		pdp = PHYS_TO_DMAP(pml4[ii] & PG_FRAME);
		pdpe = atomic_load_64(&pdp[pmap_pdpe_index(va)]);

		/* We always write a page, even if it is zero */
		if ((pdpe & PG_V) == 0) {
			error = dump_write_buf(di, fakepd, PAGE_SIZE);
			if (error)
				goto fail;
			continue;
		}

		/* 1GB page is represented as 512 2MB pages in a dump */
		if ((pdpe & PG_PS) != 0) {
			/* PDPE and PDP have identical layout in this case */
			fakepd[0] = pdpe;
			for (j = 1; j < NPDEPG; j++)
				fakepd[j] = fakepd[j - 1] + NBPDR;
			error = dump_write_buf(di, fakepd, PAGE_SIZE);
			if (error)
				goto fail;
			bzero(fakepd, sizeof(fakepd));
			continue;
		}

		pa = pdpe & PG_FRAME;
		if (PHYS_IN_DMAP(pa) && vm_phys_is_dumpable(pa)) {
			pd = PHYS_TO_DMAP(pa);
			error = dump_write_buf(di, pd, PAGE_SIZE);
		} else {
			/* Malformed pa, write the zeroed fakepd. */
			error = dump_write_buf(di, fakepd, PAGE_SIZE);
		}
		if (error)
			goto fail;
	}

	error = dump_write_pages(di, state->dump_bitset, vm_page_dump_pages,
	    dump_avail);
	if (error != 0)
		goto fail;

	error = dump_finish(di, &kdh);
	if (error != 0)
		goto fail;

	printf("\nDump complete\n");
	return (0);

 fail:
	if (error < 0)
		error = -error;

	printf("\n");
	if (error == ENOSPC) {
		printf("Dump map grown while dumping. ");
		if (retry_count < dump_retry_count) {
			printf("Retrying...\n");
			goto retry;
		}
		printf("Dump failed.\n");
	}
	else if (error == ECANCELED)
		printf("Dump aborted\n");
	else if (error == E2BIG) {
		printf("Dump failed. Partition too small (about %lluMB were "
		    "needed this time).\n", (long long)dumpsize >> 20);
	} else
		printf("** DUMP FAILED (ERROR %d) **\n", error);
	return (error);
}
