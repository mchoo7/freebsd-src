/*-
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Copyright (c) 2002 Poul-Henning Kamp
 * Copyright (c) 2002 Networks Associates Technology, Inc.
 * All rights reserved.
 *
 * This software was developed for the FreeBSD Project by Poul-Henning Kamp
 * and NAI Labs, the Security Research Division of Network Associates, Inc.
 * under DARPA/SPAWAR contract N66001-01-C-8035 ("CBOSS"), as part of the
 * DARPA CHATS research program.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. The names of the authors may not be used to endorse or promote
 *    products derived from this software without specific prior written
 *    permission.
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

#ifndef _SYS_KERNELDUMP_H
#define _SYS_KERNELDUMP_H

#include <sys/param.h>
#include <sys/conf.h>

#include <machine/endian.h>

#if BYTE_ORDER == LITTLE_ENDIAN
#define	dtoh32(x)	__bswap32(x)
#define	dtoh64(x)	__bswap64(x)
#define	htod32(x)	__bswap32(x)
#define	htod64(x)	__bswap64(x)
#elif BYTE_ORDER == BIG_ENDIAN
#define	dtoh32(x)	(x)
#define	dtoh64(x)	(x)
#define	htod32(x)	(x)
#define	htod64(x)	(x)
#endif

/*
 * Don't touch the first KERNELDUMP_METADATA_SIZE bytes on the dump device.
 * This is to protect us from metadata and metadata from us.
 */
#define	KERNELDUMP_METADATA_SIZE	(64 * 1024)

#define	KERNELDUMP_COMP_NONE		0
#define	KERNELDUMP_COMP_GZIP		1
#define	KERNELDUMP_COMP_ZSTD		2

#define	KERNELDUMP_ENC_NONE		0
#define	KERNELDUMP_ENC_AES_256_CBC	1
#define	KERNELDUMP_ENC_CHACHA20		2

#define	KERNELDUMP_BUFFER_SIZE		4096
#define	KERNELDUMP_IV_MAX_SIZE		32
#define	KERNELDUMP_KEY_MAX_SIZE		64
#define	KERNELDUMP_ENCKEY_MAX_SIZE	(16384 / 8)

/*
 * All uintX_t fields are in dump byte order, which is the same as
 * network byte order. Use the macros defined above to read or
 * write the fields.
 */
struct kerneldumpheader {
	char		magic[20];
#define	KERNELDUMPMAGIC		"FreeBSD Kernel Dump"
#define	TEXTDUMPMAGIC		"FreeBSD Text Dump"
#define	KERNELDUMPMAGIC_CLEARED	"Cleared Kernel Dump"
	char		architecture[12];
	uint32_t	version;
#define	KERNELDUMPVERSION		4
#define	KERNELDUMP_TEXT_VERSION		4
	uint32_t	architectureversion;
#define	KERNELDUMP_AARCH64_VERSION	1
#define	KERNELDUMP_AMD64_VERSION	2
#define	KERNELDUMP_ARM_VERSION		1
#define	KERNELDUMP_I386_VERSION		2
#define	KERNELDUMP_MIPS_VERSION		1
#define	KERNELDUMP_POWERPC_VERSION	1
#define	KERNELDUMP_RISCV_VERSION	1
#define	KERNELDUMP_SPARC64_VERSION	1
	uint64_t	dumplength;		/* excl headers */
	uint64_t	dumptime;
	uint32_t	dumpkeysize;
	uint32_t	blocksize;
	char		hostname[64];
	char		versionstring[192];
	char		panicstring[175];
	uint8_t		compression;
	uint64_t	dumpextent;
	char		unused[4];
	uint32_t	parity;
};

struct kerneldumpkey {
	uint8_t		kdk_encryption;
	uint8_t		kdk_iv[KERNELDUMP_IV_MAX_SIZE];
	uint32_t	kdk_encryptedkeysize;
	uint8_t		kdk_encryptedkey[];
} __packed;

/*
 * Parity calculation is endian insensitive.
 */
static __inline u_int32_t
kerneldump_parity(struct kerneldumpheader *kdhp)
{
	uint32_t *up, parity;
	u_int i;

	up = (uint32_t *)kdhp;
	parity = 0;
	for (i = 0; i < sizeof *kdhp; i += sizeof *up)
		parity ^= *up++;
	return (parity);
}

#ifdef _KERNEL
struct dump_pa {
	vm_paddr_t pa_start;
	vm_paddr_t pa_size;
};

struct minidumpstate {
	struct msgbuf	*msgbufp;
	struct bitset	*dump_bitset;
};

/* Shared dump functions */
int dump(struct dumperinfo *);

enum dump_format {
	DUMP_FULL,
	DUMP_MINI,
	DUMP_ELF,
};
extern int dump_format;
bool dump_pmap_supported(void);

size_t dump_select_pages(struct bitset *, vm_offset_t, uint32_t *);
uint32_t dump_select_pages_machdep(struct bitset *, vm_offset_t);

struct dump_page_iter {
	const vm_paddr_t *ram;
	struct bitset *bits;
	long nbits;
	long bit, first;
};

bool dump_page_next(struct dump_page_iter *, vm_paddr_t *);
int dump_write_buf(struct dumperinfo *, void *, size_t);
int dump_write_pages(struct dumperinfo *, struct bitset *, long,
    const vm_paddr_t *);
void *dump_map_pages(const vm_paddr_t *, u_int, bool);

void dump_pb_init(uint64_t);
void dump_pb_update(size_t);

/* Full dump */
int dump_full(struct dumperinfo *);

void dump_full_map_chunk(vm_paddr_t, size_t, void **);
void dump_full_gen_pa_init(void);
struct dump_pa *dump_full_gen_pa_next(struct dump_pa *);
void dump_full_gen_wbinv_all(void);
void dump_full_gen_unmap_chunk(vm_paddr_t, size_t, void *);
int dump_full_gen_write_aux_headers(struct dumperinfo *);
int dump_full_buf_write(struct dumperinfo *, char *, size_t);

/* Minidump */
int dump_mini(struct dumperinfo *, bool);
int dump_mini_machdep(struct dumperinfo *, const struct minidumpstate *);

int livedump_start(int, int, uint8_t);
int livedump_start_vnode(struct vnode *, int, uint8_t);

/* Live minidump events */
typedef void (*livedump_start_fn)(void *arg, int *errorp);
typedef void (*livedump_dump_fn)(void *arg, void *virtual, off_t offset,
    size_t len, int *errorp);
typedef void (*livedump_finish_fn)(void *arg);
EVENTHANDLER_DECLARE(livedumper_start, livedump_start_fn);
EVENTHANDLER_DECLARE(livedumper_dump, livedump_dump_fn);
EVENTHANDLER_DECLARE(livedumper_finish, livedump_finish_fn);

/* ELF dump */
struct dump_elf_stream;
struct freebsd_kernel_pcb;
struct pcb;
struct reg;

int dump_elf(struct dumperinfo *);
const vm_paddr_t *dump_elf_gen_ram(void);
extern lwpid_t dump_panictid;

/* Machine-dependent hooks. */
void dump_elf_machdep(struct bitset *);
size_t dump_elf_mapping(vm_offset_t, vm_paddr_t *, int *);
void dump_elf_thread(struct dump_elf_stream *, struct thread *, struct pcb *,
    struct freebsd_kernel_pcb *);

/* Register VA ranges, or (first VA, first PA, exclusive last PA). */
void dump_elf_range(uint64_t, uint64_t);
void dump_elf_dmap(uint64_t, uint64_t, uint64_t);
void dump_elf_select(vm_paddr_t);

void dump_elf_thread_header(struct dump_elf_stream *, struct thread *,
    const struct reg *, const void *, size_t);
void dump_elf_note(struct dump_elf_stream *, uint32_t, const void *, uint32_t);
void dump_elf_note_parts(struct dump_elf_stream *, uint32_t, const void *,
    uint32_t, const void *, uint32_t);
bool dump_elf_writing(const struct dump_elf_stream *);

#endif

#endif /* _SYS_KERNELDUMP_H */
