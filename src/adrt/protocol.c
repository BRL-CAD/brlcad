/*                      P R O T O C O L . C
 * BRL-CAD / ADRT
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */

#include "common.h"

#include <limits.h>
#include <string.h>

#include "bu/cv.h"
#include "pkg.h"
#include "rt/tie.h"

#include "adrt.h"
#include "camera.h"
#include "protocol.h"
#include "render_internal.h"

#include <zlib.h>

#if SIZEOF_NETWORK_DOUBLE != ADRT_PROTOCOL_SCALAR_SIZE
#  error "ADRT protocol requires eight-byte IEEE network doubles"
#endif


struct adrt_reader {
    const unsigned char *data;
    size_t size;
    size_t offset;
};


static int
adrt_read_bytes(struct adrt_reader *reader, void *output, size_t size)
{
    if (reader->offset > reader->size ||
	size > reader->size - reader->offset)
	return 0;
    if (output)
	memcpy(output, reader->data + reader->offset, size);
    reader->offset += size;
    return 1;
}


static int
adrt_write_bytes(tienet_buffer_t *output, const void *data, size_t size)
{
    size_t needed;

    if (size > UINT32_MAX - output->ind)
	return 0;
    needed = output->ind + size;
    TIENET_BUFFER_SIZE((*output), needed);
    if (size)
	memcpy(output->data + output->ind, data, size);
    output->ind = (uint32_t)needed;
    return 1;
}


static int
adrt_read_host_u8(struct adrt_reader *reader, uint8_t *value)
{
    return adrt_read_bytes(reader, value, sizeof(*value));
}


static int
adrt_read_host_u16(struct adrt_reader *reader, uint16_t *value)
{
    return adrt_read_bytes(reader, value, sizeof(*value));
}


static int
adrt_read_host_u32(struct adrt_reader *reader, uint32_t *value)
{
    return adrt_read_bytes(reader, value, sizeof(*value));
}


static int
adrt_write_host_u8(tienet_buffer_t *output, uint8_t value)
{
    return adrt_write_bytes(output, &value, sizeof(value));
}


static int
adrt_write_host_u16(tienet_buffer_t *output, uint16_t value)
{
    return adrt_write_bytes(output, &value, sizeof(value));
}


static int
adrt_write_host_u32(tienet_buffer_t *output, uint32_t value)
{
    return adrt_write_bytes(output, &value, sizeof(value));
}


static int
adrt_read_net_u8(struct adrt_reader *reader, uint8_t *value)
{
    return adrt_read_host_u8(reader, value);
}


static int
adrt_read_net_u16(struct adrt_reader *reader, uint16_t *value)
{
    char bytes[2];

    if (!adrt_read_bytes(reader, bytes, sizeof(bytes)))
	return 0;
    *value = (uint16_t)pkg_gshort(bytes);
    return 1;
}


static int
adrt_read_net_u32(struct adrt_reader *reader, uint32_t *value)
{
    char bytes[4];

    if (!adrt_read_bytes(reader, bytes, sizeof(bytes)))
	return 0;
    *value = (uint32_t)pkg_glong(bytes);
    return 1;
}


static int
adrt_write_net_u8(tienet_buffer_t *output, uint8_t value)
{
    return adrt_write_host_u8(output, value);
}


static int
adrt_write_net_u16(tienet_buffer_t *output, uint16_t value)
{
    char bytes[2];

    (void)pkg_pshort(bytes, value);
    return adrt_write_bytes(output, bytes, sizeof(bytes));
}


static int
adrt_write_net_u32(tienet_buffer_t *output, uint32_t value)
{
    char bytes[4];

    (void)pkg_plong(bytes, value);
    return adrt_write_bytes(output, bytes, sizeof(bytes));
}


static int
adrt_read_host_float(struct adrt_reader *reader, TFLOAT *value)
{
    return adrt_read_bytes(reader, value, sizeof(*value));
}


static int
adrt_write_host_float(tienet_buffer_t *output, TFLOAT value)
{
    return adrt_write_bytes(output, &value, sizeof(value));
}


static int
adrt_read_net_float(struct adrt_reader *reader, TFLOAT *value)
{
    unsigned char bytes[SIZEOF_NETWORK_DOUBLE];
    double host_value;

    if (!adrt_read_bytes(reader, bytes, sizeof(bytes)))
	return 0;
    bu_cv_ntohd((unsigned char *)&host_value, bytes, 1);
    *value = (TFLOAT)host_value;
    return 1;
}


static int
adrt_write_net_float(tienet_buffer_t *output, TFLOAT value)
{
    unsigned char bytes[SIZEOF_NETWORK_DOUBLE];
    double host_value = (double)value;

    bu_cv_htond(bytes, (const unsigned char *)&host_value, 1);
    return adrt_write_bytes(output, bytes, sizeof(bytes));
}


static int
adrt_read_host_vector(struct adrt_reader *reader, TIE_3 *vector)
{
    return adrt_read_bytes(reader, vector, sizeof(*vector));
}


static int
adrt_write_host_vector(tienet_buffer_t *output, const TIE_3 *vector)
{
    return adrt_write_bytes(output, vector, sizeof(*vector));
}


static int
adrt_read_net_vector(struct adrt_reader *reader, TIE_3 *vector)
{
    size_t axis;

    for (axis = 0; axis < 3; axis++)
	if (!adrt_read_net_float(reader, &vector->v[axis]))
	    return 0;
    return 1;
}


static int
adrt_write_net_vector(tienet_buffer_t *output, const TIE_3 *vector)
{
    size_t axis;

    for (axis = 0; axis < 3; axis++)
	if (!adrt_write_net_float(output, vector->v[axis]))
	    return 0;
    return 1;
}


static int
adrt_read_host_tile(struct adrt_reader *reader, camera_tile_t *tile)
{
    return adrt_read_bytes(reader, tile, sizeof(*tile));
}


static int
adrt_write_host_tile(tienet_buffer_t *output, const camera_tile_t *tile)
{
    return adrt_write_bytes(output, tile, sizeof(*tile));
}


static int
adrt_read_net_tile(struct adrt_reader *reader, camera_tile_t *tile)
{
    return adrt_read_net_u16(reader, &tile->orig_x) &&
	adrt_read_net_u16(reader, &tile->orig_y) &&
	adrt_read_net_u16(reader, &tile->size_x) &&
	adrt_read_net_u16(reader, &tile->size_y) &&
	adrt_read_net_u16(reader, &tile->format) &&
	adrt_read_net_u16(reader, &tile->frame);
}


static int
adrt_write_net_tile(tienet_buffer_t *output, const camera_tile_t *tile)
{
    return adrt_write_net_u16(output, tile->orig_x) &&
	adrt_write_net_u16(output, tile->orig_y) &&
	adrt_write_net_u16(output, tile->size_x) &&
	adrt_write_net_u16(output, tile->size_y) &&
	adrt_write_net_u16(output, tile->format) &&
	adrt_write_net_u16(output, tile->frame);
}


static int
adrt_read_host_string(struct adrt_reader *reader, const unsigned char **string,
	size_t *length)
{
    const unsigned char *start = reader->data + reader->offset;
    const unsigned char *terminator;

    terminator = (const unsigned char *)memchr(start, '\0',
	reader->size - reader->offset);
    if (!terminator)
	return 0;
    *string = start;
    *length = (size_t)(terminator - start);
    reader->offset += *length + 1;
    return 1;
}


static int
adrt_write_net_string(tienet_buffer_t *output, const unsigned char *string,
	size_t length)
{
    return length <= UINT32_MAX &&
	adrt_write_net_u32(output, (uint32_t)length) &&
	adrt_write_bytes(output, string, length);
}


static int
adrt_read_net_string(struct adrt_reader *reader,
	const unsigned char **string, uint32_t *length)
{
    if (!adrt_read_net_u32(reader, length) ||
	*length > reader->size - reader->offset)
	return 0;
    *string = reader->data + reader->offset;
    reader->offset += *length;
    return 1;
}


static int
adrt_write_host_string(tienet_buffer_t *output,
	const unsigned char *string, size_t length)
{
    static const unsigned char terminator = '\0';

    return adrt_write_bytes(output, string, length) &&
	adrt_write_bytes(output, &terminator, 1);
}


static size_t
adrt_frame_argument_size(uint8_t render_method)
{
    switch (ADRT_MESSAGE_MODE(render_method)) {
	case RENDER_METHOD_FLOS:
	    return sizeof(TIE_3);
	case RENDER_METHOD_SPALL:
	    return 2 * sizeof(TIE_3) + sizeof(TFLOAT);
	default:
	    return 0;
    }
}


static int
adrt_encode_frame_arguments(tienet_buffer_t *output,
	struct adrt_reader *reader, uint8_t render_method, size_t tile_offset)
{
    TIE_3 vector;
    TFLOAT value;
    const unsigned char *string;
    size_t length;

    switch (ADRT_MESSAGE_MODE(render_method)) {
	case RENDER_METHOD_FLOS:
	    return adrt_read_host_vector(reader, &vector) &&
		adrt_write_net_vector(output, &vector);
	case RENDER_METHOD_SPALL:
	    return adrt_read_host_vector(reader, &vector) &&
		adrt_write_net_vector(output, &vector) &&
		adrt_read_host_vector(reader, &vector) &&
		adrt_write_net_vector(output, &vector) &&
		adrt_read_host_float(reader, &value) &&
		adrt_write_net_float(output, value);
	case RENDER_METHOD_CUT:
	    if (!adrt_read_host_string(reader, &string, &length) ||
		reader->offset != tile_offset)
		return 0;
	    return adrt_write_net_string(output, string, length);
	default:
	    return reader->offset == tile_offset;
    }
}


static int
adrt_decode_frame_arguments(tienet_buffer_t *output,
	struct adrt_reader *reader, uint8_t render_method)
{
    TIE_3 vector;
    TFLOAT value;
    const unsigned char *string;
    uint32_t length;

    switch (ADRT_MESSAGE_MODE(render_method)) {
	case RENDER_METHOD_FLOS:
	    return adrt_read_net_vector(reader, &vector) &&
		adrt_write_host_vector(output, &vector);
	case RENDER_METHOD_SPALL:
	    return adrt_read_net_vector(reader, &vector) &&
		adrt_write_host_vector(output, &vector) &&
		adrt_read_net_vector(reader, &vector) &&
		adrt_write_host_vector(output, &vector) &&
		adrt_read_net_float(reader, &value) &&
		adrt_write_host_float(output, value);
	case RENDER_METHOD_CUT:
	    return adrt_read_net_string(reader, &string, &length) &&
		adrt_write_host_string(output, string, length);
	default:
	    return 1;
    }
}


static int
adrt_encode_load(tienet_buffer_t *output, struct adrt_reader *reader)
{
    uint8_t format;

    if (!adrt_read_host_u8(reader, &format) ||
	!adrt_write_net_u8(output, format))
	return 0;
    if (format == ADRT_LOAD_FORMAT_G) {
	int object_count;
	const unsigned char *string;
	size_t length;
	int index;

	if (!adrt_read_bytes(reader, &object_count, sizeof(object_count)) ||
	    object_count < 1 ||
	    !adrt_write_net_u32(output, (uint32_t)object_count))
	    return 0;
	for (index = -1; index < object_count; index++) {
	    if (!adrt_read_host_string(reader, &string, &length) ||
		!adrt_write_net_string(output, string, length))
		return 0;
	}
	return reader->offset == reader->size;
    }
    return reader->size - reader->offset <= UINT32_MAX &&
	adrt_write_net_u32(output,
	    (uint32_t)(reader->size - reader->offset)) &&
	adrt_write_bytes(output, reader->data + reader->offset,
	    reader->size - reader->offset);
}


static int
adrt_decode_load(tienet_buffer_t *output, struct adrt_reader *reader)
{
    uint8_t format;

    if (!adrt_read_net_u8(reader, &format) ||
	!adrt_write_host_u8(output, format))
	return 0;
    if (format == ADRT_LOAD_FORMAT_G) {
	uint32_t object_count;
	const unsigned char *string;
	uint32_t length;
	uint32_t index;
	int host_count;

	if (!adrt_read_net_u32(reader, &object_count) ||
	    object_count < 1 || object_count > INT_MAX)
	    return 0;
	host_count = (int)object_count;
	if (!adrt_write_bytes(output, &host_count, sizeof(host_count)))
	    return 0;
	for (index = 0; index <= object_count; index++) {
	    if (!adrt_read_net_string(reader, &string, &length) ||
		!adrt_write_host_string(output, string, length))
		return 0;
	}
	return reader->offset == reader->size;
    } else {
	uint32_t length;
	if (!adrt_read_net_u32(reader, &length) ||
	    length != reader->size - reader->offset)
	    return 0;
	return adrt_write_bytes(output, reader->data + reader->offset, length);
    }
}

void
adrt_protocol_pack_hello(char *buffer, uint16_t role, uint32_t capabilities)
{
    (void)pkg_plong(buffer, ADRT_PROTOCOL_MAGIC);
    (void)pkg_pshort(buffer + 4, ADRT_PROTOCOL_VERSION);
    (void)pkg_pshort(buffer + 6, role);
    (void)pkg_plong(buffer + 8, capabilities);
}


int
adrt_protocol_validate_hello(const char *buffer, size_t size, uint16_t role,
	uint32_t *capabilities)
{
    if (!buffer || size != ADRT_PROTOCOL_HELLO_SIZE)
	return 0;

    if (pkg_glong((char *)buffer) != ADRT_PROTOCOL_MAGIC ||
	pkg_gshort((char *)buffer + 4) != ADRT_PROTOCOL_VERSION ||
	pkg_gshort((char *)buffer + 6) != role)
	return 0;
    if (capabilities)
	*capabilities = (uint32_t)pkg_glong((char *)buffer + 8);
    return 1;
}


static void
adrt_protocol_write_envelope(tienet_buffer_t *output, uint8_t encoding,
	uint32_t payload_size)
{
    output->data[0] = encoding;
    output->data[1] = 0;
    (void)pkg_pshort((char *)output->data + 2,
	ADRT_PROTOCOL_ENVELOPE_VERSION);
    (void)pkg_plong((char *)output->data + 4, payload_size);
}


static int
adrt_protocol_inflate(void *output, size_t output_size, const void *input,
	size_t input_size)
{
    z_stream stream = {0};
    int status;
    int valid;

    if (input_size > UINT_MAX || output_size > UINT_MAX)
	return 0;
    stream.next_in = (Bytef *)input;
    stream.avail_in = (uInt)input_size;
    stream.next_out = (Bytef *)output;
    stream.avail_out = (uInt)output_size;
    if (inflateInit(&stream) != Z_OK)
	return 0;
    status = inflate(&stream, Z_FINISH);
    valid = status == Z_STREAM_END && !stream.avail_in &&
	stream.total_out == output_size;
    if (inflateEnd(&stream) != Z_OK)
	valid = 0;
    return valid;
}


int
adrt_protocol_wrap_payload(tienet_buffer_t *output, const void *input,
	size_t input_size, uint32_t capabilities)
{
    static const size_t compression_threshold = 128;
    size_t envelope_size;

    output->ind = 0;
    if ((!input && input_size) || input_size > ADRT_PROTOCOL_MAX_PAYLOAD)
	return 0;

    if ((capabilities & ADRT_CAPABILITY_ZLIB) &&
	input_size >= compression_threshold) {
	uLong source_size = (uLong)input_size;
	uLongf compressed_size = compressBound(source_size);

	if (compressed_size <= UINT32_MAX - ADRT_PROTOCOL_ENVELOPE_SIZE) {
	    int status;

	    TIENET_BUFFER_SIZE((*output), ADRT_PROTOCOL_ENVELOPE_SIZE +
		compressed_size);
	    status = compress2(output->data + ADRT_PROTOCOL_ENVELOPE_SIZE,
		&compressed_size, (const Bytef *)input, source_size,
		Z_DEFAULT_COMPRESSION);
	    if (status != Z_OK)
		return 0;
	    if (compressed_size < input_size) {
		adrt_protocol_write_envelope(output, ADRT_ENCODING_ZLIB,
		    (uint32_t)input_size);
		output->ind = (uint32_t)(ADRT_PROTOCOL_ENVELOPE_SIZE +
		    compressed_size);
		return 1;
	    }
	}
    }

    envelope_size = ADRT_PROTOCOL_ENVELOPE_SIZE + input_size;
    TIENET_BUFFER_SIZE((*output), envelope_size);
    adrt_protocol_write_envelope(output, ADRT_ENCODING_NONE,
	(uint32_t)input_size);
    if (input_size)
	memcpy(output->data + ADRT_PROTOCOL_ENVELOPE_SIZE, input, input_size);
    output->ind = (uint32_t)envelope_size;
    return 1;
}


int
adrt_protocol_unwrap_payload(tienet_buffer_t *output, const void *input,
	size_t input_size, uint32_t capabilities)
{
    const unsigned char *bytes = (const unsigned char *)input;
    size_t encoded_size;
    uint32_t output_size;

    output->ind = 0;
    if (!input || input_size < ADRT_PROTOCOL_ENVELOPE_SIZE ||
	input_size > ADRT_PROTOCOL_ENVELOPE_SIZE + ADRT_PROTOCOL_MAX_PAYLOAD ||
	bytes[1] != 0 ||
	pkg_gshort((char *)bytes + 2) != ADRT_PROTOCOL_ENVELOPE_VERSION)
	return 0;
    output_size = (uint32_t)pkg_glong((char *)bytes + 4);
    if (output_size > ADRT_PROTOCOL_MAX_PAYLOAD)
	return 0;
    encoded_size = input_size - ADRT_PROTOCOL_ENVELOPE_SIZE;

    if (bytes[0] == ADRT_ENCODING_NONE) {
	if (encoded_size != output_size)
	    return 0;
	TIENET_BUFFER_SIZE((*output), output_size);
	if (output_size)
	    memcpy(output->data, bytes + ADRT_PROTOCOL_ENVELOPE_SIZE,
		output_size);
	output->ind = output_size;
	return 1;
    }
    if (bytes[0] == ADRT_ENCODING_ZLIB) {
	if (!(capabilities & ADRT_CAPABILITY_ZLIB) || !output_size ||
	    !encoded_size || encoded_size >= output_size)
	    return 0;
	TIENET_BUFFER_SIZE((*output), output_size);
	if (!adrt_protocol_inflate(output->data, output_size,
		bytes + ADRT_PROTOCOL_ENVELOPE_SIZE, encoded_size))
	    return 0;
	output->ind = output_size;
	return 1;
    }
    return 0;
}


static int
adrt_protocol_encode_work_internal(tienet_buffer_t *output,
	const void *input, size_t input_size, int include_tile)
{
    struct adrt_reader reader = {
	(const unsigned char *)input, input_size, 0
    };
    uint8_t operation;
    uint16_t workspace;

    output->ind = 0;
    if (!input || !adrt_read_host_u8(&reader, &operation) ||
	!adrt_read_host_u16(&reader, &workspace) ||
	!adrt_write_net_u8(output, operation) ||
	!adrt_write_net_u16(output, workspace))
	return 0;

    switch (operation) {
	case ADRT_WORK_INIT:
	    return adrt_encode_load(output, &reader);
	case ADRT_WORK_STATUS:
	case ADRT_WORK_MINMAX:
	    return reader.offset == reader.size;
	case ADRT_WORK_FRAME_ATTR:
	    {
		uint16_t width, height, format;
		return adrt_read_host_u16(&reader, &width) &&
		    adrt_read_host_u16(&reader, &height) &&
		    adrt_read_host_u16(&reader, &format) &&
		    reader.offset == reader.size &&
		    adrt_write_net_u16(output, width) &&
		    adrt_write_net_u16(output, height) &&
		    adrt_write_net_u16(output, format);
	    }
	case ADRT_WORK_SHOTLINE:
	case ADRT_WORK_SPALL:
	    {
		TIE_3 vector;
		TFLOAT angle;
		int index;

		for (index = 0; index < 2; index++)
		    if (!adrt_read_host_vector(&reader, &vector) ||
			!adrt_write_net_vector(output, &vector))
			return 0;
		if (operation == ADRT_WORK_SPALL &&
		    (!adrt_read_host_float(&reader, &angle) ||
		     !adrt_write_net_float(output, angle)))
		    return 0;
		return reader.offset == reader.size;
	    }
	case ADRT_WORK_SELECT:
	    {
		uint8_t reset, length;
		uint32_t count, index;

		if (!adrt_read_host_u8(&reader, &reset) ||
		    !adrt_read_host_u32(&reader, &count) ||
		    !adrt_write_net_u8(output, reset) ||
		    !adrt_write_net_u32(output, count))
		    return 0;
		for (index = 0; index < count; index++) {
		    if (!adrt_read_host_u8(&reader, &length) ||
			length > reader.size - reader.offset ||
			!adrt_write_net_u16(output, length) ||
			!adrt_write_bytes(output, reader.data + reader.offset,
			    length))
			return 0;
		    reader.offset += length;
		}
		return reader.offset == reader.size;
	    }
	case ADRT_WORK_FRAME:
	    {
		uint8_t camera_type, render_method;
		uint16_t path_samples = RENDER_PATH_DEFAULT_SAMPLES;
		TFLOAT field_of_view;
		TIE_3 position, focus;
		camera_tile_t tile;
		size_t tile_offset;
		size_t argument_size;

		if (!adrt_read_host_u8(&reader, &camera_type) ||
		    !adrt_read_host_float(&reader, &field_of_view) ||
		    !adrt_read_host_vector(&reader, &position) ||
		    !adrt_read_host_vector(&reader, &focus) ||
		    !adrt_read_host_u8(&reader, &render_method))
		    return 0;
		if (include_tile && reader.size - reader.offset < sizeof(tile))
		    return 0;
		tile_offset = include_tile ? reader.size - sizeof(tile) :
		    reader.size;
		argument_size = adrt_frame_argument_size(render_method);
		if (ADRT_MESSAGE_MODE(render_method) != RENDER_METHOD_CUT) {
		    if (reader.offset + argument_size + sizeof(path_samples) ==
			tile_offset) {
			if (!adrt_read_host_u16(&reader, &path_samples))
			    return 0;
		    } else if (reader.offset + argument_size != tile_offset) {
			return 0;
		    }
		}
		if (!adrt_write_net_u8(output, camera_type) ||
		    !adrt_write_net_float(output, field_of_view) ||
		    !adrt_write_net_vector(output, &position) ||
		    !adrt_write_net_vector(output, &focus) ||
		    !adrt_write_net_u8(output, render_method) ||
		    !adrt_write_net_u16(output, path_samples) ||
		    !adrt_encode_frame_arguments(output, &reader, render_method,
			tile_offset))
		    return 0;
		if (include_tile && (!adrt_read_host_tile(&reader, &tile) ||
		    !adrt_write_net_tile(output, &tile)))
		    return 0;
		if (reader.offset != reader.size)
		    return 0;
		return 1;
	    }
	default:
	    return 0;
    }
}


int
adrt_protocol_encode_work(tienet_buffer_t *output, const void *input,
	size_t input_size)
{
    return adrt_protocol_encode_work_internal(output, input, input_size, 1);
}


int
adrt_protocol_encode_observer_work(tienet_buffer_t *output,
	const void *input, size_t input_size)
{
    return adrt_protocol_encode_work_internal(output, input, input_size, 0);
}


static int
adrt_protocol_decode_work_internal(tienet_buffer_t *output,
	const void *input, size_t input_size, int include_tile)
{
    struct adrt_reader reader = {
	(const unsigned char *)input, input_size, 0
    };
    uint8_t operation;
    uint16_t workspace;

    output->ind = 0;
    if (!input || !adrt_read_net_u8(&reader, &operation) ||
	!adrt_read_net_u16(&reader, &workspace) ||
	!adrt_write_host_u8(output, operation) ||
	!adrt_write_host_u16(output, workspace))
	return 0;

    switch (operation) {
	case ADRT_WORK_INIT:
	    return adrt_decode_load(output, &reader);
	case ADRT_WORK_STATUS:
	case ADRT_WORK_MINMAX:
	    return reader.offset == reader.size;
	case ADRT_WORK_FRAME_ATTR:
	    {
		uint16_t width, height, format;
		return adrt_read_net_u16(&reader, &width) &&
		    adrt_read_net_u16(&reader, &height) &&
		    adrt_read_net_u16(&reader, &format) &&
		    reader.offset == reader.size &&
		    adrt_write_host_u16(output, width) &&
		    adrt_write_host_u16(output, height) &&
		    adrt_write_host_u16(output, format);
	    }
	case ADRT_WORK_SHOTLINE:
	case ADRT_WORK_SPALL:
	    {
		TIE_3 vector;
		TFLOAT angle;
		int index;

		for (index = 0; index < 2; index++)
		    if (!adrt_read_net_vector(&reader, &vector) ||
			!adrt_write_host_vector(output, &vector))
			return 0;
		if (operation == ADRT_WORK_SPALL &&
		    (!adrt_read_net_float(&reader, &angle) ||
		     !adrt_write_host_float(output, angle)))
		    return 0;
		return reader.offset == reader.size;
	    }
	case ADRT_WORK_SELECT:
	    {
		uint8_t reset;
		uint16_t length;
		uint32_t count, index;

		if (!adrt_read_net_u8(&reader, &reset) ||
		    !adrt_read_net_u32(&reader, &count) ||
		    !adrt_write_host_u8(output, reset) ||
		    !adrt_write_host_u32(output, count))
		    return 0;
		for (index = 0; index < count; index++) {
		    if (!adrt_read_net_u16(&reader, &length) ||
			length > UINT8_MAX ||
			length > reader.size - reader.offset ||
			!adrt_write_host_u8(output, (uint8_t)length) ||
			!adrt_write_bytes(output, reader.data + reader.offset,
			    length))
			return 0;
		    reader.offset += length;
		}
		return reader.offset == reader.size;
	    }
	case ADRT_WORK_FRAME:
	    {
		uint8_t camera_type, render_method;
		uint16_t path_samples;
		TFLOAT field_of_view;
		TIE_3 position, focus;
		camera_tile_t tile;

		if (!adrt_read_net_u8(&reader, &camera_type) ||
		    !adrt_read_net_float(&reader, &field_of_view) ||
		    !adrt_read_net_vector(&reader, &position) ||
		    !adrt_read_net_vector(&reader, &focus) ||
		    !adrt_read_net_u8(&reader, &render_method) ||
		    !adrt_read_net_u16(&reader, &path_samples) ||
		    !adrt_write_host_u8(output, camera_type) ||
		    !adrt_write_host_float(output, field_of_view) ||
		    !adrt_write_host_vector(output, &position) ||
		    !adrt_write_host_vector(output, &focus) ||
		    !adrt_write_host_u8(output, render_method) ||
		    !adrt_write_host_u16(output, path_samples) ||
		    !adrt_decode_frame_arguments(output, &reader, render_method))
		    return 0;
		if (include_tile && (!adrt_read_net_tile(&reader, &tile) ||
		    !adrt_write_host_tile(output, &tile)))
		    return 0;
		if (reader.offset != reader.size)
		    return 0;
		return 1;
	    }
	default:
	    return 0;
    }
}


int
adrt_protocol_decode_work(tienet_buffer_t *output, const void *input,
	size_t input_size)
{
    return adrt_protocol_decode_work_internal(output, input, input_size, 1);
}


int
adrt_protocol_decode_observer_work(tienet_buffer_t *output,
	const void *input, size_t input_size)
{
    return adrt_protocol_decode_work_internal(output, input, input_size, 0);
}


static int
adrt_encode_shotline_result(tienet_buffer_t *output,
	struct adrt_reader *reader)
{
    TIE_3 vector;
    TFLOAT thickness;
    uint32_t segment_count, index;

    if (!adrt_read_host_vector(reader, &vector) ||
	!adrt_write_net_vector(output, &vector) ||
	!adrt_read_host_u32(reader, &segment_count) ||
	!adrt_write_net_u32(output, segment_count))
	return 0;
    for (index = 0; index < segment_count; index++) {
	uint8_t length;
	if (!adrt_read_host_u8(reader, &length) || !length ||
	    length > reader->size - reader->offset ||
	    !adrt_write_net_u16(output, length) ||
	    !adrt_write_bytes(output, reader->data + reader->offset, length))
	    return 0;
	reader->offset += length;
	if (!adrt_read_host_float(reader, &thickness) ||
	    !adrt_write_net_float(output, thickness))
	    return 0;
    }
    for (index = 0; index < 2; index++)
	if (!adrt_read_host_vector(reader, &vector) ||
	    !adrt_write_net_vector(output, &vector))
	    return 0;
    return reader->offset == reader->size;
}


static int
adrt_decode_shotline_result(tienet_buffer_t *output,
	struct adrt_reader *reader)
{
    TIE_3 vector;
    TFLOAT thickness;
    uint32_t segment_count, index;

    if (!adrt_read_net_vector(reader, &vector) ||
	!adrt_write_host_vector(output, &vector) ||
	!adrt_read_net_u32(reader, &segment_count) ||
	!adrt_write_host_u32(output, segment_count))
	return 0;
    for (index = 0; index < segment_count; index++) {
	uint16_t length;
	if (!adrt_read_net_u16(reader, &length) || !length ||
	    length > UINT8_MAX || length > reader->size - reader->offset ||
	    !adrt_write_host_u8(output, (uint8_t)length) ||
	    !adrt_write_bytes(output, reader->data + reader->offset, length))
	    return 0;
	reader->offset += length;
	if (!adrt_read_net_float(reader, &thickness) ||
	    !adrt_write_host_float(output, thickness))
	    return 0;
    }
    for (index = 0; index < 2; index++)
	if (!adrt_read_net_vector(reader, &vector) ||
	    !adrt_write_host_vector(output, &vector))
	    return 0;
    return reader->offset == reader->size;
}


static int
adrt_tile_values(const camera_tile_t *tile, size_t *value_count,
	size_t *host_size)
{
    size_t pixels = (size_t)tile->size_x * tile->size_y;

    if (tile->format == RENDER_CAMERA_BIT_DEPTH_24) {
	if (pixels > SIZE_MAX / 3)
	    return 0;
	*value_count = pixels * 3;
	*host_size = *value_count;
	return 1;
    }
    if (tile->format == RENDER_CAMERA_BIT_DEPTH_128) {
	if (pixels > SIZE_MAX / 4 || pixels * 4 > SIZE_MAX / sizeof(TFLOAT))
	    return 0;
	*value_count = pixels * 4;
	*host_size = *value_count * sizeof(TFLOAT);
	return 1;
    }
    return 0;
}


static int
adrt_encode_frame_result(tienet_buffer_t *output, struct adrt_reader *reader)
{
    camera_tile_t tile;
    size_t value_count, host_size, index;

    if (!adrt_read_host_tile(reader, &tile) ||
	!adrt_tile_values(&tile, &value_count, &host_size) ||
	host_size != reader->size - reader->offset ||
	!adrt_write_net_tile(output, &tile))
	return 0;
    if (tile.format == RENDER_CAMERA_BIT_DEPTH_24)
	return adrt_write_bytes(output, reader->data + reader->offset, host_size);
    for (index = 0; index < value_count; index++) {
	TFLOAT value;
	if (!adrt_read_host_float(reader, &value) ||
	    !adrt_write_net_float(output, value))
	    return 0;
    }
    return reader->offset == reader->size;
}


static int
adrt_decode_frame_result(tienet_buffer_t *output, struct adrt_reader *reader)
{
    camera_tile_t tile;
    size_t value_count, host_size, index;

    if (!adrt_read_net_tile(reader, &tile) ||
	!adrt_tile_values(&tile, &value_count, &host_size) ||
	!adrt_write_host_tile(output, &tile))
	return 0;
    if (tile.format == RENDER_CAMERA_BIT_DEPTH_24) {
	if (host_size != reader->size - reader->offset)
	    return 0;
	return adrt_write_bytes(output, reader->data + reader->offset, host_size);
    }
    if (value_count > (reader->size - reader->offset) /
	SIZEOF_NETWORK_DOUBLE ||
	value_count * SIZEOF_NETWORK_DOUBLE != reader->size - reader->offset)
	return 0;
    for (index = 0; index < value_count; index++) {
	TFLOAT value;
	if (!adrt_read_net_float(reader, &value) ||
	    !adrt_write_host_float(output, value))
	    return 0;
    }
    return reader->offset == reader->size;
}


int
adrt_protocol_encode_result(tienet_buffer_t *output, const void *input,
	size_t input_size)
{
    struct adrt_reader reader = {
	(const unsigned char *)input, input_size, 0
    };
    uint8_t operation;
    uint16_t workspace;

    output->ind = 0;
    if (!input || !adrt_read_host_u8(&reader, &operation) ||
	!adrt_read_host_u16(&reader, &workspace) ||
	!adrt_write_net_u8(output, operation) ||
	!adrt_write_net_u16(output, workspace))
	return 0;
    switch (operation) {
	case ADRT_WORK_FRAME:
	    return adrt_encode_frame_result(output, &reader);
	case ADRT_WORK_SHOTLINE:
	    return adrt_encode_shotline_result(output, &reader);
	case ADRT_WORK_MINMAX:
	    {
		TIE_3 vector;
		int index;
		for (index = 0; index < 2; index++)
		    if (!adrt_read_host_vector(&reader, &vector) ||
			!adrt_write_net_vector(output, &vector))
			return 0;
		return reader.offset == reader.size;
	    }
	default:
	    return reader.offset == reader.size;
    }
}


int
adrt_protocol_decode_result(tienet_buffer_t *output, const void *input,
	size_t input_size)
{
    struct adrt_reader reader = {
	(const unsigned char *)input, input_size, 0
    };
    uint8_t operation;
    uint16_t workspace;

    output->ind = 0;
    if (!input || !adrt_read_net_u8(&reader, &operation) ||
	!adrt_read_net_u16(&reader, &workspace) ||
	!adrt_write_host_u8(output, operation) ||
	!adrt_write_host_u16(output, workspace))
	return 0;
    switch (operation) {
	case ADRT_WORK_FRAME:
	    return adrt_decode_frame_result(output, &reader);
	case ADRT_WORK_SHOTLINE:
	    return adrt_decode_shotline_result(output, &reader);
	case ADRT_WORK_MINMAX:
	    {
		TIE_3 vector;
		int index;
		for (index = 0; index < 2; index++)
		    if (!adrt_read_net_vector(&reader, &vector) ||
			!adrt_write_host_vector(output, &vector))
			return 0;
		return reader.offset == reader.size;
	    }
	default:
	    return reader.offset == reader.size;
    }
}

/*
 * Local Variables:
 * tab-width: 8
 * mode: C
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
