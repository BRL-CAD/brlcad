/*                           V L B . C
 * BRL-CAD
 *
 * Copyright (c) 2004-2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */

#include "common.h"

#include <string.h>

#include "bu/log.h"
#include "bu/malloc.h"
#include "bu/vlb.h"
#include "bu/vls.h"


#define VLB_BLOCK_SIZE 512


void
bu_vlb_init(struct bu_vlb *vlb)
{
    vlb->buf = (uint8_t *)bu_calloc(1, VLB_BLOCK_SIZE, "bu_vlb");
    vlb->bufCapacity = VLB_BLOCK_SIZE;
    vlb->nextByte = 0;
    vlb->magic = BU_VLB_MAGIC;
}


void
bu_vlb_initialize(struct bu_vlb *vlb, size_t initialSize)
{
    if (UNLIKELY(initialSize <= 0)) {
	bu_log("bu_vlb_initialize: WARNING - illegal initial size (%zu), ignored\n", initialSize);
	bu_vlb_init(vlb);
	return;
    }
    vlb->buf = (uint8_t *)bu_calloc(1, initialSize, "bu_vlb");
    vlb->bufCapacity = initialSize;
    vlb->nextByte = 0;
    vlb->magic = BU_VLB_MAGIC;
}


void
bu_vlb_write(struct bu_vlb *vlb, const unsigned char *start, size_t len)
{
    size_t additional;
    size_t blocks;
    size_t currCapacity;
    size_t new_length;
    size_t source_offset = 0;
    int source_is_internal = 0;

    BU_CKMAG(vlb, BU_VLB_MAGIC, "magic for bu_vlb");

    if (len == 0)
	return;
    if (!start)
	bu_bomb("bu_vlb_write() requires a source buffer\n");
    if (len > SIZE_MAX - vlb->nextByte)
	bu_bomb("bu_vlb_write() length is too large\n");

    if (vlb->buf && vlb->bufCapacity) {
	uintptr_t buffer_address = (uintptr_t)vlb->buf;
	uintptr_t source_address = (uintptr_t)start;
	if (source_address >= buffer_address &&
	    source_address - buffer_address < vlb->bufCapacity) {
	    source_offset = (size_t)(source_address - buffer_address);
	    if (len > vlb->bufCapacity - source_offset)
		bu_bomb("bu_vlb_write() source range is outside the buffer\n");
	    source_is_internal = 1;
	}
    }

    new_length = vlb->nextByte + len;
    if (new_length == SIZE_MAX)
	bu_bomb("bu_vlb_write() length is too large\n");

    currCapacity = vlb->bufCapacity;

    if (currCapacity <= new_length) {
	additional = new_length - currCapacity + 1;
	blocks = additional / VLB_BLOCK_SIZE;
	if (additional % VLB_BLOCK_SIZE)
	    blocks++;
	if (blocks > SIZE_MAX / VLB_BLOCK_SIZE)
	    bu_bomb("bu_vlb_write() capacity is too large\n");
	additional = blocks * VLB_BLOCK_SIZE;
	if (currCapacity > SIZE_MAX - additional)
	    bu_bomb("bu_vlb_write() capacity is too large\n");
	currCapacity += additional;
	vlb->buf = (uint8_t *)bu_realloc(vlb->buf, currCapacity, "enlarging vlb");
	vlb->bufCapacity = currCapacity;
    }

    if (source_is_internal)
	start = vlb->buf + source_offset;

    memmove(&vlb->buf[vlb->nextByte], start, len);
    vlb->nextByte = new_length;
}


void
bu_vlb_reset(struct bu_vlb *vlb)
{
    BU_CKMAG(vlb, BU_VLB_MAGIC, "magic for bu_vlb");
    vlb->nextByte = 0;
}


unsigned char *
bu_vlb_addr(struct bu_vlb *vlb)
{
    BU_CKMAG(vlb, BU_VLB_MAGIC, "magic for bu_vlb");
    return vlb->buf;
}


size_t
bu_vlb_buflen(struct bu_vlb *vlb)
{
    BU_CKMAG(vlb, BU_VLB_MAGIC, "magic for bu_vlb");
    return vlb->nextByte;
}


void
bu_vlb_free(struct bu_vlb *vlb)
{
    BU_CKMAG(vlb, BU_VLB_MAGIC, "magic for bu_vlb");
    bu_free(vlb->buf, "vlb");

    vlb->buf = NULL;
    vlb->bufCapacity = 0;
    vlb->nextByte = (size_t)-1;
    vlb->magic = 0;
}


void
bu_vlb_print(struct bu_vlb *vlb, FILE *fd)
{
    size_t ret;

    BU_CKMAG(vlb, BU_VLB_MAGIC, "magic for bu_vlb");

    ret = fwrite(vlb->buf, 1, vlb->nextByte, fd);
    if (ret != vlb->nextByte)
	perror("fwrite failed");
}


void
bu_pr_vlb(const char *title, const struct bu_vlb *vlb)
{
    size_t i;
    unsigned char *c;
    struct bu_vls v = BU_VLS_INIT_ZERO;

    BU_CKMAG(vlb, BU_VLB_MAGIC, "magic for bu_vlb");

    /* optional title */
    if (title) {
	bu_vls_strcat(&v, title);
	bu_vls_strcat(&v, ": ");
    }

    /* print each byte to string buffer */
    c = vlb->buf;
    for (i=0; i<vlb->nextByte; i++) {
	bu_vls_printf(&v, "%02x ", *c);
	c++;
    }

    /* print as one call */
    bu_log("%s", bu_vls_addr(&v));

    bu_vls_free(&v);
}


/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
