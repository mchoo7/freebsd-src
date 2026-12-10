/*
 * Copyright (c) 2026 FreeBSD Foundation
 *
 * This software was developed by Minsoo Choo under sponsorship from the
 * FreeBSD Foundation.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * Sparse ELF kernel crash dumps. Program headers describe mappings; each
 * selected physical page occupies exactly one page in the file.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/cons.h>
#include <sys/elf_kernel.h>
#include <sys/kernel.h>
#include <sys/kerneldump.h>
#include <sys/linker.h>
#include <sys/malloc.h>
#include <sys/msgbuf.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/procfs.h>
#include <sys/smp.h>
#include <sys/watchdog.h>

#include <vm/vm.h>
#include <vm/vm_param.h>
#include <vm/pmap.h>
#include <vm/vm_dumpset.h>

#include <machine/elf.h>
#include <machine/dump.h>
#include <machine/md_var.h>
#include <machine/pcb.h>

extern struct pcb dumppcb;
extern lwpid_t dumptid;
extern char __build_id_start[], __build_id_end[];

#if BYTE_ORDER == LITTLE_ENDIAN
#define DUMP_ELF_DATA ELFDATA2LSB
#else
#define DUMP_ELF_DATA ELFDATA2MSB
#endif

CTASSERT(sizeof(struct freebsd_kernel_info) == 280);
CTASSERT(sizeof(struct freebsd_kernel_pcb) == 48);

static const vm_paddr_t *ram;
static long nbits;
static struct bitset *pages;
static size_t *word_rank;
static char *messages;
static char block[PAGE_SIZE] __aligned(PAGE_SIZE);

/* Ports without VM page tracking can supply their installed RAM ranges. */
__weak_symbol const vm_paddr_t *
dump_elf_ram(void)
{
	return (dump_avail);
}

static void
dump_elf_init(void *unused __unused)
{
	int i;

	ram = dump_elf_ram();
	if (ram == NULL)
		return;

	for (i = 0; ram[i + 1] != 0; i += 2)
		nbits += howmany(ram[i + 1], PAGE_SIZE) - atop(ram[i]);
	if (nbits == 0)
		return;

	pages = BITSET_ALLOC(nbits, M_TEMP, M_WAITOK);
	word_rank = mallocarray(howmany(nbits, LONG_BIT), sizeof(*word_rank),
	    M_TEMP, M_WAITOK);
	messages = malloc(msgbufsize, M_TEMP, M_WAITOK);
}
SYSINIT(dump_elf, SI_SUB_VM_CONF, SI_ORDER_ANY, dump_elf_init, NULL);

struct dump_elf_stream {
	struct dumperinfo *di;	/* NULL during sizing. */
	uint64_t pos;
	int error;
};

static void
emit_bytes(struct dump_elf_stream *s, const void *data, size_t len)
{
	const char *p = data;
	size_t off, n;

	if (s->di == NULL) {
		s->pos += len;
		return;
	}

	while (len != 0 && s->error == 0) {
		off = s->pos & PAGE_MASK;
		n = MIN(len, PAGE_SIZE - off);
		if (p != NULL) {
			memcpy(block + off, p, n);
			p += n;
		} else
			bzero(block + off, n);

		s->pos += n;
		len -= n;
		if ((s->pos & PAGE_MASK) == 0)
			s->error = dump_append(s->di, block, PAGE_SIZE);
	}
}

void
dump_elf_note_parts(struct dump_elf_stream *s, uint32_t type,
    const void *prefix, uint32_t prefixsz, const void *data, uint32_t datasz)
{
	const char owner[] = "FreeBSD";
	uint32_t size = prefixsz + datasz;
	Elf_Note hdr = { sizeof(owner), size, type };

	emit_bytes(s, &hdr, sizeof(hdr));
	emit_bytes(s, owner, sizeof(owner));
	emit_bytes(s, prefix, prefixsz);
	emit_bytes(s, data, datasz);
	emit_bytes(s, NULL, roundup2(size, 4) - size);
}

void
dump_elf_note(struct dump_elf_stream *s, uint32_t type, const void *desc,
    uint32_t size)
{
	dump_elf_note_parts(s, type, desc, size, NULL, 0);
}

bool
dump_elf_writing(const struct dump_elf_stream *s)
{
	return (s->di != NULL);
}

void
dump_elf_thread_header(struct dump_elf_stream *s, struct thread *td,
    const struct reg *regs, const void *ctx, size_t ctxsize)
{
	prstatus_t st = {
		.pr_version = PRSTATUS_VERSION,
		.pr_statussz = sizeof(st),
		.pr_gregsetsz = sizeof(st.pr_reg),
		.pr_fpregsetsz = sizeof(fpregset_t),
		.pr_osreldate = __FreeBSD_version,
		.pr_pid = td->td_tid,
	};
	thrmisc_t misc = { 0 };

	st.pr_reg = *regs;
	strlcpy(misc.pr_tname, td->td_name, sizeof(misc.pr_tname));

	dump_elf_note(s, NT_PRSTATUS, &st, sizeof(st));
	dump_elf_note(s, NT_THRMISC, &misc, sizeof(misc));
	dump_elf_note(s, NT_FREEBSD_KERNEL_PCB, ctx, ctxsize);
}

static void
emit_thread_notes(struct dump_elf_stream *s, struct thread *td)
{
	struct freebsd_kernel_pcb ctx = {
		.version = FREEBSD_KERNEL_NOTE_VERSION,
		.cpu = td->td_oncpu,
		.pid = td->td_proc->p_pid,
	};
	struct pcb *pcb = NULL;

	if (td == curthread) {
		pcb = &dumppcb;
		ctx.source = FREEBSD_KERNEL_PCB_SAVECTX;
	} else if (ctx.cpu == NOCPU && td->td_lock != &blocked_lock &&
	    TD_GET_STATE(td) != TDS_INACTIVE) {
		pcb = td->td_pcb;
		ctx.source = FREEBSD_KERNEL_PCB_SWITCH;
	}
#ifdef SMP
	else if (ctx.cpu >= 0 && ctx.cpu <= mp_maxid &&
	    CPU_ISSET(ctx.cpu, &stopped_cpus) &&
	    pcpu_find(ctx.cpu)->pc_curthread == td) {
		pcb = &stoppcbs[ctx.cpu];
		ctx.source = FREEBSD_KERNEL_PCB_SAVECTX;
	}
#endif
	if (pcb == NULL)
		ctx.source = FREEBSD_KERNEL_PCB_NONE;

	strlcpy(ctx.comm, td->td_proc->p_comm, sizeof(ctx.comm));
	dump_elf_thread(s, td, pcb, &ctx);
}

static void
emit_core_notes(struct dump_elf_stream *s,
    const struct freebsd_kernel_info *info, u_int msglen)
{
	struct proc *p;
	struct thread *td;
	u_long bucket;
	int np, nt;

	dump_elf_note(s, NT_FREEBSD_KERNEL_INFO, info, sizeof(*info));
	dump_elf_note(s, NT_FREEBSD_KERNEL_MSGBUF, messages, msglen);

	emit_thread_notes(s, curthread);

	/* An exiting process can still run after removal from allproc. */
	np = 0;
	for (bucket = 0; bucket <= pidhash; bucket++) {
		LIST_FOREACH(p, &pidhashtbl[bucket], p_hash) {
			if (++np > maxproc + 1) {
				s->error = EINVAL;
				return;
			}
			nt = 0;
			FOREACH_THREAD_IN_PROC(p, td) {
				if (++nt > p->p_numthreads + 1) {
					s->error = EINVAL;
					return;
				}
				if (td != curthread)
					emit_thread_notes(s, td);
			}
		}
	}
}

/* Physical RAM is indexed densely across the holes in the address space. */
static bool
page_index(vm_paddr_t pa, long *bit)
{
	int i;

	*bit = 0;
	for (i = 0; ram[i + 1] != 0; i += 2) {
		if (pa >= ram[i] && pa < ram[i + 1]) {
			*bit += atop(pa) - atop(ram[i]);
			return (true);
		}
		*bit += howmany(ram[i + 1], PAGE_SIZE) - atop(ram[i]);
	}
	return (false);
}

void
dump_elf_select(vm_paddr_t pa)
{
	long bit;

	if (page_index(pa, &bit))
		BIT_SET(nbits, bit, pages);
}

static bool
page_rank(vm_paddr_t pa, size_t *rank)
{
	unsigned long mask;
	long bit, word;

	if (!page_index(pa, &bit) || !BIT_ISSET(nbits, bit, pages))
		return (false);

	word = bit / LONG_BIT;
	mask = 1UL << (bit % LONG_BIT);
	*rank = word_rank[word] + bitcountl(pages->__bits[word] & (mask - 1));
	return (true);
}

struct page_iter {
	long bit, first;
	int region;
};

/* Advance both cursors monotonically, even on discontiguous NUMA systems. */
static bool
page_next(struct page_iter *it, vm_paddr_t *pa)
{
	long end;

	it->bit = BIT_FFS_AT(nbits, pages, it->bit);
	if (it->bit == 0)
		return (false);

	for (;;) {
		end = it->first + howmany(ram[it->region + 1], PAGE_SIZE) -
		    atop(ram[it->region]);
		if (it->bit - 1 < end)
			break;
		it->region += 2;
		it->first = end;
	}

	*pa = trunc_page(ram[it->region]) +
	    ptoa((vm_paddr_t)(it->bit - 1 - it->first));
	return (true);
}

static struct region {
	uint64_t start, end;
	bool direct;
} regions[PHYS_AVAIL_COUNT];
static unsigned nregions;
static bool range_error;
static uint64_t dmapbase, dmapsize;

void
dump_elf_range(uint64_t start, uint64_t end)
{
	if (start >= end || (start | end) % PAGE_SIZE != 0 ||
	    nregions == nitems(regions)) {
		range_error = true;
		return;
	}

	regions[nregions++] = (struct region){start, end, false};
}

void
dump_elf_dmap(uint64_t va, uint64_t firstpa, uint64_t endpa)
{
	dump_elf_range(va, va + (endpa - firstpa));
	if (!range_error)
		regions[nregions - 1].direct = true;

	dmapbase = va - firstpa;
	dmapsize = endpa;
}

static int
region_cmp(const void *a, const void *b)
{
	const struct region *ra = a, *rb = b;

	return ((ra->start > rb->start) - (ra->start < rb->start));
}

/* Reduced dumps may describe overlapping parts of kernel VM. */
static int
merge_regions(void)
{
	unsigned i, count;
	struct region *prev;

	qsort(regions, nregions, sizeof(regions[0]), region_cmp);

	count = 0;
	for (i = 0; i < nregions; i++) {
		if (count != 0) {
			prev = &regions[count - 1];
			if (regions[i].start < prev->end) {
				if (prev->direct || regions[i].direct)
					return (EINVAL);
				prev->end = MAX(prev->end, regions[i].end);
				continue;
			}
		}
		regions[count++] = regions[i];
	}

	nregions = count;
	return (0);
}

struct loads {
	struct dump_elf_stream *s;
	uint64_t dataoff;
	Elf_Phdr pending;
};

static void
page_append(struct loads *l, vm_offset_t va, vm_paddr_t pa, size_t rank,
    int flags, unsigned type)
{
	Elf_Phdr *p = &l->pending;
	uint64_t off = l->dataoff + ptoa((uint64_t)rank);

	if ((uint64_t)(Elf_Addr)pa != pa || (uint64_t)(Elf_Off)off != off) {
		l->s->error = EFBIG;
		return;
	}

	if (p->p_filesz != 0 && p->p_type == type &&
	    (type == PT_FREEBSD_DUMP_PHYS || p->p_vaddr + p->p_filesz == va) &&
	    p->p_paddr + p->p_filesz == pa && p->p_flags == flags &&
	    p->p_offset + p->p_filesz == off) {
		p->p_filesz += PAGE_SIZE;
		p->p_memsz += PAGE_SIZE;
		return;
	}

	if (p->p_filesz != 0)
		emit_bytes(l->s, p, sizeof(*p));
	*p = (Elf_Phdr){
		.p_type = type, .p_flags = flags, .p_offset = off,
		.p_vaddr = va, .p_paddr = pa, .p_align = PAGE_SIZE,
		.p_filesz = PAGE_SIZE, .p_memsz = PAGE_SIZE,
	};
}

static void
emit_physical_page_headers(struct loads *l, bool direct)
{
	struct page_iter it = { 0 };
	vm_paddr_t pa, mapped;
	vm_offset_t va;
	size_t rank;
	int flags;

	rank = 0;
	while (page_next(&it, &pa)) {
		va = 0;
		flags = PF_R;
		if (direct) {
			va = dmapbase + pa;
			if (pa >= dmapsize ||
			    dump_elf_mapping(va, &mapped, &flags) == 0 ||
			    flags == 0 || mapped != pa) {
				l->s->error = EFAULT;
				return;
			}
		}

		page_append(l, va, pa, rank++, flags,
		    direct ? PT_LOAD : PT_FREEBSD_DUMP_PHYS);
	}
}

static void
emit_memory_headers(struct dump_elf_stream *s, uint64_t dataoff)
{
	struct loads l = { .s = s, .dataoff = dataoff };
	uint64_t va;
	vm_paddr_t pa;
	size_t span, i, rank;
	unsigned n;
	int flags;

	if (dmapsize == 0)
		emit_physical_page_headers(&l, false);

	for (n = 0; n < nregions && s->error == 0; n++) {
		if (regions[n].direct) {
			emit_physical_page_headers(&l, true);
			continue;
		}
		for (va = regions[n].start; va < regions[n].end; va += span) {
			span = dump_elf_mapping(va, &pa, &flags);
			if (span == 0 || (span & PAGE_MASK) != 0) {
				s->error = EINVAL;
				return;
			}
			span = MIN(span, regions[n].end - va);
			if (flags != 0)
				for (i = 0; i < span; i += PAGE_SIZE)
					if (page_rank(pa + i, &rank))
						page_append(&l, va + i, pa + i,
						    rank, flags, PT_LOAD);
		}
	}

	if (l.pending.p_filesz != 0)
		emit_bytes(s, &l.pending, sizeof(l.pending));
}

static u_int
snapshot_messages(void)
{
	struct msgbuf *mb = msgbufp;
	u_int len, first, start;

	len = MIN(MSGBUF_SEQSUB(mb, mb->msg_wseq, mb->msg_rseq), mb->msg_size);
	start = MSGBUF_SEQ_TO_POS(mb, MSGBUF_SEQSUB(mb, mb->msg_wseq, len));
	first = MIN(len, mb->msg_size - start);

	memcpy(messages, mb->msg_ptr + start, first);
	memcpy(messages + first, mb->msg_ptr, len - first);
	return (len);
}

static int
write_pages(struct dumperinfo *di)
{
	struct page_iter it = { 0 };
	vm_paddr_t pa, start;
	size_t len, limit;
	int error;

	limit = MIN(rounddown2(di->maxiosize, PAGE_SIZE), MAXDUMPPGS * PAGE_SIZE);
	len = 0;
	start = 0;

	while (page_next(&it, &pa)) {
		if (len != 0 && (pa != start + len || len == limit)) {
			error = dump_append(di, dump_elf_map_chunk(start, len), len);
			if (error != 0)
				return (error);
			dump_pb_update(len);
			wdog_kern_pat(WD_LASTVAL);
			if (cncheckc() == 3)
				return (ECANCELED);
			len = 0;
		}

		if (len == 0)
			start = pa;
		len += PAGE_SIZE;
	}

	if (len == 0)
		return (0);
	error = dump_append(di, dump_elf_map_chunk(start, len), len);
	if (error == 0)
		dump_pb_update(len);
	return (error);
}

static int
write_core(struct dumperinfo *di)
{
	struct kerneldumpheader kdh;
	struct freebsd_kernel_info info = {
		.version = FREEBSD_KERNEL_NOTE_VERSION, .pagesize = PAGE_SIZE,
		.dumptid = dumptid, .panictid = dump_panictid,
		.linkbase = KERNBASE, .runtimebase = kern_relbase,
	};
	Elf_Ehdr eh = {
		.e_ident = { ELFMAG0, ELFMAG1, ELFMAG2, ELFMAG3, ELF_CLASS,
		    DUMP_ELF_DATA, EV_CURRENT, ELFOSABI_FREEBSD },
		.e_type = ET_CORE, .e_machine = EM_VALUE, .e_version = EV_CURRENT,
		.e_ehsize = sizeof(eh), .e_phoff = sizeof(eh),
		.e_phentsize = sizeof(Elf_Phdr), .e_shentsize = sizeof(Elf_Shdr),
	};
	Elf_Shdr zero = { 0 };
	Elf_Phdr ph = { .p_type = PT_NOTE, .p_align = 4, .p_flags = PF_R };
	struct dump_elf_stream hdr = { 0 }, ns = { 0 }, out = { .di = di };
	uint64_t count, dataoff, total;
	const Elf_Note *id;
	size_t i, idsize, npages;
	u_int msglen;
	int error;

	if (pages == NULL || word_rank == NULL || messages == NULL ||
	    msgbufp->msg_size > msgbufsize || msgbufp->msg_size == 0)
		return (ENXIO);
	if (di->blocksize == 0 || di->blocksize > PAGE_SIZE ||
	    PAGE_SIZE % di->blocksize != 0 ||
	    di->maxiosize < PAGE_SIZE)
		return (EINVAL);

	if (panicstr != NULL)
		strlcpy(info.panic, panicstr, sizeof(info.panic));

	/* The kernel link script exposes the GNU build ID note. */
	id = (const void *)__build_id_start;
	idsize = __build_id_end - __build_id_start;
	if (idsize >= sizeof(*id) + 4 && id->n_type == NT_GNU_BUILD_ID &&
	    id->n_namesz == 4 && memcmp(id + 1, "GNU", 4) == 0 &&
	    id->n_descsz <= sizeof(info.build_id) &&
	    id->n_descsz <= idsize - sizeof(*id) - 4) {
		info.build_id_len = id->n_descsz;
		memcpy(info.build_id, __build_id_start + sizeof(*id) + 4,
		    id->n_descsz);
	}

	msglen = snapshot_messages();
	if (ram == dump_avail && vm_page_dump != NULL)
		BIT_COPY_STORE_REL(nbits, vm_page_dump, pages);
	else
		BIT_ZERO(nbits, pages);

	nregions = 0;
	range_error = false;
	dmapbase = dmapsize = 0;
	dump_elf_machdep(pages);
	if (range_error)
		return (EINVAL);
	error = merge_regions();
	if (error != 0)
		return (error);

	info.dmapbase = dmapbase;
	info.dmapsize = dmapsize;
	npages = 0;
	for (i = 0; i < howmany(nbits, LONG_BIT); i++) {
		word_rank[i] = npages;
		npages += bitcountl(pages->__bits[i]);
	}

	emit_memory_headers(&hdr, 0);
	if (hdr.error != 0)
		return (hdr.error);
	emit_core_notes(&ns, &info, msglen);
	if (ns.error != 0)
		return (ns.error);

	count = 1 + hdr.pos / sizeof(ph);
	if (count > UINT32_MAX || sizeof(eh) + count * sizeof(ph) +
	    sizeof(zero) > (Elf_Off)-1)
		return (EFBIG);
	ph.p_offset = sizeof(eh) + count * sizeof(ph);
	if (count >= PN_XNUM) {
		eh.e_phnum = PN_XNUM;
		eh.e_shoff = ph.p_offset;
		eh.e_shnum = 1;
		zero.sh_info = count;
		ph.p_offset += sizeof(zero);
	} else
		eh.e_phnum = count;
	ph.p_filesz = ns.pos;
	dataoff = roundup2((uint64_t)ph.p_offset + ns.pos, PAGE_SIZE);
	total = dataoff + ptoa((uint64_t)npages);
	if (total > (Elf_Off)-1 || ns.pos > (Elf_Off)-1)
		return (EFBIG);

	dump_init_header(di, &kdh, KERNELDUMPMAGIC, KERNELDUMP_ARCH_VERSION,
	    total);
	error = dump_start(di, &kdh);
	if (error != 0)
		return (error);

	emit_bytes(&out, &eh, sizeof(eh));
	emit_bytes(&out, &ph, sizeof(ph));
	emit_memory_headers(&out, dataoff);
	if (eh.e_shnum != 0)
		emit_bytes(&out, &zero, sizeof(zero));
	if (out.error != 0 || out.pos != ph.p_offset)
		return (out.error != 0 ? out.error : EINVAL);

	emit_core_notes(&out, &info, msglen);
	if (out.error != 0 || out.pos != ph.p_offset + ns.pos)
		return (out.error != 0 ? out.error : EINVAL);
	emit_bytes(&out, NULL, dataoff - out.pos);
	if (out.error != 0)
		return (out.error);

	dump_pb_init(total);
	dump_pb_update(dataoff);
	error = write_pages(di);
	printf("\n");
	if (error != 0)
		return (error);
	return (dump_finish(di, &kdh));
}

int
dump_elf(struct dumperinfo *di)
{
	register_t intr;
	bool was_stopped;
	int error;
#ifdef SMP
	cpuset_t stop;
#endif

	/* As in kdb_trap(), quiesce scheduling and use polled dump I/O. */
	intr = intr_disable();
	was_stopped = SCHEDULER_STOPPED();
#ifdef SMP
	CPU_ZERO(&stop);
	if (smp_started) {
		CPU_ANDNOT(&stop, &all_cpus, &stopped_cpus);
		CPU_CLR(curcpu, &stop);
		if (!CPU_EMPTY(&stop))
			stop_cpus_hard(stop);
	}
	if (!CPU_SUBSET(&stopped_cpus, &stop)) {
		error = EBUSY;
		goto resume;
	}
#endif

	scheduler_stopped = true;
	error = write_core(di);
	scheduler_stopped = was_stopped;
#ifdef SMP
resume:
	CPU_AND(&stop, &stop, &stopped_cpus);
	if (!CPU_EMPTY(&stop))
		restart_cpus(stop);
#endif

	intr_restore(intr);
	if (error != 0)
		printf("ELF kernel dump failed (error %d)\n", error);
	return (error);
}
