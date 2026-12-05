/*                 R E G R E S S _ A D R T . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 */

#include "common.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "bio.h"
#include "bnetwork.h"
#include "bu/app.h"
#include "bu/cv.h"
#include "bu/file.h"
#include "bu/process.h"
#include "bu/snooze.h"
#include "pkg.h"
#include "rt/tie.h"

#include "adrt.h"
#include "camera.h"
#include "protocol.h"
#include "render_internal.h"

#if defined(_WIN32) && !defined(__CYGWIN__)
typedef SOCKET test_socket_t;
#  define TEST_INVALID_SOCKET INVALID_SOCKET
#else
typedef int test_socket_t;
#  define TEST_INVALID_SOCKET (-1)
#endif

static const int IMAGE_SIZE = 32;
static const int PROCESS_TIMEOUT_MS = 30000;
static const int CONNECT_RETRY_USEC = 50000;
static const int CONNECT_RETRIES = 200;
static const int PORT_RETRIES = 10;
static const uint32_t MAX_RESULT_SIZE = 64U * 1024U * 1024U;
static const char TLS_REQUEST[] = "ADTLS1\r\n";
static const char TLS_RESPONSE[] = "ADTLS1OK";

struct options {
    std::string adrt;
    std::string master;
    std::string slave;
    std::string db;
};

static void
close_socket(test_socket_t socket_fd)
{
#if defined(_WIN32) && !defined(__CYGWIN__)
    closesocket(socket_fd);
#else
    close(socket_fd);
#endif
}

template <typename T>
static void
append(std::vector<unsigned char> &message, const T &value)
{
    const unsigned char *bytes = reinterpret_cast<const unsigned char *>(&value);
    message.insert(message.end(), bytes, bytes + sizeof(value));
}

static void
append_string(std::vector<unsigned char> &message, const std::string &value)
{
    message.insert(message.end(), value.begin(), value.end());
    message.push_back(0);
}

static int
protocol_codec_test()
{
    const size_t shotline_wire_size = ADRT_PROTOCOL_WORK_HEADER_SIZE +
	6 * ADRT_PROTOCOL_SCALAR_SIZE;
    std::vector<unsigned char> host_message;
    tienet_buffer_t wire = {};
    tienet_buffer_t decoded = {};
    tienet_buffer_t wrapped = {};
    uint8_t operation = ADRT_WORK_SHOTLINE;
    uint16_t workspace = 7;
    TIE_3 position = {{1.25, -2.5, 3.75}};
    TIE_3 direction = {{-0.5, 0.25, 0.75}};
    unsigned char truncated[] = {ADRT_WORK_FRAME, 0};
    unsigned char malformed_selection[8] = {};
    int status = 1;

    append(host_message, operation);
    append(host_message, workspace);
    append(host_message, position);
    append(host_message, direction);
    if (!adrt_protocol_encode_work(&wire, host_message.data(),
	    host_message.size()) || wire.ind != shotline_wire_size)
	goto cleanup;
    if (!adrt_protocol_decode_work(&decoded, wire.data, wire.ind) ||
	decoded.ind != host_message.size() ||
	memcmp(decoded.data, host_message.data(), host_message.size()) != 0)
	goto cleanup;

    {
	const size_t frame_wire_size = ADRT_PROTOCOL_WORK_HEADER_SIZE +
	    ADRT_PROTOCOL_TILE_SIZE + 4 * ADRT_PROTOCOL_SCALAR_SIZE;
	camera_tile_t tile = {0, 0, 1, 1, RENDER_CAMERA_BIT_DEPTH_128, 3};
	TFLOAT pixels[4] = {0.125, 0.25, 0.5, 1.0};

	host_message.clear();
	operation = ADRT_WORK_FRAME;
	append(host_message, operation);
	append(host_message, workspace);
	append(host_message, tile);
	for (TFLOAT pixel : pixels)
	    append(host_message, pixel);
	if (!adrt_protocol_encode_result(&wire, host_message.data(),
		host_message.size()) || wire.ind != frame_wire_size)
	    goto cleanup;
	if (!adrt_protocol_decode_result(&decoded, wire.data, wire.ind) ||
	    decoded.ind != host_message.size() ||
	    memcmp(decoded.data, host_message.data(), host_message.size()) != 0)
	    goto cleanup;
    }

    if (adrt_protocol_decode_work(&decoded, truncated, sizeof(truncated)))
	goto cleanup;

    malformed_selection[0] = ADRT_WORK_SELECT;
    (void)pkg_pshort((char *)&malformed_selection[1], workspace);
    malformed_selection[3] = 1;
    (void)pkg_plong((char *)&malformed_selection[4], 1);
    if (adrt_protocol_decode_work(&decoded, malformed_selection,
	    sizeof(malformed_selection)))
	goto cleanup;

    {
	std::vector<unsigned char> compressible(4096, 0x5a);
	unsigned char saved_byte;

	if (!adrt_protocol_wrap_payload(&wrapped, compressible.data(),
		compressible.size(), ADRT_PROTOCOL_CAPABILITIES) ||
	    wrapped.data[0] != ADRT_ENCODING_ZLIB ||
	    !adrt_protocol_unwrap_payload(&decoded, wrapped.data, wrapped.ind,
		ADRT_PROTOCOL_CAPABILITIES) ||
	    decoded.ind != compressible.size() ||
	    memcmp(decoded.data, compressible.data(), compressible.size()) != 0)
	    goto cleanup;
	if (adrt_protocol_unwrap_payload(&decoded, wrapped.data, wrapped.ind, 0))
	    goto cleanup;
	saved_byte = wrapped.data[wrapped.ind - 1];
	wrapped.data[wrapped.ind - 1] ^= 0xff;
	if (adrt_protocol_unwrap_payload(&decoded, wrapped.data, wrapped.ind,
		ADRT_PROTOCOL_CAPABILITIES))
	    goto cleanup;
	wrapped.data[wrapped.ind - 1] = saved_byte;
	if (adrt_protocol_unwrap_payload(&decoded, wrapped.data,
		wrapped.ind - 1, ADRT_PROTOCOL_CAPABILITIES))
	    goto cleanup;
	wrapped.data[wrapped.ind] = 0;
	if (adrt_protocol_unwrap_payload(&decoded, wrapped.data,
		wrapped.ind + 1, ADRT_PROTOCOL_CAPABILITIES))
	    goto cleanup;
	{
	    unsigned char oversized[ADRT_PROTOCOL_ENVELOPE_SIZE + 1] = {};
	    oversized[0] = ADRT_ENCODING_ZLIB;
	    (void)pkg_pshort((char *)oversized + 2,
		ADRT_PROTOCOL_ENVELOPE_VERSION);
	    (void)pkg_plong((char *)oversized + 4,
		ADRT_PROTOCOL_MAX_PAYLOAD + 1U);
	    if (adrt_protocol_unwrap_payload(&decoded, oversized,
		    sizeof(oversized), ADRT_PROTOCOL_CAPABILITIES))
		goto cleanup;
	}
	if (!adrt_protocol_wrap_payload(&wrapped, compressible.data(),
		compressible.size(), 0) ||
	    wrapped.data[0] != ADRT_ENCODING_NONE ||
	    !adrt_protocol_unwrap_payload(&decoded, wrapped.data, wrapped.ind, 0) ||
	    decoded.ind != compressible.size() ||
	    memcmp(decoded.data, compressible.data(), compressible.size()) != 0)
	    goto cleanup;
    }
    status = 0;

cleanup:
    TIENET_BUFFER_FREE(wire);
    TIENET_BUFFER_FREE(decoded);
    TIENET_BUFFER_FREE(wrapped);
    if (status)
	fprintf(stderr, "ADRT canonical protocol codec validation failed\n");
    return status;
}

static int
reserve_port(int excluded_port)
{
    for (int attempt = 0; attempt < PORT_RETRIES; ++attempt) {
	test_socket_t socket_fd = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in address = {};
#if defined(_WIN32) && !defined(__CYGWIN__)
	int address_size = sizeof(address);
#else
	socklen_t address_size = sizeof(address);
#endif
	int port = -1;

	if (socket_fd == TEST_INVALID_SOCKET)
	    return -1;
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (bind(socket_fd, reinterpret_cast<struct sockaddr *>(&address), sizeof(address)) == 0 &&
	    getsockname(socket_fd, reinterpret_cast<struct sockaddr *>(&address), &address_size) == 0)
	    port = ntohs(address.sin_port);
	close_socket(socket_fd);
	if (port != excluded_port)
	    return port;
    }
    return -1;
}

static struct pkg_conn *
connect_observer(int port, const char *observer_address,
	const char *tls_fingerprint = nullptr)
{
    std::string service = std::to_string(port);

    for (int attempt = 0; attempt < CONNECT_RETRIES; ++attempt) {
	struct pkg_conn *connection = observer_address ?
	    pkg_connect_addr(observer_address, nullptr, nullptr) :
	    pkg_open("127.0.0.1", service.c_str(), "tcp", nullptr, nullptr,
		nullptr, nullptr);
	if (connection != PKC_ERROR && connection != PKC_NULL) {
	    if (!tls_fingerprint)
		return connection;
	    pkg_tls_ctx_t *tls_context = pkg_tls_client_ctx();
	    int status = tls_context ? pkg_tls_connect(tls_context, connection,
		tls_fingerprint, TLS_REQUEST, TLS_RESPONSE,
		sizeof(TLS_REQUEST) - 1) : PKG_TLS_ERR;
	    pkg_tls_ctx_free(tls_context);
	    if (status == PKG_TLS_OK)
		return connection;
	    pkg_close(connection);
	}
	bu_snooze(CONNECT_RETRY_USEC);
    }
    return PKC_ERROR;
}

static struct bu_process *
start_process(const std::vector<const char *> &arguments)
{
    struct bu_process *process = nullptr;
    bu_process_create(&process, const_cast<const char **>(arguments.data()),
	BU_PROCESS_HIDE_WINDOW);
    return process;
}


static bool
wait_for_tls_fingerprint(const char *path, std::string &fingerprint)
{
    for (int attempt = 0; attempt < CONNECT_RETRIES; ++attempt) {
	std::ifstream stream(path);
	if (stream >> fingerprint)
	    return pkg_tls_fingerprint_valid(fingerprint.c_str()) != 0;
	bu_snooze(CONNECT_RETRY_USEC);
    }
    return false;
}


static bool
reject_wrong_tls_pin(int port)
{
    const char wrong_fingerprint[PKG_TLS_FINGERPRINT_HEX_LEN + 1] =
	"0000000000000000000000000000000000000000000000000000000000000000";
    struct pkg_conn *connection = connect_observer(port, nullptr);
    pkg_tls_ctx_t *tls_context;
    int status;

    if (connection == PKC_ERROR || connection == PKC_NULL)
	return false;
    tls_context = pkg_tls_client_ctx();
    status = tls_context ? pkg_tls_connect(tls_context, connection,
	wrong_fingerprint, TLS_REQUEST, TLS_RESPONSE,
	sizeof(TLS_REQUEST) - 1) : PKG_TLS_ERR;
    pkg_tls_ctx_free(tls_context);
    pkg_close(connection);
    return status == PKG_TLS_ERR;
}

static void
worker_rejected(struct pkg_conn *connection, char *buffer)
{
    bool *rejected = static_cast<bool *>(connection->pkc_server_data);
    *rejected = true;
    free(buffer);
}

static struct pkg_conn *
connect_worker(int port, const char *worker_address,
    const struct pkg_switch *callbacks, const char *tls_fingerprint = nullptr)
{
    std::string service = std::to_string(port);

    for (int attempt = 0; attempt < CONNECT_RETRIES; ++attempt) {
	struct pkg_conn *connection = worker_address ?
	    pkg_connect_addr(worker_address, callbacks, nullptr) :
	    pkg_open("127.0.0.1", service.c_str(), "tcp", nullptr,
		nullptr, callbacks, nullptr);
	if (connection != PKC_ERROR && connection != PKC_NULL) {
	    if (!tls_fingerprint)
		return connection;
	    pkg_tls_ctx_t *tls_context = pkg_tls_client_ctx();
	    int status = tls_context ? pkg_tls_connect(tls_context, connection,
		tls_fingerprint, TLS_REQUEST, TLS_RESPONSE,
		sizeof(TLS_REQUEST) - 1) : PKG_TLS_ERR;
	    pkg_tls_ctx_free(tls_context);
	    if (status == PKG_TLS_OK)
		return connection;
	    pkg_close(connection);
	}
	bu_snooze(CONNECT_RETRY_USEC);
    }
    return PKC_ERROR;
}

static bool
reject_incompatible_worker(int port, const char *worker_address,
	const char *tls_fingerprint)
{
    static const struct pkg_switch callbacks[] = {
	{ADRT_WORKER_COMPLETE, worker_rejected, "ADRT worker rejection", nullptr},
	{0, nullptr, nullptr, nullptr}
    };
    struct pkg_conn *connection;
    char hello[ADRT_PROTOCOL_HELLO_SIZE];
    bool rejected = false;

    connection = connect_worker(port, worker_address, callbacks,
	tls_fingerprint);
    if (connection == PKC_ERROR || connection == PKC_NULL)
	return false;

    connection->pkc_server_data = &rejected;
    adrt_protocol_pack_hello(hello, ADRT_ROLE_WORKER,
	ADRT_PROTOCOL_CAPABILITIES);
    (void)pkg_pshort(hello + 4, ADRT_PROTOCOL_VERSION + 1);
    if (pkg_send(ADRT_WORKER_HELLO, hello, sizeof(hello), connection) == (int)sizeof(hello))
	(void)pkg_block(connection);
    pkg_close(connection);
    return rejected;
}

static bool
reject_incompatible_observer(int port, const char *observer_address,
	const char *tls_fingerprint)
{
    static const struct pkg_switch callbacks[] = {
	{ADRT_OBSERVER_COMPLETE, worker_rejected, "ADRT observer rejection",
	    nullptr},
	{0, nullptr, nullptr, nullptr}
    };
    struct pkg_conn *connection = connect_observer(port, observer_address,
	tls_fingerprint);
    char hello[ADRT_PROTOCOL_HELLO_SIZE];
    bool rejected = false;

    if (connection == PKC_ERROR || connection == PKC_NULL)
	return false;
    connection->pkc_switch = callbacks;
    connection->pkc_server_data = &rejected;
    adrt_protocol_pack_hello(hello, ADRT_ROLE_OBSERVER,
	ADRT_PROTOCOL_CAPABILITIES);
    (void)pkg_pshort(hello + 4, ADRT_PROTOCOL_VERSION + 1);
    if (pkg_send(ADRT_OBSERVER_HELLO, hello, sizeof(hello), connection) ==
	(int)sizeof(hello))
	(void)pkg_block(connection);
    pkg_close(connection);
    return rejected;
}

static bool
wait_for_processes(const std::vector<struct bu_process *> &processes)
{
    const int poll_attempts = PROCESS_TIMEOUT_MS * 1000 / CONNECT_RETRY_USEC;

    for (int attempt = 0; attempt < poll_attempts; ++attempt) {
	bool finished = true;
	for (struct bu_process *process : processes) {
	    int status = 0;
	    int done = bu_process_poll(process, &status);
	    if (done < 0 || (done == 1 && status != 0))
		return false;
	    if (done != 1)
		finished = false;
	}
	if (finished)
	    return true;
	bu_snooze(CONNECT_RETRY_USEC);
    }
    return false;
}

static void
stop_process(struct bu_process **process, const char *name)
{
    char buffer[4096];
    int count;

    if (!process || !*process)
	return;
    if (bu_process_alive(*process))
	(void)bu_process_terminate(*process);
    bu_snooze(CONNECT_RETRY_USEC);
    while ((count = bu_process_read_n(*process, BU_PROCESS_STDOUT,
	    sizeof(buffer) - 1, buffer)) > 0) {
	buffer[count] = '\0';
	fprintf(stderr, "%s: %s", name, buffer);
    }
    while ((count = bu_process_read_n(*process, BU_PROCESS_STDERR,
	    sizeof(buffer) - 1, buffer)) > 0) {
	buffer[count] = '\0';
	fprintf(stderr, "%s: %s", name, buffer);
    }
    (void)bu_process_wait_n(process, PROCESS_TIMEOUT_MS);
}

static bool
send_observer_message(struct pkg_conn *connection, int message_type,
	const std::vector<unsigned char> &host_payload,
	uint32_t capabilities = ADRT_PROTOCOL_CAPABILITIES)
{
    tienet_buffer_t wire = {};
    tienet_buffer_t payload = {};
    bool sent = adrt_protocol_encode_observer_work(&wire,
	host_payload.data(), host_payload.size()) &&
	adrt_protocol_wrap_payload(&payload, wire.data, wire.ind,
	    capabilities) &&
	pkg_send(message_type, (const char *)payload.data, payload.ind,
	    connection) == (int)payload.ind;
    TIENET_BUFFER_FREE(wire);
    TIENET_BUFFER_FREE(payload);
    return sent;
}

static bool
observer_handshake(struct pkg_conn *connection,
	uint32_t requested_capabilities = ADRT_PROTOCOL_CAPABILITIES)
{
    char hello[ADRT_PROTOCOL_HELLO_SIZE];
    char hello_ack[ADRT_PROTOCOL_HELLO_SIZE];
    uint32_t capabilities = 0;

    adrt_protocol_pack_hello(hello, ADRT_ROLE_OBSERVER,
	requested_capabilities);
    return pkg_send(ADRT_OBSERVER_HELLO, hello, sizeof(hello), connection) ==
	(int)sizeof(hello) &&
	pkg_waitfor(ADRT_OBSERVER_HELLO_ACK, hello_ack, sizeof(hello_ack),
	    connection) == (int)sizeof(hello_ack) &&
	adrt_protocol_validate_hello(hello_ack, sizeof(hello_ack),
	    ADRT_ROLE_OBSERVER, &capabilities) &&
	capabilities == (requested_capabilities & ADRT_PROTOCOL_CAPABILITIES);
}

static bool
request_workspace(struct pkg_conn *connection, uint16_t &workspace)
{
    char workspace_data[2];

    if (pkg_send(ADRT_OBSERVER_REQUEST_WORKSPACE, nullptr, 0, connection) != 0 ||
	pkg_waitfor(ADRT_OBSERVER_WORKSPACE, workspace_data,
	    sizeof(workspace_data), connection) != (int)sizeof(workspace_data))
	return false;
    workspace = (uint16_t)pkg_gshort(workspace_data);
    return true;
}

static bool
expect_observer_error(struct pkg_conn *connection,
	int message_type, const std::vector<unsigned char> &host_payload,
	uint32_t capabilities = ADRT_PROTOCOL_CAPABILITIES)
{
    char *error_message;

    if (!send_observer_message(connection, message_type, host_payload,
	    capabilities))
	return false;
    error_message = pkg_bwaitfor(ADRT_OBSERVER_ERROR, connection);
    if (!error_message)
	return false;
    free(error_message);
    return true;
}

static std::vector<unsigned char>
frame_attributes(uint16_t workspace, uint16_t width, uint16_t height,
	uint16_t format)
{
    std::vector<unsigned char> attributes;
    uint8_t operation = ADRT_WORK_FRAME_ATTR;

    append(attributes, operation);
    append(attributes, workspace);
    append(attributes, width);
    append(attributes, height);
    append(attributes, format);
    return attributes;
}

static bool
receive_work_result(struct pkg_conn *connection, uint8_t expected,
	std::vector<unsigned char> &result, bool require_compressed = false)
{
    tienet_buffer_t host = {};
    tienet_buffer_t payload = {};
    char *wire = pkg_bwaitfor(ADRT_OBSERVER_RESULT, connection);
    uint8_t operation = 0;
    uint16_t workspace;
    bool compressed = wire && connection->pkc_len >=
	ADRT_PROTOCOL_ENVELOPE_SIZE &&
	(unsigned char)wire[0] == ADRT_ENCODING_ZLIB;
    bool valid = (!require_compressed || compressed) && wire &&
	adrt_protocol_unwrap_payload(&payload, wire,
	connection->pkc_len, ADRT_PROTOCOL_CAPABILITIES) &&
	adrt_protocol_decode_result(&host, payload.data, payload.ind) &&
	host.ind >= ADRT_PROTOCOL_WORK_HEADER_SIZE;

    free(wire);
    if (valid) {
	operation = host.data[0];
	memcpy(&workspace, host.data + 1, sizeof(workspace));
	valid = operation == expected &&
	    host.ind - ADRT_PROTOCOL_WORK_HEADER_SIZE <= MAX_RESULT_SIZE;
    }
    if (valid) {
	size_t result_offset = ADRT_PROTOCOL_WORK_HEADER_SIZE;
	if (operation == ADRT_WORK_FRAME) {
	    camera_tile_t tile;
	    if (host.ind - result_offset < sizeof(tile)) {
		valid = false;
	    } else {
		memcpy(&tile, host.data + result_offset, sizeof(tile));
		valid = tile.orig_x == 0 && tile.orig_y == 0 &&
		    tile.size_x == IMAGE_SIZE && tile.size_y == IMAGE_SIZE;
		result_offset += sizeof(tile);
	    }
	}
	if (valid)
	    result.assign(host.data + result_offset, host.data + host.ind);
    }
    else
	fprintf(stderr, "ADRT canonical result invalid: op=%u expected=%u\n",
	    operation, expected);
    TIENET_BUFFER_FREE(host);
    TIENET_BUFFER_FREE(payload);
    return valid;
}

static int
standalone_test(const options &opts)
{
    const char *output = "adrt.pix";
    const char *arguments[] = {opts.adrt.c_str(), "-s", "32", "-P", "1", "-m", "normal",
	"-o", output, opts.db.c_str(), "box.r", nullptr};
    struct bu_process *process = nullptr;
    bu_file_delete(output);
    bu_process_create(&process, arguments, BU_PROCESS_HIDE_WINDOW);

    /* Keep the output pipes open until rendering finishes.  Reaping with
     * bu_process_wait_n closes them and can interrupt the child's logging. */
    const bool success = process && wait_for_processes({process});
    stop_process(&process, "adrt");
    if (!success) {
	fprintf(stderr, "ADRT standalone process failed\n");
	return 1;
	}
    std::ifstream stream(output, std::ios::binary);
    std::vector<unsigned char> pixels((std::istreambuf_iterator<char>(stream)), {});
    if (pixels.size() != 3 * IMAGE_SIZE * IMAGE_SIZE ||
	std::all_of(pixels.begin(), pixels.end(), [&](unsigned char pixel) { return pixel == pixels[0]; }))
	{
	fprintf(stderr, "ADRT standalone image validation failed\n");
	return 1;
	}
    return 0;
}

static int
distributed_test(const options &opts, const char *worker_address,
    const char *observer_address, bool use_tls = false)
{
    int worker_port = worker_address ? 0 : reserve_port(-1);
    int observer_port = observer_address ? 0 : reserve_port(worker_port);
    std::string worker_port_text = std::to_string(worker_port);
    std::string observer_port_text = std::to_string(observer_port);
    std::vector<const char *> master_args = {opts.master.c_str()};
    std::vector<const char *> slave_args = {opts.slave.c_str()};
    const char *tls_pin_path = "adrt_tls.pin";
    std::string tls_fingerprint;
    if (worker_address) {
	master_args.insert(master_args.end(), {"-I", worker_address});
	slave_args.insert(slave_args.end(), {"-I", worker_address});
    } else {
	master_args.insert(master_args.end(), {"-p", worker_port_text.c_str()});
	slave_args.insert(slave_args.end(), {"-p", worker_port_text.c_str()});
    }
    if (observer_address)
	master_args.insert(master_args.end(), {"-O", observer_address});
    else
	master_args.insert(master_args.end(), {"-o", observer_port_text.c_str()});
    if (use_tls) {
	bu_file_delete(tls_pin_path);
	master_args.insert(master_args.end(), {"-T", "-F", tls_pin_path});
    }
    master_args.push_back(nullptr);
    slave_args.insert(slave_args.end(), {"-t", "1"});
    if (!worker_address)
	slave_args.push_back("127.0.0.1");
    struct bu_process *master = start_process(master_args);
    struct bu_process *slave = nullptr;
    struct pkg_conn *observer = PKC_ERROR;
    struct pkg_conn *second_observer = PKC_ERROR;
    int status = 1;
    const char *stage = "starting master";

    if (!master || (!worker_address && worker_port < 0) ||
	(!observer_address && observer_port < 0))
	goto cleanup;
    if (use_tls) {
	stage = "TLS identity publication";
	if (!wait_for_tls_fingerprint(tls_pin_path, tls_fingerprint))
	    goto cleanup;
	stage = "TLS certificate pin rejection";
	if (!reject_wrong_tls_pin(observer_port))
	    goto cleanup;
	slave_args.insert(slave_args.end() - 1,
	    {"-C", tls_fingerprint.c_str()});
    }
    slave_args.push_back(nullptr);
    observer = connect_observer(observer_port, observer_address,
	use_tls ? tls_fingerprint.c_str() : nullptr);
    if (observer == PKC_ERROR || observer == PKC_NULL)
	goto cleanup;
    stage = "observer protocol version rejection";
    if (!reject_incompatible_observer(observer_port, observer_address,
	    use_tls ? tls_fingerprint.c_str() : nullptr))
	goto cleanup;
    stage = "worker protocol version rejection";
    if (!reject_incompatible_worker(worker_port, worker_address,
	    use_tls ? tls_fingerprint.c_str() : nullptr))
	goto cleanup;
    stage = "starting slave";
	slave = start_process(slave_args);
    if (!slave)
	goto cleanup;
    bu_snooze(BU_SEC2USEC(1));

    {
	stage = "observer initialization";
	uint16_t workspace;
	if (!observer_handshake(observer))
	    goto cleanup;
	{
	    const char malformed[] = {ADRT_WORK_FRAME};
	    char *error_message;
	    if (pkg_send(ADRT_OBSERVER_WORK, malformed, sizeof(malformed),
		    observer) != (int)sizeof(malformed))
		goto cleanup;
	    error_message = pkg_bwaitfor(ADRT_OBSERVER_ERROR, observer);
	    if (!error_message)
		goto cleanup;
	    free(error_message);
	}
	if (!request_workspace(observer, workspace))
	    goto cleanup;
	std::vector<unsigned char> load;
	uint8_t work = ADRT_WORK_INIT;
	uint8_t format = ADRT_LOAD_FORMAT_G;
	int object_count = 1;
	append(load, work); append(load, workspace); append(load, format); append(load, object_count);
	append_string(load, opts.db); append_string(load, "box.r");

	stage = "observer workspace ownership";
	second_observer = connect_observer(observer_port, observer_address,
	    use_tls ? tls_fingerprint.c_str() : nullptr);
	if (second_observer == PKC_ERROR || second_observer == PKC_NULL ||
	    !observer_handshake(second_observer, 0))
	    goto cleanup;
	{
	    std::vector<unsigned char> unauthorized;
	    uint8_t operation = ADRT_WORK_MINMAX;
	    append(unauthorized, operation);
	    append(unauthorized, workspace);
	    if (!expect_observer_error(second_observer, ADRT_OBSERVER_WORK,
		    unauthorized, 0))
		goto cleanup;
	}
	if (!expect_observer_error(second_observer, ADRT_OBSERVER_LOAD, load, 0))
	    goto cleanup;
	if (pkg_send(ADRT_OBSERVER_COMPLETE, nullptr, 0, second_observer) != 0)
	    goto cleanup;
	pkg_close(second_observer);
	second_observer = PKC_ERROR;

	stage = "geometry load";
	if (!send_observer_message(observer, ADRT_OBSERVER_LOAD, load) ||
	    pkg_waitfor(ADRT_OBSERVER_ACK, nullptr, 0, observer) != 0)
	    goto cleanup;

	stage = "load synchronization";
	std::vector<unsigned char> minmax;
	std::vector<unsigned char> result;
	work = ADRT_WORK_MINMAX;
	append(minmax, work); append(minmax, workspace);
	if (!send_observer_message(observer, ADRT_OBSERVER_WORK, minmax) ||
	    !receive_work_result(observer, work, result))
	    goto cleanup;
	stage = "network result validation";
	if (result.size() != 2 * sizeof(TIE_3))
	    goto cleanup;
	TIE_3 bounds[2];
	memcpy(bounds, result.data(), sizeof(bounds));

	stage = "distributed shotline query";
	std::vector<unsigned char> shotline;
	TIE_3 ray_position = {};
	TIE_3 ray_direction = {};
	for (size_t axis = 0; axis < 3; ++axis)
	    ray_position.v[axis] = bounds[1].v[axis] + 2.0 *
		(bounds[1].v[axis] - bounds[0].v[axis]);
	for (size_t axis = 0; axis < 3; ++axis)
	    ray_direction.v[axis] = 0.5 *
		(bounds[0].v[axis] + bounds[1].v[axis]) - ray_position.v[axis];
	TFLOAT ray_length = std::sqrt(ray_direction.v[0] * ray_direction.v[0] +
	    ray_direction.v[1] * ray_direction.v[1] +
	    ray_direction.v[2] * ray_direction.v[2]);
	for (size_t axis = 0; axis < 3; ++axis)
	    ray_direction.v[axis] /= ray_length;
	work = ADRT_WORK_SHOTLINE;
	append(shotline, work);
	append(shotline, workspace);
	append(shotline, ray_position);
	append(shotline, ray_direction);
	if (!send_observer_message(observer, ADRT_OBSERVER_WORK, shotline) ||
	    !receive_work_result(observer, work, result))
	    goto cleanup;
	if (result.size() < 3 * sizeof(TIE_3) + sizeof(uint32_t))
	    goto cleanup;

	stage = "frame attribute setup";
	uint16_t image_size = IMAGE_SIZE;
	uint16_t image_format = RENDER_CAMERA_BIT_DEPTH_24;
	work = ADRT_WORK_FRAME_ATTR;
	if (!expect_observer_error(observer, ADRT_OBSERVER_WORK,
		frame_attributes(workspace, 0, image_size, image_format)) ||
	    !expect_observer_error(observer, ADRT_OBSERVER_WORK,
		frame_attributes(workspace, image_size, image_size,
		    UINT16_MAX)) ||
	    !expect_observer_error(observer, ADRT_OBSERVER_WORK,
		frame_attributes(workspace, UINT16_MAX, UINT16_MAX,
		    RENDER_CAMERA_BIT_DEPTH_128)))
	    goto cleanup;
	std::vector<unsigned char> attributes = frame_attributes(workspace,
	    image_size, image_size, image_format);
	if (!send_observer_message(observer, ADRT_OBSERVER_WORK,
		attributes) ||
	    !receive_work_result(observer, work, result))
	    goto cleanup;

	stage = "distributed frame render";
	std::vector<unsigned char> frame;
	uint8_t camera_type = RENDER_CAMERA_PERSPECTIVE;
	uint8_t render_method = RENDER_METHOD_NORMAL;
	TFLOAT field_of_view = 25.0;
	TIE_3 focus = {};
	TIE_3 position = {};
	for (size_t axis = 0; axis < 3; ++axis)
	    focus.v[axis] = 0.5 * (bounds[0].v[axis] + bounds[1].v[axis]);
	TFLOAT extent = bounds[1].v[0] - bounds[0].v[0];
	for (size_t axis = 1; axis < 3; ++axis)
	    extent = std::max(extent, bounds[1].v[axis] - bounds[0].v[axis]);
	position.v[0] = focus.v[0] + 2.0 * extent;
	position.v[1] = focus.v[1] + 2.0 * extent;
	position.v[2] = focus.v[2] + extent;
	work = ADRT_WORK_FRAME;
	append(frame, work);
	append(frame, workspace);
	append(frame, camera_type);
	append(frame, field_of_view);
	append(frame, position);
	append(frame, focus);
	append(frame, render_method);
	if (!send_observer_message(observer, ADRT_OBSERVER_WORK, frame) ||
	    !receive_work_result(observer, work, result, true))
	    goto cleanup;
	if (result.size() != 3 * IMAGE_SIZE * IMAGE_SIZE ||
	    std::all_of(result.begin(), result.end(),
		[&](unsigned char pixel) { return pixel == result[0]; })) {
	    fprintf(stderr, "ADRT frame validation failed: size=%zu uniform=%d\n",
		result.size(), result.empty() ? -1 :
		(int)std::all_of(result.begin(), result.end(),
		    [&](unsigned char pixel) { return pixel == result[0]; }));
	    goto cleanup;
	}

	stage = "master shutdown";
	if (pkg_send(ADRT_OBSERVER_SHUTDOWN, nullptr, 0, observer) != 0 ||
	    pkg_waitfor(ADRT_OBSERVER_COMPLETE, nullptr, 0, observer) != 0)
	    goto cleanup;
	pkg_close(observer);
	observer = PKC_ERROR;
	stage = "clean process shutdown";
	if (!wait_for_processes({master, slave}))
	    goto cleanup;
	status = 0;
    }

cleanup:
    if (status != 0) {
	const char *transport = worker_address || observer_address ?
	    "local IPC" : "TCP";
	fprintf(stderr, "ADRT %s regression failed during %s\n", transport,
	    stage);
    }
    if (status != 0)
	bu_snooze(BU_SEC2USEC(1));
    if (status != 0 && master) {
	int exit_status = 0;
	int poll_status = bu_process_poll(master, &exit_status);
	fprintf(stderr, "master poll=%d status=%d\n", poll_status, exit_status);
    }
    if (status != 0 && slave) {
	int exit_status = 0;
	int poll_status = bu_process_poll(slave, &exit_status);
	fprintf(stderr, "slave poll=%d status=%d\n", poll_status, exit_status);
    }
    if (observer != PKC_ERROR && observer != PKC_NULL)
	pkg_close(observer);
    if (second_observer != PKC_ERROR && second_observer != PKC_NULL)
	pkg_close(second_observer);
    stop_process(&master, "master");
    stop_process(&slave, "slave");
    if (use_tls)
	bu_file_delete(tls_pin_path);
    return status;
}

static int
network_test(const options &opts)
{
    char worker_address[MAXPATHLEN] = {0};
    char observer_address[MAXPATHLEN] = {0};
    int status = distributed_test(opts, nullptr, nullptr);

    if (status != 0)
	return status;
    if (pkg_tls_available()) {
	status = distributed_test(opts, nullptr, nullptr, true);
	if (status != 0)
	    return status;
    }
    if (pkg_ipc_addr(worker_address, sizeof(worker_address), "regress-adrt") != 0) {
	fprintf(stderr, "ADRT local IPC regression skipped: transport unavailable\n");
	return 0;
    }
    if (!pkg_addr_is_ipc_listener(worker_address)) {
	fprintf(stderr, "ADRT local IPC regression received invalid listener address\n");
	return 1;
    }
    if (pkg_ipc_addr(observer_address, sizeof(observer_address),
	    "regress-adrt-observer") != 0) {
	fprintf(stderr, "ADRT observer IPC regression skipped: transport unavailable\n");
	return 0;
    }
    if (!pkg_addr_is_ipc_listener(observer_address)) {
	fprintf(stderr, "ADRT observer IPC regression received invalid address\n");
	return 1;
    }
    return distributed_test(opts, worker_address, observer_address);
}

int
main(int argc, char **argv)
{
    options opts;

    bu_setprogname(argv[0]);
    for (int i = 1; i + 1 < argc; i += 2) {
	std::string key = argv[i];
	if (key == "--adrt") opts.adrt = argv[i+1];
	else if (key == "--master") opts.master = argv[i+1];
	else if (key == "--slave") opts.slave = argv[i+1];
	else if (key == "--db") opts.db = argv[i+1];
    }
    if (opts.adrt.empty() || opts.master.empty() || opts.slave.empty() || opts.db.empty())
	return 1;
#if defined(_WIN32) && !defined(__CYGWIN__)
    WSADATA winsock_data;
    if (WSAStartup(MAKEWORD(2, 2), &winsock_data) != 0)
	return 1;
#endif
    int status = standalone_test(opts);
    if (status == 0)
	status = protocol_codec_test();
    if (status == 0)
	status = network_test(opts);
#if defined(_WIN32) && !defined(__CYGWIN__)
    WSACleanup();
#endif
    return status;
}
