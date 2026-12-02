/*                        P K G _ T L S . C
 * BRL-CAD
 *
 * Copyright (c) 2025 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */
/** @file pkg_tls.c
 *
 * Optional OpenSSL transport support for libpkg connections.
 *
 * OVERVIEW
 * --------
 * This module adds optional TLS encryption to the libpkg-based
 * transport used by libpkg applications.  Both ends begin with a plain
 * TCP connection.  When TLS is requested and OpenSSL is available, we:
 *
 *   1. Attach a pair of I/O callbacks (pkc_tls_read / pkc_tls_write)
 *      to each struct pkg_conn so that all protocol data goes through
 *      SSL_read / SSL_write rather than raw recv / send.
 *   2. Negotiate TLS immediately after the TCP handshake completes --
 *      before the first PKG message is exchanged.
 *
 * The server may use a configured identity or an ephemeral self-signed
 * identity.  Clients authenticate the server with a SHA-256 public-key pin
 * supplied by the application through an independent trusted channel.
 *
 */

#include "common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "pkg.h"


#ifdef HAVE_OPENSSL_SSL_H

#include <openssl/ssl.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/bn.h>

#ifndef _WIN32
#  include <errno.h>
#  include <fcntl.h>
#  include <sys/select.h>
#endif

#include "bnetwork.h"

static int _pkg_tls_set_nonblocking(int fd, int *saved_flags);
static void _pkg_tls_restore_blocking(int fd, int saved_flags);


static int64_t
_pkg_tls_now(void)
{
    struct timespec now;

    if (timespec_get(&now, TIME_UTC) != TIME_UTC)
	return 0;
    return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}

/* -----------------------------------------------------------------------
 * Private: I/O callbacks that libpkg will invoke via pkc_tls_read /
 * pkc_tls_write.
 * --------------------------------------------------------------------- */

static ptrdiff_t
_pkg_ssl_read(void *ctx, void *buf, size_t n)
{
    int ret = SSL_read((SSL *)ctx, buf, (int)n);
    if (ret <= 0) {
	int err = SSL_get_error((SSL *)ctx, ret);
	/* WANT_READ / WANT_WRITE are retried by the caller */
	if (err == SSL_ERROR_ZERO_RETURN)
	    return 0;	/* clean EOF */
	return -1;
    }
    return (ptrdiff_t)ret;
}


static ptrdiff_t
_pkg_ssl_write(void *ctx, const void *buf, size_t n)
{
    int ret = SSL_write((SSL *)ctx, buf, (int)n);
    if (ret <= 0)
	return -1;
    return (ptrdiff_t)ret;
}


static int
_pkg_ssl_pending(void *ctx)
{
    SSL *ssl = (SSL *)ctx;
    unsigned char byte;
    int fd;
    int result;
    int saved_flags = 0;

    if (SSL_pending(ssl) > 0)
	return 1;
    if (!SSL_has_pending(ssl))
	return 0;
    fd = SSL_get_fd(ssl);
    if (!_pkg_tls_set_nonblocking(fd, &saved_flags))
	return 0;
    result = SSL_peek(ssl, &byte, 1);
    _pkg_tls_restore_blocking(fd, saved_flags);
    return result > 0;
}


/**
 * Cleanup callback registered in pkc_tls_free.  The underlying fd is closed
 * separately by pkg_close().
 */
static void
_pkg_ssl_free(void *ctx)
{
    SSL *ssl = (SSL *)ctx;
    if (!ssl)
	return;
    /* Do not call SSL_shutdown() here.  pkg_close() is also used on failed or
     * unresponsive peers, and close_notify on a blocking socket is unbounded. */
    SSL_free(ssl);
}


/* -----------------------------------------------------------------------
 * Private: log OpenSSL errors to stderr.
 * --------------------------------------------------------------------- */

static void
_pkg_tls_log_errors(const char *prefix)
{
    unsigned long e;
    char buf[256];
    while ((e = ERR_get_error()) != 0) {
	ERR_error_string_n(e, buf, sizeof(buf));
	fprintf(stderr, "%s: %s\n", prefix, buf);
    }
}


static int
_pkg_tls_cert_fingerprint(const X509 *cert,
	unsigned char fingerprint[PKG_TLS_FINGERPRINT_LEN])
{
    unsigned int fingerprint_len = 0;

    if (!cert || X509_pubkey_digest(cert, EVP_sha256(), fingerprint,
	&fingerprint_len) != 1)
	return 0;
    return fingerprint_len == (unsigned int)PKG_TLS_FINGERPRINT_LEN;
}


struct pkg_tls_accept_state {
    SSL *ssl;
    unsigned char message[PKG_TLS_NEGOTIATION_MAX];
    size_t transferred;
    int stage;
};


static void
_pkg_tls_accept_state_free(void *context)
{
    struct pkg_tls_accept_state *state =
	(struct pkg_tls_accept_state *)context;

    if (!state)
	return;
    if (state->ssl)
	SSL_free(state->ssl);
    free(state);
}


static int
_pkg_tls_accept_transfer_step(int fd, unsigned char *buffer, size_t size,
	size_t *transferred, int send_data)
{
    int count;

#ifdef _WIN32
    if (send_data)
	count = send((SOCKET)(uintptr_t)fd, (const char *)buffer + *transferred,
	    (int)(size - *transferred), 0);
    else
	count = recv((SOCKET)(uintptr_t)fd, (char *)buffer + *transferred,
	    (int)(size - *transferred), 0);
    if (count == SOCKET_ERROR) {
	int error = WSAGetLastError();
	return (error == WSAEINTR || error == WSAEWOULDBLOCK) ?
	    PKG_TLS_PENDING : PKG_TLS_ERR;
    }
#else
    if (send_data)
	count = (int)send(fd, buffer + *transferred, size - *transferred, 0);
    else
	count = (int)recv(fd, buffer + *transferred, size - *transferred, 0);
    if (count < 0)
	return (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) ?
	    PKG_TLS_PENDING : PKG_TLS_ERR;
#endif
    if (count <= 0)
	return PKG_TLS_ERR;
    *transferred += (size_t)count;
    return *transferred == size ? PKG_TLS_OK : PKG_TLS_PENDING;
}
static int
_pkg_tls_fingerprint_string(const X509 *cert, char *buffer,
	size_t buffer_size)
{
    static const char hex[] = "0123456789abcdef";
    unsigned char fingerprint[PKG_TLS_FINGERPRINT_LEN];

    if (!buffer || buffer_size < (size_t)PKG_TLS_FINGERPRINT_HEX_LEN + 1 ||
	!_pkg_tls_cert_fingerprint(cert, fingerprint))
	return 0;
    for (size_t i = 0; i < (size_t)PKG_TLS_FINGERPRINT_LEN; i++) {
	buffer[i * 2] = hex[fingerprint[i] >> 4];
	buffer[i * 2 + 1] = hex[fingerprint[i] & 0x0f];
    }
    buffer[PKG_TLS_FINGERPRINT_HEX_LEN] = '\0';
    return 1;
}
static int
_pkg_tls_hex_value(unsigned char character)
{
    if (character >= '0' && character <= '9')
	return character - '0';
    if (character >= 'a' && character <= 'f')
	return character - 'a' + 10;
    if (character >= 'A' && character <= 'F')
	return character - 'A' + 10;
    return -1;
}


static int
_pkg_tls_parse_fingerprint(const char *text,
	unsigned char fingerprint[PKG_TLS_FINGERPRINT_LEN])
{
    if (!text || strlen(text) != (size_t)PKG_TLS_FINGERPRINT_HEX_LEN)
	return 0;
    for (size_t i = 0; i < (size_t)PKG_TLS_FINGERPRINT_LEN; i++) {
	int high = _pkg_tls_hex_value((unsigned char)text[i * 2]);
	int low = _pkg_tls_hex_value((unsigned char)text[i * 2 + 1]);

	if (high < 0 || low < 0)
	    return 0;
	fingerprint[i] = (unsigned char)((high << 4) | low);
    }
    return 1;
}


int
pkg_tls_fingerprint_valid(const char *text)
{
    unsigned char fingerprint[PKG_TLS_FINGERPRINT_LEN];
    return _pkg_tls_parse_fingerprint(text, fingerprint);
}
static int
_pkg_tls_set_nonblocking(int fd, int *saved_flags)
{
#ifdef _WIN32
    u_long mode = 1;
    (void)saved_flags;
    return ioctlsocket((SOCKET)(uintptr_t)fd, FIONBIO, &mode) == 0;
#else
    int flags;

    if (!saved_flags || fd < 0 || fd >= FD_SETSIZE)
	return 0;
    flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
	return 0;
    *saved_flags = flags;
    return 1;
#endif
}


static void
_pkg_tls_restore_blocking(int fd, int saved_flags)
{
#ifdef _WIN32
    u_long mode = 0;
    (void)saved_flags;
    (void)ioctlsocket((SOCKET)(uintptr_t)fd, FIONBIO, &mode);
#else
    (void)fcntl(fd, F_SETFL, saved_flags);
#endif
}


static int
_pkg_tls_wait(int fd, int wait_for_read, int64_t deadline)
{
    while (1) {
	fd_set read_fds;
	fd_set write_fds;
	int64_t remaining = deadline - _pkg_tls_now();
	struct timeval timeout;
	int selected;

	if (remaining <= 0)
	    return 0;
	timeout.tv_sec = (long)(remaining / 1000000);
	timeout.tv_usec = (long)(remaining % 1000000);
	FD_ZERO(&read_fds);
	FD_ZERO(&write_fds);
#ifdef _WIN32
	SOCKET socket_fd = (SOCKET)(uintptr_t)fd;
	FD_SET(socket_fd, wait_for_read ? &read_fds : &write_fds);
	selected = select(0, &read_fds, &write_fds, NULL, &timeout);
	if (selected == SOCKET_ERROR && WSAGetLastError() == WSAEINTR)
	    continue;
#else
	FD_SET(fd, wait_for_read ? &read_fds : &write_fds);
	selected = select(fd + 1, &read_fds, &write_fds, NULL, &timeout);
	if (selected < 0 && errno == EINTR)
	    continue;
#endif
	return selected > 0;
    }
}


static int
_pkg_tls_transfer(int fd, unsigned char *buffer, size_t size,
	int send_data, int64_t deadline)
{
    size_t transferred = 0;

    while (transferred < size) {
	int count;

	if (!_pkg_tls_wait(fd, !send_data, deadline))
	    return 0;
#ifdef _WIN32
	if (send_data)
	    count = send((SOCKET)(uintptr_t)fd,
		(const char *)buffer + transferred,
		(int)(size - transferred), 0);
	else
	    count = recv((SOCKET)(uintptr_t)fd, (char *)buffer + transferred,
		(int)(size - transferred), 0);
	if (count == SOCKET_ERROR) {
	    int error = WSAGetLastError();
	    if (error == WSAEINTR || error == WSAEWOULDBLOCK)
		continue;
	    return 0;
	}
#else
	if (send_data)
	    count = (int)send(fd, buffer + transferred, size - transferred, 0);
	else
	    count = (int)recv(fd, buffer + transferred, size - transferred, 0);
	if (count < 0) {
	    if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
		continue;
	    return 0;
	}
#endif
	if (count <= 0)
	    return 0;
	transferred += (size_t)count;
    }

    return 1;
}


static int
_pkg_tls_negotiate(int fd, int server, int64_t deadline,
	const void *request, const void *response, size_t negotiation_size)
{
    unsigned char message[PKG_TLS_NEGOTIATION_MAX];
    const unsigned char *outgoing = (const unsigned char *)(server ?
	response : request);
    const unsigned char *expected = (const unsigned char *)(server ?
	request : response);

    if (!negotiation_size)
	return 1;
    if (!request || !response || negotiation_size > sizeof(message))
	return 0;

    if (server && !_pkg_tls_transfer(fd, message, negotiation_size, 0,
	    deadline))
	return 0;
    if (server && memcmp(message, expected, negotiation_size) != 0)
	return 0;
    if (!_pkg_tls_transfer(fd, (unsigned char *)outgoing,
	    negotiation_size, 1, deadline))
	return 0;
    if (!server && !_pkg_tls_transfer(fd, message, negotiation_size, 0,
	    deadline))
	return 0;
    return server || memcmp(message, expected, negotiation_size) == 0;
}


static int
_pkg_tls_handshake(SSL_CTX *ctx, struct pkg_conn *pc, int server,
	const char *expected_fingerprint, const void *request,
	const void *response, size_t negotiation_size)
{
    SSL *ssl = NULL;
    unsigned char expected[PKG_TLS_FINGERPRINT_LEN];
    int fd;
    int saved_flags = 0;
    int status = PKG_TLS_ERR;
    int64_t deadline;

    if (!ctx || !pc || pc->pkc_tx_kind != 0 ||
	(!server && !_pkg_tls_parse_fingerprint(expected_fingerprint, expected)))
	return PKG_TLS_ERR;
    fd = pkg_get_read_fd(pc);
    if (!_pkg_tls_set_nonblocking(fd, &saved_flags))
	return PKG_TLS_ERR;

    deadline = _pkg_tls_now() +
	(int64_t)PKG_TLS_HANDSHAKE_TIMEOUT_MS * 1000;
    if (!_pkg_tls_negotiate(fd, server, deadline, request, response,
	    negotiation_size)) {
	fprintf(stderr, "libpkg TLS capability negotiation failed\n");
	goto handshake_done;
    }

    ssl = SSL_new(ctx);
    if (!ssl) {
	_pkg_tls_log_errors("SSL_new");
	goto handshake_done;
    }
    if (SSL_set_fd(ssl, fd) != 1) {
	_pkg_tls_log_errors("SSL_set_fd");
	goto handshake_done;
    }

    while (1) {
	int result = server ? SSL_accept(ssl) : SSL_connect(ssl);
	int ssl_error;

	if (result == 1)
	    break;
	ssl_error = SSL_get_error(ssl, result);
	if ((ssl_error != SSL_ERROR_WANT_READ &&
		ssl_error != SSL_ERROR_WANT_WRITE) ||
	    !_pkg_tls_wait(fd, ssl_error == SSL_ERROR_WANT_READ, deadline)) {
	    if (_pkg_tls_now() >= deadline)
		fprintf(stderr, "libpkg TLS handshake timed out\n");
	    else
		_pkg_tls_log_errors(server ? "SSL_accept" : "SSL_connect");
	    goto handshake_done;
	}
    }

    if (!server) {
	unsigned char actual[PKG_TLS_FINGERPRINT_LEN];
	X509 *peer_cert;
#if OPENSSL_VERSION_NUMBER >= 0x30000000L
	peer_cert = SSL_get1_peer_certificate(ssl);
#else
	peer_cert = SSL_get_peer_certificate(ssl);
#endif
	if (!peer_cert || !_pkg_tls_cert_fingerprint(peer_cert, actual) ||
	    CRYPTO_memcmp(actual, expected, sizeof(actual)) != 0) {
	    fprintf(stderr, "libpkg TLS server fingerprint verification failed\n");
	    if (peer_cert)
		X509_free(peer_cert);
	    goto handshake_done;
	}
	X509_free(peer_cert);
    }

    pkg_set_tls(pc, (void *)ssl,
	_pkg_ssl_read, _pkg_ssl_write, _pkg_ssl_pending,
	_pkg_ssl_free);
    ssl = NULL;
    status = PKG_TLS_OK;

handshake_done:
    if (ssl)
	SSL_free(ssl);
    _pkg_tls_restore_blocking(fd, saved_flags);
    return status;
}
/* -----------------------------------------------------------------------
 * Server context and identity helpers
 * --------------------------------------------------------------------- */

/* -----------------------------------------------------------------------
 * Private: generate a self-signed RSA-2048 certificate + key in-memory
 * and load them into the SSL_CTX.  Returns 1 on success, 0 on error.
 * --------------------------------------------------------------------- */

static int
_pkg_tls_gen_selfsigned(SSL_CTX *ctx)
{
    EVP_PKEY *pkey = NULL;
    X509 *cert = NULL;
    X509_NAME *name = NULL;
    int ok = 0;

#if OPENSSL_VERSION_NUMBER >= 0x30000000L
    /* OpenSSL 3.x: EVP_RSA_gen() handles key generation in one call */
    pkey = EVP_RSA_gen(2048);
#else
    /* OpenSSL 1.1.x: use the legacy RSA key generation API */
    {
	RSA *rsa = RSA_new();
	BIGNUM *e = BN_new();
	pkey = EVP_PKEY_new();
	if (!pkey || !rsa || !e) {
	    if (rsa) RSA_free(rsa);
	    if (e)   BN_free(e);
	    goto out;
	}
	BN_set_word(e, RSA_F4);          /* 65537 */
	if (RSA_generate_key_ex(rsa, 2048, e, NULL) != 1) {
	    BN_free(e);
	    RSA_free(rsa);
	    EVP_PKEY_free(pkey);
	    pkey = NULL;
	    goto out;
	}
	BN_free(e);
	EVP_PKEY_assign_RSA(pkey, rsa);  /* rsa now owned by pkey */
    }
#endif

    if (!pkey) goto out;

    /* Build X.509 certificate */
    cert = X509_new();
    if (!cert) goto out;

    ASN1_INTEGER_set(X509_get_serialNumber(cert), 1);
    X509_gmtime_adj(X509_get_notBefore(cert), 0);
    X509_gmtime_adj(X509_get_notAfter(cert), 365 * 24 * 3600L); /* 1 year */

    X509_set_pubkey(cert, pkey);

    name = X509_NAME_new();
    if (!name) goto out;
    if (X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
				   (const unsigned char *)"libpkg", -1, -1, 0) != 1) goto out;
    if (X509_set_subject_name(cert, name) != 1) goto out;
    if (X509_set_issuer_name(cert, name) != 1) goto out;

    if (X509_sign(cert, pkey, EVP_sha256()) == 0) goto out;

    if (SSL_CTX_use_certificate(ctx, cert) != 1) goto out;
    if (SSL_CTX_use_PrivateKey(ctx, pkey) != 1) goto out;
    if (SSL_CTX_check_private_key(ctx) != 1) goto out;

    ok = 1;

out:
    if (!ok)
	_pkg_tls_log_errors("libpkg TLS cert gen");
    if (name) X509_NAME_free(name);
    if (cert) X509_free(cert);
    if (pkey) EVP_PKEY_free(pkey);
    return ok;
}


/**
 * Create an SSL_CTX for use by a TLS server.  Generates a
 * self-signed RSA-2048 certificate in memory â€” no external cert files
 * are required.  Callers should free with pkg_tls_ctx_free().
 *
 * If @p certfile / @p keyfile are non-NULL the named PEM files are
 * loaded instead of generating a certificate, allowing sites with
 * existing PKI to use proper certificates.
 *
 * Returns a new SSL_CTX on success, NULL on failure.
 */
pkg_tls_ctx_t *
pkg_tls_server_ctx(const char *certfile, const char *keyfile)
{
    SSL_CTX *ctx;

    ctx = SSL_CTX_new(TLS_server_method());
    if (!ctx) {
	_pkg_tls_log_errors("SSL_CTX_new (server)");
	return NULL;
    }

    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);

    if (certfile && keyfile) {
	if (SSL_CTX_use_certificate_chain_file(ctx, certfile) != 1
	    || SSL_CTX_use_PrivateKey_file(ctx, keyfile, SSL_FILETYPE_PEM) != 1
	    || SSL_CTX_check_private_key(ctx) != 1) {
	    _pkg_tls_log_errors("TLS: loading cert/key files");
	    SSL_CTX_free(ctx);
	    return NULL;
	}
    } else {
	/* Auto-generate a self-signed cert */
	if (!_pkg_tls_gen_selfsigned(ctx)) {
	    SSL_CTX_free(ctx);
	    return NULL;
	}
    }

    return (pkg_tls_ctx_t *)ctx;
}


int
pkg_tls_server_fingerprint(pkg_tls_ctx_t *ctx, char *buffer,
	size_t buffer_size)
{
    if (!ctx)
	return 0;
    return _pkg_tls_fingerprint_string(
	SSL_CTX_get0_certificate((SSL_CTX *)ctx),
	buffer, buffer_size);
}


/**
 * Advance capability negotiation and TLS setup without waiting for socket
 * readiness.
 *
 * @param ctx   SSL_CTX created by pkg_tls_server_ctx()
 * @param pc    pkg_conn just returned by pkg_getclient()
 *
 * Returns PKG_TLS_OK on success, PKG_TLS_PENDING when the caller should
 * retry after socket activity, and PKG_TLS_ERR on failure.
 * On failure the caller must close the connection because negotiation or
 * handshake bytes may already have been exchanged.
 */
int
pkg_tls_accept_step(pkg_tls_ctx_t *ctx, struct pkg_conn *pc,
	const void *request, const void *response, size_t negotiation_size)
{
    struct pkg_tls_accept_state *state;
    SSL *ssl;
    int fd;
    int saved_flags = 0;
    int status;

    if (!ctx || !pc || pc->pkc_tx_kind != 0 ||
	negotiation_size > PKG_TLS_NEGOTIATION_MAX ||
	(negotiation_size && (!request || !response)))
	return PKG_TLS_ERR;
    fd = pkg_get_read_fd(pc);
    if (!_pkg_tls_set_nonblocking(fd, &saved_flags))
	return PKG_TLS_ERR;

    state = (struct pkg_tls_accept_state *)pc->pkc_tls_ctx;
    if (!state) {
	state = (struct pkg_tls_accept_state *)calloc(1,
	    sizeof(struct pkg_tls_accept_state));
	if (!state)
	    return PKG_TLS_ERR;
	pkg_set_tls(pc, state, NULL, NULL, NULL,
	    _pkg_tls_accept_state_free);
    }

    if (state->stage == 0 && negotiation_size) {
	status = _pkg_tls_accept_transfer_step(fd, state->message,
	    negotiation_size, &state->transferred, 0);
	if (status != PKG_TLS_OK)
	    goto accept_done;
	if (memcmp(state->message, request, negotiation_size) != 0) {
	    status = PKG_TLS_ERR;
	    goto accept_done;
	}
	memcpy(state->message, response, negotiation_size);
	state->transferred = 0;
	state->stage = 1;
    }
    if (state->stage == 1 && negotiation_size) {
	status = _pkg_tls_accept_transfer_step(fd, state->message,
	    negotiation_size, &state->transferred, 1);
	if (status != PKG_TLS_OK)
	    goto accept_done;
	state->ssl = SSL_new((SSL_CTX *)ctx);
	if (!state->ssl || SSL_set_fd(state->ssl, fd) != 1) {
	    _pkg_tls_log_errors("libpkg TLS accept setup");
	    status = PKG_TLS_ERR;
	    goto accept_done;
	}
	state->stage = 2;
    }
    if (!negotiation_size && state->stage == 0) {
	state->ssl = SSL_new((SSL_CTX *)ctx);
	if (!state->ssl || SSL_set_fd(state->ssl, fd) != 1) {
	    _pkg_tls_log_errors("libpkg TLS accept setup");
	    status = PKG_TLS_ERR;
	    goto accept_done;
	}
	state->stage = 2;
    }

    status = SSL_accept(state->ssl);
    if (status == 1) {
	ssl = state->ssl;
	state->ssl = NULL;
	_pkg_tls_accept_state_free(state);
	pkg_set_tls(pc, ssl, _pkg_ssl_read, _pkg_ssl_write,
	    _pkg_ssl_pending,
	    _pkg_ssl_free);
	status = PKG_TLS_OK;
    } else {
	int ssl_error = SSL_get_error(state->ssl, status);
	if (ssl_error == SSL_ERROR_WANT_READ ||
	    ssl_error == SSL_ERROR_WANT_WRITE) {
	    status = PKG_TLS_PENDING;
	} else {
	    _pkg_tls_log_errors("libpkg SSL_accept");
	    status = PKG_TLS_ERR;
	}
    }

accept_done:
    _pkg_tls_restore_blocking(fd, saved_flags);
    return status;
}

/**
 * Create an SSL_CTX for use by a TLS client.  CA verification is
 * disabled because the server normally uses a per-session self-signed cert;
 * pkg_tls_connect() verifies its public-key fingerprint instead.  Callers
 * should free with pkg_tls_ctx_free().
 *
 * Returns a new SSL_CTX on success, NULL on failure.
 */
pkg_tls_ctx_t *
pkg_tls_client_ctx(void)
{
    SSL_CTX *ctx;

    ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) {
	_pkg_tls_log_errors("SSL_CTX_new (client)");
	return NULL;
    }

    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);

    /* The connection-specific public-key pin is checked after handshake. */
    SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, NULL);

    return (pkg_tls_ctx_t *)ctx;
}


/**
 * Perform the TLS client-side handshake on a newly opened struct pkg_conn
 * and require its certificate public key to match expected_fingerprint.
 * On success the callbacks are set.
 *
 * @param ctx   SSL_CTX created by pkg_tls_client_ctx()
 * @param pc    pkg_conn just returned by pkg_open()
 * @param expected_fingerprint expected SHA-256 public-key fingerprint
 *
 * Returns PKG_TLS_OK on success, PKG_TLS_ERR on failure.
 */
int
pkg_tls_connect(pkg_tls_ctx_t *ctx, struct pkg_conn *pc,
	const char *expected_fingerprint, const void *request,
	const void *response, size_t negotiation_size)
{
    return _pkg_tls_handshake((SSL_CTX *)ctx, pc, 0,
	expected_fingerprint, request, response, negotiation_size);
}


void
pkg_tls_ctx_free(pkg_tls_ctx_t *ctx)
{
    if (ctx)
	SSL_CTX_free((SSL_CTX *)ctx);
}


int
pkg_tls_available(void)
{
    return 1;
}

#else

int
pkg_tls_available(void)
{
    return 0;
}

pkg_tls_ctx_t *
pkg_tls_server_ctx(const char *UNUSED(certfile), const char *UNUSED(keyfile))
{
    return NULL;
}

pkg_tls_ctx_t *
pkg_tls_client_ctx(void)
{
    return NULL;
}

void
pkg_tls_ctx_free(pkg_tls_ctx_t *UNUSED(ctx))
{
}

int
pkg_tls_server_fingerprint(pkg_tls_ctx_t *UNUSED(ctx),
	char *UNUSED(buffer), size_t UNUSED(buffer_size))
{
    return 0;
}

int
pkg_tls_fingerprint_valid(const char *UNUSED(text))
{
    return 0;
}

int
pkg_tls_accept_step(pkg_tls_ctx_t *UNUSED(ctx),
	struct pkg_conn *UNUSED(pc), const void *UNUSED(request),
	const void *UNUSED(response), size_t UNUSED(negotiation_size))
{
    return PKG_TLS_ERR;
}

int
pkg_tls_connect(pkg_tls_ctx_t *UNUSED(ctx), struct pkg_conn *UNUSED(pc),
	const char *UNUSED(expected_fingerprint),
	const void *UNUSED(request), const void *UNUSED(response),
	size_t UNUSED(negotiation_size))
{
    return PKG_TLS_ERR;
}

#endif /* HAVE_OPENSSL_SSL_H */

/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
