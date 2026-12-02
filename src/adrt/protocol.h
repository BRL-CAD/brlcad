/*                      P R O T O C O L . H
 * BRL-CAD / ADRT
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */

#ifndef ADRT_PROTOCOL_H
#define ADRT_PROTOCOL_H

#include "common.h"

#include <stddef.h>
#include <stdint.h>

#include "tienet.h"

__BEGIN_DECLS

#define ADRT_PROTOCOL_MAGIC 0x41445254UL
#define ADRT_PROTOCOL_VERSION 3
#define ADRT_PROTOCOL_HELLO_SIZE 12
#define ADRT_PROTOCOL_ENVELOPE_VERSION 1
#define ADRT_PROTOCOL_ENVELOPE_SIZE 8
/* Bound allocations while retaining support for large rendered images. */
#define ADRT_PROTOCOL_MAX_PAYLOAD (1024U * 1024U * 1024U)
#define ADRT_PROTOCOL_WORK_HEADER_SIZE 3
#define ADRT_PROTOCOL_SCALAR_SIZE 8
#define ADRT_PROTOCOL_TILE_SIZE 12

enum adrt_protocol_role {
    ADRT_ROLE_OBSERVER = 1,
    ADRT_ROLE_WORKER = 2
};

enum adrt_protocol_capability {
    ADRT_CAPABILITY_ZLIB = 1U << 0
};

#define ADRT_PROTOCOL_CAPABILITIES ADRT_CAPABILITY_ZLIB

enum adrt_protocol_encoding {
    ADRT_ENCODING_NONE = 0,
    ADRT_ENCODING_ZLIB = 1
};

enum adrt_worker_message {
    ADRT_WORKER_HELLO = 1,
    ADRT_WORKER_HELLO_ACK,
    ADRT_WORKER_WORK,
    ADRT_WORKER_RESULT,
    ADRT_WORKER_COMPLETE
};

enum adrt_observer_message {
    ADRT_OBSERVER_HELLO = 16,
    ADRT_OBSERVER_HELLO_ACK,
    ADRT_OBSERVER_REQUEST_WORKSPACE,
    ADRT_OBSERVER_WORKSPACE,
    ADRT_OBSERVER_LOAD,
    ADRT_OBSERVER_WORK,
    ADRT_OBSERVER_RESULT,
    ADRT_OBSERVER_ACK,
    ADRT_OBSERVER_SHUTDOWN,
    ADRT_OBSERVER_COMPLETE,
    ADRT_OBSERVER_ERROR
};

void adrt_protocol_pack_hello(char *buffer, uint16_t role,
	uint32_t capabilities);
int adrt_protocol_validate_hello(const char *buffer, size_t size, uint16_t role,
	uint32_t *capabilities);
int adrt_protocol_wrap_payload(tienet_buffer_t *output, const void *input,
	size_t input_size, uint32_t capabilities);
int adrt_protocol_unwrap_payload(tienet_buffer_t *output, const void *input,
	size_t input_size, uint32_t capabilities);
int adrt_protocol_encode_work(tienet_buffer_t *output, const void *input,
	size_t input_size);
int adrt_protocol_decode_work(tienet_buffer_t *output, const void *input,
	size_t input_size);
int adrt_protocol_encode_observer_work(tienet_buffer_t *output,
	const void *input, size_t input_size);
int adrt_protocol_decode_observer_work(tienet_buffer_t *output,
	const void *input, size_t input_size);
int adrt_protocol_encode_result(tienet_buffer_t *output, const void *input,
	size_t input_size);
int adrt_protocol_decode_result(tienet_buffer_t *output, const void *input,
	size_t input_size);

__END_DECLS

#endif

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
