/*-
 * Copyright (c) 2002 Marcel Moolenaar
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
#include <sys/conf.h>
#include <sys/cons.h>
#include <sys/kernel.h>
#include <sys/kerneldump.h>
#include <sys/sysctl.h>
#include <sys/watchdog.h>

#include <vm/vm.h>
#include <vm/vm_param.h>
#include <vm/pmap.h>
#include <vm/vm_dumpset.h>
#include <vm/vm_phys.h>

#include <machine/dump.h>

/* The ELF writer is linked with its machine-dependent hooks. */
extern __typeof(dump_elf) dump_elf __weak_symbol;

int dump_format = DUMP_FULL;

static void
format_init(void *arg __unused)
{
	dump_format = dump_pmap_supported() ? DUMP_MINI : DUMP_FULL;
}
SYSINIT(dump_format, SI_SUB_VM, SI_ORDER_ANY, format_init, NULL);

SYSCTL_NODE(_debug, OID_AUTO, dump, CTLFLAG_RW | CTLFLAG_MPSAFE, 0,
    "Kernel crash dumps");

static int
set_format(int format)
{
	if (format == DUMP_MINI && !dump_pmap_supported())
		return (EOPNOTSUPP);

	if (format == DUMP_ELF &&
	    (dump_elf == NULL || !dump_pmap_supported()))
		return (EOPNOTSUPP);

	dump_format = format;
	return (0);
}

static int
sysctl_minidump(SYSCTL_HANDLER_ARGS)
{
	int error, minidump;

	minidump = dump_format == DUMP_MINI;
	error = sysctl_handle_int(oidp, &minidump, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);

	return (set_format(minidump != 0 ? DUMP_MINI : DUMP_FULL));
}
SYSCTL_PROC(_debug, OID_AUTO, minidump,
    CTLTYPE_INT | CTLFLAG_RWTUN | CTLFLAG_MPSAFE, NULL, 0,
    sysctl_minidump, "I",
    "Enable mini crash dumps (compatibility alias for debug.dump.format)");

static int
sysctl_dump_format(SYSCTL_HANDLER_ARGS)
{
	char format[16];
	int error;

	static const char * const names[] = {
		[DUMP_FULL] = "full", [DUMP_MINI] = "mini", [DUMP_ELF] = "elf",
	};

	strlcpy(format, names[dump_format], sizeof(format));
	error = sysctl_handle_string(oidp, format, sizeof(format), req);
	if (error != 0 || req->newptr == NULL)
		return (error);

	if (strcmp(format, "full") == 0)
		return (set_format(DUMP_FULL));
	else if (strcmp(format, "mini") == 0)
		return (set_format(DUMP_MINI));
	else if (strcmp(format, "elf") == 0)
		return (set_format(DUMP_ELF));
	return (EINVAL);
}
SYSCTL_PROC(_debug_dump, OID_AUTO, format,
    CTLTYPE_STRING | CTLFLAG_RWTUN | CTLFLAG_MPSAFE, NULL, 0,
    sysctl_dump_format, "A", "Kernel crash dump format (full, mini or elf)");

int
dump(struct dumperinfo *di)
{
	switch (dump_format) {
	case DUMP_FULL:
		return (dump_full(di));
	case DUMP_MINI:
		return (dump_mini(di, false));
	case DUMP_ELF:
		if (dump_elf == NULL)
			return (EOPNOTSUPP);
		return (dump_elf(di));
	default:
		return (EINVAL);
	}
}

#if MINIDUMP_PAGE_TRACKING == 1
/*
 * Populate the dump bitmap and return the number of eligible pages.
 * The caller can also request the size of the minidump page-table image.
 */
size_t
dump_select_pages(struct bitset *bits, vm_offset_t kva_end, uint32_t *pmap_size)
{
	vm_paddr_t pa;
	size_t npages;
	uint32_t pmapsize;
	bool in_range;

	pmapsize = dump_select_pages_machdep(bits, kva_end);
	if (pmap_size != NULL)
		*pmap_size = pmapsize;

	npages = 0;
	VM_PAGE_DUMP_FOREACH(bits, pa) {
		/* The bitmap already restricts the walk to dump_avail. */
#if defined(PHYS_IN_DMAP_RANGE)
		in_range = PHYS_IN_DMAP_RANGE(pa);
#elif defined(PHYS_IN_DMAP)
		in_range = PHYS_IN_DMAP(pa);
#else
		in_range = true;
#endif
		if (in_range && vm_phys_is_dumpable(pa))
			npages++;
		else
			vm_page_dump_drop(bits, pa);
	}
	return (npages);
}
#endif

/* Dump progress bar. */
static uint64_t dump_pb_size;
static uint64_t dump_pb_written;
static uint64_t dump_pb_next;
static u_int dump_pb_tenth;

static uint64_t
dump_pb_threshold(u_int tenth)
{
	/* Round up without multiplying the full dump size. */
	return (dump_pb_size / 10 * tenth +
	    howmany(dump_pb_size % 10 * tenth, 10));
}

/* Reset the progress bar for a dump of dumpsize. */
void
dump_pb_init(uint64_t dumpsize)
{
	dump_pb_size = dumpsize;
	dump_pb_written = 0;
	dump_pb_tenth = 1;
	dump_pb_next = dump_pb_threshold(dump_pb_tenth);
}

/* Print every ten-percent milestone crossed by the latest write. */
void
dump_pb_update(size_t delta)
{
	dump_pb_written += delta;
	while (dump_pb_tenth <= 10 && dump_pb_written >= dump_pb_next) {
		printf("..%u%%", dump_pb_tenth * 10);
		if (++dump_pb_tenth <= 10)
			dump_pb_next = dump_pb_threshold(dump_pb_tenth);
	}
}

/* Advance both cursors monotonically across discontiguous RAM ranges. */
bool
dump_page_next(struct dump_page_iter *it, vm_paddr_t *pa)
{
	long end;

	it->bit = BIT_FFS_AT(it->nbits, it->bits, it->bit);
	if (it->bit == 0)
		return (false);

	for (;;) {
		end = it->first + howmany(it->ram[1], PAGE_SIZE) -
		    atop(it->ram[0]);
		if (it->bit - 1 < end)
			break;
		it->ram += 2;
		it->first = end;
	}

	*pa = trunc_page(it->ram[0]) +
	    ptoa((vm_paddr_t)(it->bit - 1 - it->first));
	return (true);
}

static u_int
dump_max_pages(struct dumperinfo *di)
{
	return (MIN(di->maxiosize / PAGE_SIZE, MAXDUMPPGS));
}

/* Write whole pages within the device and mapping window limits. */
int
dump_write_buf(struct dumperinfo *di, void *buf, size_t size)
{
	char *p;
	size_t len, limit;
	int c, error;

	limit = dump_max_pages(di) * PAGE_SIZE;
	if (limit == 0 || (size & PAGE_MASK) != 0)
		return (EINVAL);

	for (p = buf; size != 0; p += len, size -= len) {
		len = MIN(size, limit);
#ifdef DUMP_WDOG_INTERVAL
		if (dump_pb_written == 0 ||
		    dump_pb_written + len == dump_pb_size ||
		    dump_pb_written % DUMP_WDOG_INTERVAL + len >=
		    DUMP_WDOG_INTERVAL)
			wdog_kern_pat(WD_LASTVAL);
#else
		wdog_kern_pat(WD_LASTVAL);
#endif

		error = dump_append(di, p, len);
		if (error != 0)
			return (error);
		dump_pb_update(len);

		c = cncheckc();
		if (c == 0x03)
			return (ECANCELED);
		if (c != -1)
			printf(" (CTRL-C to abort) ");
	}
	return (0);
}

#ifdef DUMP_DMAP_ONLY
/* Ports without a temporary mapping window only copy scattered batches. */
void *
dump_map_pages(const vm_paddr_t *pa, u_int count, bool contiguous)
{
	static char buf[MAXDUMPPGS * PAGE_SIZE] __aligned(PAGE_SIZE);
	u_int i;

	if (contiguous)
		return (PHYS_TO_DMAP(pa[0]));

	for (i = 0; i < count; i++)
		memcpy(buf + i * PAGE_SIZE, PHYS_TO_DMAP(pa[i]), PAGE_SIZE);
	return (buf);
}
#endif

/* Keep the on-disk bitmap order even when a batch spans physical holes. */
int
dump_write_pages(struct dumperinfo *di, struct bitset *bits, long nbits,
    const vm_paddr_t *ram)
{
	struct dump_page_iter it = {
	    .ram = ram, .bits = bits, .nbits = nbits,
	};
	vm_paddr_t pa[MAXDUMPPGS];
	void *buf;
	u_int count, limit;
	int error;
	bool contiguous;

	limit = dump_max_pages(di);
	if (limit == 0)
		return (EINVAL);

	do {
		contiguous = true;
		for (count = 0; count < limit; count++) {
			if (!dump_page_next(&it, &pa[count]))
				break;
			if (pa[count] != pa[0] + count * PAGE_SIZE)
				contiguous = false;
		}
		if (count == 0)
			break;

		buf = dump_map_pages(pa, count, contiguous);
		error = dump_write_buf(di, buf, count * PAGE_SIZE);
		if (error != 0)
			return (error);
	} while (count == limit);

	return (0);
}
