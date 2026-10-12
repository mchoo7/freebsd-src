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
#include <sys/kerneldump.h>

#include <vm/vm.h>
#include <vm/vm_param.h>

#include <machine/dump.h>

int
dumpsys_generic(struct dumperinfo *di)
{
#if MINIDUMP_PAGE_TRACKING == 1
	if (do_minidump)
		return (minidumpsys(di, false));
#endif
	return (dumpsys_full(di));
}

#if MINIDUMP_PAGE_TRACKING == 1

/* Minidump progress bar */
static uint64_t dumpsys_pb_size;
static uint64_t dumpsys_pb_written;
static uint64_t dumpsys_pb_next;
static u_int dumpsys_pb_tenth;

static uint64_t
dumpsys_pb_threshold(u_int tenth)
{
	/* Round up without multiplying the full dump size. */
	return (dumpsys_pb_size / 10 * tenth +
	    howmany(dumpsys_pb_size % 10 * tenth, 10));
}

/* Reset the progress bar for a dump of dumpsize. */
void
dumpsys_pb_init(uint64_t dumpsize)
{
	dumpsys_pb_size = dumpsize;
	dumpsys_pb_written = 0;
	dumpsys_pb_tenth = 1;
	dumpsys_pb_next = dumpsys_pb_threshold(dumpsys_pb_tenth);
}

/* Print every ten-percent milestone crossed by the latest write. */
void
dumpsys_pb_progress(size_t delta)
{
	dumpsys_pb_written += delta;
	while (dumpsys_pb_tenth <= 10 && dumpsys_pb_written >= dumpsys_pb_next) {
		printf("..%u%%", dumpsys_pb_tenth * 10);
		if (++dumpsys_pb_tenth <= 10)
			dumpsys_pb_next = dumpsys_pb_threshold(dumpsys_pb_tenth);
	}
}
#endif /* MINIDUMP_PAGE_TRACKING == 1 */
