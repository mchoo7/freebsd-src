/*
 * Copyright (c) 2026 FreeBSD Foundation
 *
 * This software was developed by Minsoo Choo under sponsorship from the
 * FreeBSD Foundation.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef _SYS_ELF_KERNEL_H_
#define	_SYS_ELF_KERNEL_H_

#include <sys/types.h>

/* Fixed-width ELF note descriptors, in the byte order of the core. */
#define	FREEBSD_KERNEL_NOTE_VERSION	1

struct freebsd_kernel_info {
	uint32_t	version;
	uint32_t	pagesize;
	uint32_t	dumptid;
	uint32_t	panictid;	/* Zero for a requested dump. */
	uint64_t	linkbase;
	uint64_t	runtimebase;
	char		panic[192];
	uint32_t	build_id_len;
	uint8_t		build_id[32];
	uint32_t	reserved;
	uint64_t	dmapbase;	/* VA corresponding to PA zero. */
	uint64_t	dmapsize;	/* Exclusive PA limit, zero without a direct map. */
};

#define	FREEBSD_KERNEL_PCB_NONE		0
#define	FREEBSD_KERNEL_PCB_SWITCH	1
#define	FREEBSD_KERNEL_PCB_SAVECTX	2

struct freebsd_kernel_pcb {
	uint32_t	version;
	uint32_t	source;
	uint32_t	pid;
	int32_t		cpu;
	char		comm[20];
	uint32_t	reserved;
	/* MD validity mask. On RISC ports, one bit per gregset word. */
	uint64_t	valid;
};

#endif /* _SYS_ELF_KERNEL_H_ */
