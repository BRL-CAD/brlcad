/*                           P K G . H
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
/** @addtogroup libpkg */
/** @{ */
/** @file pkg.h
 *
 * LIBPKG provides routines to manage multiplexing and de-multiplexing
 * synchronous and asynchronous messages across stream connections.
 *
 */

#ifndef PKG_H
#define PKG_H

#include "common.h"

/* for size_t */
#include <stddef.h>

#include "bu/vls.h"

#ifndef PKG_EXPORT
#  if defined(PKG_DLL_EXPORTS) && defined(PKG_DLL_IMPORTS)
#    error "Only PKG_DLL_EXPORTS or PKG_DLL_IMPORTS can be defined, not both."
#  elif defined(PKG_DLL_EXPORTS)
#    define PKG_EXPORT COMPILER_DLLEXPORT
#  elif defined(PKG_DLL_IMPORTS)
#    define PKG_EXPORT COMPILER_DLLIMPORT
#  else
#    define PKG_EXPORT
#  endif
#endif


#ifdef __cplusplus
extern "C" {
#endif

struct pkg_conn;

typedef void (*pkg_callback)(struct pkg_conn*, char*);
typedef void (*pkg_errlog)(const char *msg);

struct pkg_switch {
    unsigned short pks_type;	/**< @brief Type code */
    pkg_callback pks_handler;	/**< @brief Message Handler */
    const char *pks_title;	/**< @brief Description of message type */
    void *pks_user_data;        /**< @brief User defined pointer to data */
};

/**
 *  Format of the message header as it is transmitted over the network
 *  connection.  Internet network order is used.
 *  User Code should access pkc_len and pkc_type rather than
 *  looking into the header directly.
 *  Users should never need to know what this header looks like.
 */
#define PKG_MAGIC	0x41FE
struct pkg_header {
    unsigned char pkh_magic[2];	/**< @brief Ident */
    unsigned char pkh_type[2];	/**< @brief Message Type */
    unsigned char pkh_len[4];	/**< @brief Byte count of remainder */
};

#define	PKG_STREAMLEN	(32*1024)
struct pkg_conn {
    int	pkc_fd;					/**< @brief TCP connection fd */
    int pkc_in_fd;                              /**< @brief input fd for split-fd (pipe) transports */
    int pkc_out_fd;                             /**< @brief output fd for split-fd (pipe) transports */

    const struct pkg_switch *pkc_switch;	/**< @brief Array of message handlers */
    pkg_errlog pkc_errlog;			/**< @brief Error message logger */
    struct pkg_header pkc_hdr;			/**< @brief hdr of cur msg */
    size_t pkc_len;				/**< @brief pkg_len, in host order */
    unsigned short pkc_type;			/**< @brief pkg_type, in host order */
    void *pkc_user_data;                        /**< @brief User defined pointer to data for the current pkg_type */
    /* OUTPUT BUFFER */
    char pkc_stream[PKG_STREAMLEN];		/**< @brief output stream */
    unsigned int pkc_magic;			/**< @brief for validating pointers */
    int pkc_strpos;				/**< @brief index into stream buffer */
    /* FIRST LEVEL INPUT BUFFER */
    char *pkc_inbuf;				/**< @brief input stream buffer */
    int pkc_incur;				/**< @brief current pos in inbuf */
    int pkc_inend;				/**< @brief first unused pos in inbuf */
    int pkc_inlen;				/**< @brief length of pkc_inbuf */
    /* DYNAMIC BUFFER FOR USER */
    int pkc_left;				/**< @brief #  bytes pkg_get expects */
    /* neg->read new hdr, 0->all here, >0 ->more to come */
    char *pkc_buf;				/**< @brief start of dynamic buf */
    char *pkc_curpos;				/**< @brief current position in pkg_buf */
    void *pkc_server_data;			/**< @brief used to hold server data for callbacks */

    /**
     * Pluggable I/O layer for TLS (or any other stream cipher / framing).
     *
     * When pkc_tls_read / pkc_tls_write are non-NULL they completely
     * replace the raw fd reads/writes inside pkg_suckin(), pkg_send(),
     * pkg_2send(), and pkg_flush().  pkc_tls_ctx is the opaque context
     * pointer forwarded as the first argument to both callbacks.
     * pkc_tls_pending reports decrypted input buffered above the socket so
     * pkg_conn_poll() does not sleep while that input is available.
     *
     * pkc_tls_free (if non-NULL) is called by pkg_close() before
     * closing the socket so the TLS layer can free its own state.
     *
     * All four fields are zero-initialized by _pkg_makeconn().
     *
     * The callback signatures use ptrdiff_t (always defined via
     * <stddef.h>) rather than ssize_t to avoid POSIX-only header
     * dependencies in this public header.
     */
    void *pkc_tls_ctx;							/**< @brief opaque TLS state (e.g. SSL *) */
    ptrdiff_t (*pkc_tls_read)(void *ctx, void *buf, size_t n);		/**< @brief TLS read callback; NULL = use raw fd */
    ptrdiff_t (*pkc_tls_write)(void *ctx, const void *buf, size_t n);	/**< @brief TLS write callback; NULL = use raw fd */
    int (*pkc_tls_pending)(void *ctx);					/**< @brief non-zero when decrypted input is buffered */
    void (*pkc_tls_free)(void *ctx);					/**< @brief called by pkg_close() to free TLS state */
    char pkc_addr[128];        /**< @brief transport address string */
    char pkc_addr_env[160];    /**< @brief PKG_ADDR=... env string for child spawn */
    int  pkc_tx_kind;          /**< @brief transport kind: 0=socket/TCP, 1=pipe pair */
    int  pkc_listen_fd;        /**< @brief listening socket fd for lazy TCP accept */
    int  pkc_owns_fd;          /**< @brief !0 if pkg_close() closes the socket fd */
};
#define PKC_NULL	((struct pkg_conn *)0)
#define PKC_ERROR	((struct pkg_conn *)(-1L))


/**
 * Sends a VLS as a given message type across a pkg connection.
 */
#define pkg_send_vls(type, vlsp, pkg)	\
    pkg_send( (type), bu_vls_addr((vlsp)), bu_vls_strlen((vlsp))+1, (pkg) )


/**
 * Open a network connection to a host/server.
 *
 * Returns PKC_ERROR on error.
 */
PKG_EXPORT extern struct pkg_conn *pkg_open(const char *host, const char *service, const char *protocol, const char *username, const char *passwd, const struct pkg_switch* switchp, pkg_errlog errlog);

/**
 * Close a network connection.
 *
 * Gracefully release the connection block and close the connection.
 */
PKG_EXPORT extern void pkg_close(struct pkg_conn* pc);

PKG_EXPORT extern int pkg_process(struct pkg_conn *);

/**
 * Suck all data from the operating system into the internal buffer.
 *
 * This is done with large buffers, to maximize the efficiency of the
 * data transfer from kernel to user.
 *
 * It is expected that the read() system call will return as much data
 * as the kernel has, UP TO the size indicated.  The only time the
 * read() may be expected to block is when the kernel does not have
 * any data at all.  Thus, it is wise to call call this routine only
 * if:
 *
 *	a)  select() has indicated the presence of data, or
 *	b)  blocking is acceptable.
 *
 * This routine is the only place where data is taken off the network.
 * All input is appended to the internal buffer for later processing.
 *
 * Subscripting was used for pkc_incur/pkc_inend to avoid having to
 * recompute pointers after a realloc().
 *
 * Returns -
 *	-1 on error
 *	 0 on EOF
 *	 1 success
 */
PKG_EXPORT extern int pkg_suckin(struct pkg_conn *);

/**
 * Send a message on the connection.
 *
 * Send the user's data, prefaced with an identifying header which
 * contains a message type value.  All header fields are exchanged in
 * "network order".
 *
 * Note that the whole message (header + data) should be transmitted
 * by TCP with only one TCP_PUSH at the end, due to the use of
 * writev().
 *
 * Returns number of bytes of user data actually sent.
 */
PKG_EXPORT extern int pkg_send(int type, const char *buf, size_t len, struct pkg_conn* pc);

/**
 * Send a two part message on the connection.
 *
 * Exactly like pkg_send, except user's data is located in two
 * disjoint buffers, rather than one.  Fiendishly useful!
 */
PKG_EXPORT extern int pkg_2send(int type, const char *buf1, size_t len1, const char *buf2, size_t len2, struct pkg_conn* pc);

/**
 * Send a message that doesn't need a push.
 *
 * Exactly like pkg_send except no "push" is necessary here.  If the
 * packet is sufficiently small (MAXQLEN) it will be placed in the
 * pkc_stream buffer (after flushing this buffer if there insufficient
 * room).  If it is larger than this limit, it is sent via pkg_send
 * (who will do a pkg_flush if there is already data in the stream
 * queue).
 *
 * Returns number of bytes of user data actually sent (or queued).
 */
PKG_EXPORT extern int pkg_stream(int type, const char *buf, size_t len, struct pkg_conn* pc);

/**
 * Empty the stream buffer of any queued messages.
 *
 * Flush any pending data in the pkc_stream buffer.
 *
 * Returns < 0 on failure, else number of bytes sent.
 */
PKG_EXPORT extern int pkg_flush(struct pkg_conn* pc);

/**
 * Wait for a specific msg, user buf, processing others.
 *
 * This routine implements a blocking read on the network connection
 * until a message of 'type' type is received.  This can be useful for
 * implementing the synchronous portions of a query/reply exchange.
 * All messages of any other type are processed by pkg_block().
 *
 * Returns the length of the message actually received, or -1 on error.
 */
PKG_EXPORT extern int pkg_waitfor(int type, char *buf, size_t len, struct pkg_conn* pc);

/**
 * Wait for specific msg, malloc buf, processing others.
 *
 * This routine implements a blocking read on the network connection
 * until a message of 'type' type is received.  This can be useful for
 * implementing the synchronous portions of a query/reply exchange.
 * All messages of any other type are processed by pkg_block().
 *
 * The buffer to contain the actual message is acquired via malloc(),
 * and the caller must free it.
 *
 * Returns pointer to message buffer, or NULL.
 */
PKG_EXPORT extern char *pkg_bwaitfor(int type, struct pkg_conn* pc);

/**
 * Wait until a full message has been read.
 *
 * This routine blocks, waiting for one complete message to arrive
 * from the network.  The actual handling of the message is done with
 * _pkg_dispatch(), which invokes the user-supplied message handler.
 *
 * This routine can be used in a loop to pass the time while waiting
 * for a flag to be changed by the arrival of an asynchronous message,
 * or for the arrival of a message of uncertain type.
 *
 * The companion routine is pkg_process(), which does not block.
 *
 * Control returns to the caller after one full message is processed.
 * Returns -1 on error, etc.
 */
PKG_EXPORT extern int pkg_block(struct pkg_conn* pc);

/****************************
 * Transport accessors      *
 ****************************/

/**
 * Return the file descriptor a caller should pass to select(), poll(),
 * QSocketNotifier, libuv, etc. for read-readiness notification.
 *
 * Hides the distinction between bidirectional sockets (where read and
 * write share a single fd) and pipe-pair connections (where the read
 * end is a separate fd kept internally as pkc_in_fd).  Callers should
 * use this in preference to looking at pkc_fd / pkc_in_fd directly.
 *
 * Returns -1 on error.
 */
PKG_EXPORT extern int pkg_get_read_fd(const struct pkg_conn *pc);

/**
 * Return the file descriptor used for write-readiness notification.
 * Equal to pkg_get_read_fd() for bidirectional transports (TCP /
 * socketpair); for pipe-pair connections this is the write fd.
 *
 * Returns -1 on error.
 */
PKG_EXPORT extern int pkg_get_write_fd(const struct pkg_conn *pc);

/**
 * Return non-zero if the connection uses split read/write fds (i.e.
 * the unidirectional pipe transport; pkc_in_fd != pkc_out_fd).
 * Use this in preference to inspecting pkc_fd / pkc_in_fd / pkc_out_fd
 * directly so future transport changes remain source-compatible.
 */
PKG_EXPORT extern int pkg_is_stdio_mode(const struct pkg_conn *pc);

/**
 * Set the kernel send-buffer size on the underlying socket
 * (equivalent to setsockopt(SOL_SOCKET, SO_SNDBUF)).
 *
 * Silently succeeds (returns 0) for transports where send-buffer
 * tuning is not applicable (pipe / split-fd connections).
 *
 * Returns 0 on success, -1 on error.
 */
PKG_EXPORT extern int pkg_set_send_buffer(struct pkg_conn *pc, size_t bytes);

/**
 * Set the kernel receive-buffer size on the underlying socket
 * (equivalent to setsockopt(SOL_SOCKET, SO_RCVBUF)).
 *
 * Silently succeeds (returns 0) for transports where receive-buffer
 * tuning is not applicable.  Returns 0 on success, -1 on error.
 */
PKG_EXPORT extern int pkg_set_recv_buffer(struct pkg_conn *pc, size_t bytes);

/**
 * Set TCP_NODELAY on the underlying socket.  No-op on non-TCP
 * transports.  Returns 0 on success, -1 on error.
 */
PKG_EXPORT extern int pkg_set_nodelay(struct pkg_conn *pc, int on);

/**
 * Install a TLS / framing-cipher I/O shim on the connection.
 *
 * When @p tls_read / @p tls_write are non-NULL they completely replace
 * the raw read()/write() calls inside pkg_suckin(), pkg_send(),
 * pkg_2send(), and pkg_flush().  @p tls_ctx is the opaque context
 * pointer forwarded as the first argument to both callbacks.
 * @p tls_pending reports decrypted input already buffered by the TLS layer.
 *
 * @p tls_free (if non-NULL) is invoked by pkg_close() before closing
 * the underlying transport so the TLS layer can free its own state.
 *
 * Returns 0 on success, -1 on error.
 */
PKG_EXPORT extern int pkg_set_tls(struct pkg_conn *pc,
				  void *tls_ctx,
				  ptrdiff_t (*tls_read)(void *ctx, void *buf, size_t n),
				  ptrdiff_t (*tls_write)(void *ctx, const void *buf, size_t n),
				  int (*tls_pending)(void *ctx),
				  void (*tls_free)(void *ctx));

/** Opaque context used by the optional libpkg TLS helpers. */
typedef void pkg_tls_ctx_t;

#define PKG_TLS_OK 1
#define PKG_TLS_ERR 0
#define PKG_TLS_PENDING (-1)
#define PKG_TLS_HANDSHAKE_TIMEOUT_MS 5000
#define PKG_TLS_HANDSHAKE_POLL_MS 10
#define PKG_TLS_FINGERPRINT_LEN 32
#define PKG_TLS_FINGERPRINT_HEX_LEN (PKG_TLS_FINGERPRINT_LEN * 2)
#define PKG_TLS_NEGOTIATION_MAX 64

/** Return non-zero when libpkg was built with TLS support. */
PKG_EXPORT extern int pkg_tls_available(void);

/**
 * Create a TLS server context.  If both paths are NULL, generate an
 * ephemeral self-signed identity.  Otherwise both paths must name PEM
 * certificate-chain and private-key files.  Free with pkg_tls_ctx_free().
 */
PKG_EXPORT extern pkg_tls_ctx_t *pkg_tls_server_ctx(const char *certfile,
						     const char *keyfile);

/** Create a certificate-pin-verifying TLS client context. */
PKG_EXPORT extern pkg_tls_ctx_t *pkg_tls_client_ctx(void);
PKG_EXPORT extern void pkg_tls_ctx_free(pkg_tls_ctx_t *ctx);

/** Write the server public-key SHA-256 fingerprint as lowercase hex. */
PKG_EXPORT extern int pkg_tls_server_fingerprint(pkg_tls_ctx_t *ctx,
						  char *buffer,
						  size_t buffer_size);

/** Return non-zero if text is a valid SHA-256 fingerprint in hex. */
PKG_EXPORT extern int pkg_tls_fingerprint_valid(const char *text);

/**
 * Advance a non-blocking server handshake.  Optional fixed-size request and
 * response tokens are exchanged in cleartext before TLS when
 * negotiation_size is non-zero.  Call again after socket activity when
 * PKG_TLS_PENDING is returned.  Close the connection on PKG_TLS_ERR.
 */
PKG_EXPORT extern int pkg_tls_accept_step(pkg_tls_ctx_t *ctx,
					   struct pkg_conn *pc,
					   const void *request,
					   const void *response,
					   size_t negotiation_size);

/**
 * Perform a blocking client handshake and verify the server public-key pin.
 * Optional request and response tokens have the same meaning as for
 * pkg_tls_accept_step().  The timeout is PKG_TLS_HANDSHAKE_TIMEOUT_MS.
 */
PKG_EXPORT extern int pkg_tls_connect(pkg_tls_ctx_t *ctx,
				       struct pkg_conn *pc,
				       const char *expected_fingerprint,
				       const void *request,
				       const void *response,
				       size_t negotiation_size);

/**
 * Wrap an already-connected socket fd in a pkg_conn without performing
 * any network connect/accept.
 *
 * Replaces the historical pattern of allocating a pkg_conn and
 * hand-initialising pkc_magic / pkc_fd / pkc_switch / pkc_left etc.
 * Used by callers that obtain a connected socket from another framework
 * (Tcl/Qt) and want to drive it through libpkg's framing protocol.
 *
 * On Windows this also performs WinSock initialisation if necessary.
 *
 * Returns a pkg_conn handle on success, PKC_ERROR on failure.
 */
PKG_EXPORT extern struct pkg_conn *pkg_adopt_socket(int fd,
						    const struct pkg_switch *switchp,
						    pkg_errlog errlog);

/**
 * Wrap a framework-owned connected socket without taking descriptor ownership.
 * The caller must keep the socket open until pkg_close() returns and remains
 * responsible for closing it afterward.
 */
PKG_EXPORT extern struct pkg_conn *pkg_borrow_socket(int fd,
						     const struct pkg_switch *switchp,
						     pkg_errlog errlog);


/****************************
 * Transport constants       *
 ****************************/

/** Environment variable read by a child to find its IPC channel address. */
#define PKG_ADDR_ENVVAR "PKG_ADDR"

/** Optional transport preference hint for pkg_pair(). */
#define PKG_TRANSPORT_PREFER_ENVVAR "PKG_TRANSPORT_PREFER"

/** Transport type for probing preference. */
typedef enum {
    PKG_TRANSPORT_AUTO   = 0, /**< @brief Use default probe order */
    PKG_TRANSPORT_PIPE   = 1, /**< @brief Anonymous pipe transport */
    PKG_TRANSPORT_SOCKET = 2, /**< @brief POSIX socketpair transport */
    PKG_TRANSPORT_TCP    = 3  /**< @brief TCP loopback transport */
} pkg_transport_t;


/****************************
 * Pair / connect API        *
 ****************************/

/**
 * Create a connected pair of pkg_conn handles.
 *
 * Probe order: pipe -> socketpair -> TCP loopback (or use preferred).  TCP
 * pairs are connected but cannot be exported to another process by address.
 * Returns 0 on success, -1 on failure.
 */
PKG_EXPORT extern int pkg_pair(struct pkg_conn **parent_end,
			       struct pkg_conn **child_end,
			       const struct pkg_switch *switchp,
			       pkg_errlog errlog);

PKG_EXPORT extern int pkg_pair_prefer(struct pkg_conn **parent_end,
				      struct pkg_conn **child_end,
				      const struct pkg_switch *switchp,
				      pkg_errlog errlog,
				      pkg_transport_t preferred);

/**
 * Return a "KEY=VALUE" env string for passing to a spawned child.
 * The pointer is valid until pkg_close().  Format: "PKG_ADDR=<addr>".
 * For pair transports, the address may be a child-side or parent-side
 * local IPC string, depending on which end is being exported.  Returns
 * NULL when the connected transport cannot be exported, as with a TCP pair.
 */
PKG_EXPORT extern const char *pkg_child_addr_env(struct pkg_conn *pc);

/**
 * Return just the raw address string (e.g. "pipe:4,7" or "socket:5")
 * for use in argv["-I addr"] style arguments to a child process.
 * Pair transports may also return parent-side variants such as
 * "pipe_parent:4,7" and "socket_parent:5".
 * The pointer is valid until pkg_close().  Returns NULL when the connected
 * transport cannot be represented by a reusable or inherited address.
 */
PKG_EXPORT extern const char *pkg_child_addr(struct pkg_conn *pc);

/** Return non-zero when an address adopts descriptors inherited across exec. */
PKG_EXPORT extern int pkg_addr_uses_inherited_fds(const char *addr);

/**
 * Connect an IPC endpoint from an address string.
 * Supports child-side and parent-side pair addresses, reusable local IPC
 * listener addresses returned by pkg_ipc_addr(), plus TCP loopback.
 * Callers should treat local IPC listener addresses as opaque strings.
 * Returns pkg_conn* on success, PKC_ERROR on failure.
 */
PKG_EXPORT extern struct pkg_conn *pkg_connect_addr(const char *addr,
						    const struct pkg_switch *switchp,
						    pkg_errlog errlog);

/**
 * Create an opaque local IPC listener address suitable for this process.
 *
 * The resulting address string is for local same-host communication and is
 * intended to be passed unchanged to a server's pkg_listen() and client-side
 * pkg_connect_addr() calls.  It does not bind the listener itself.  The
 * concrete transport is selected by libpkg for the current platform.
 * Current implementations include POSIX UNIX-domain sockets in a private
 * directory and Windows named pipes restricted to the current user and local
 * machine.  Callers must not parse the returned address.
 * Platforms may support inherited endpoint IPC via pkg_pair() even when
 * they do not provide a reusable listener transport here.
 *
 * Returns 0 on success, -1 if no local listener transport is available.
 */
PKG_EXPORT extern int pkg_ipc_addr(char *addr, size_t len,
				   const char *name_hint);

/**
 * Return non-zero when addr names a reusable listener-style IPC endpoint,
 * as opposed to a single inherited connected endpoint.
 */
PKG_EXPORT extern int pkg_addr_is_ipc_listener(const char *addr);

/**
 * Connect using the PKG_ADDR env var (child side).
 */
PKG_EXPORT extern struct pkg_conn *pkg_connect_env(const struct pkg_switch *switchp,
						   pkg_errlog errlog);

/**
 * Wrap an already-open fd pair into a pkg_conn.
 */
PKG_EXPORT extern struct pkg_conn *pkg_adopt_fds(int rfd, int wfd,
						  const struct pkg_switch *switchp,
						  pkg_errlog errlog);

/**
 * Wrap stdin(0)/stdout(1) as a pkg connection (inetd/pipe mode).
 */
PKG_EXPORT extern struct pkg_conn *pkg_adopt_stdio(const struct pkg_switch *switchp,
						   pkg_errlog errlog);

/**
 * Move the connection's descriptors above min_fd.  On Windows, socket
 * transports cannot be renumbered and return -1 when below min_fd.
 * Returns 0 on success, -1 on error.
 */
PKG_EXPORT extern int pkg_move_high_fd(struct pkg_conn *pc, int min_fd);

/**
 * Poll a connection for readable input without consuming it.
 *
 * EOF and disconnected transports report as readable so the caller can use
 * pkg_suckin() to observe the closure and retire the connection.
 *
 * Returns 1 when input or EOF is ready, 0 when no input is ready, and -1 on
 * error.
 */
PKG_EXPORT extern int pkg_conn_poll(const struct pkg_conn *pc);


/****************************
 * Listener API              *
 ****************************/

struct pkg_listener;
typedef struct pkg_listener pkg_listener_t;

/**
 * Listen on a TCP service or local IPC address.  For TCP, an optional numeric
 * IPv4 interface restricts the bind address; NULL binds all interfaces.  A
 * numeric service of zero requests an ephemeral port, available afterward via
 * pkg_get_listener_port().
 */
PKG_EXPORT extern pkg_listener_t *pkg_listen(const char *service,
					     const char *iface_or_null,
					     int backlog,
					     pkg_errlog errlog);
/**
 * Accept a listener connection.  If nonblocking is non-zero, return
 * PKC_NULL when no client is pending and PKC_ERROR on failure.
 */
PKG_EXPORT extern struct pkg_conn *pkg_accept(pkg_listener_t *L,
					      const struct pkg_switch *switchp,
					      pkg_errlog errlog,
					      int nonblocking);
PKG_EXPORT extern int pkg_get_listener_fd(const pkg_listener_t *L);
/**
 * Return the bound TCP port in host byte order, or -1 for a non-TCP
 * listener or invalid listener.
 */
PKG_EXPORT extern int pkg_get_listener_port(const pkg_listener_t *L);
PKG_EXPORT extern void pkg_listener_close(pkg_listener_t *L);


/****************************
 * Multiplexer API           *
 ****************************/

struct pkg_mux;
typedef struct pkg_mux pkg_mux_t;

PKG_EXPORT extern pkg_mux_t *pkg_mux_create(void);
PKG_EXPORT extern void pkg_mux_destroy(pkg_mux_t *m);
PKG_EXPORT extern int pkg_mux_add_conn(pkg_mux_t *m, const struct pkg_conn *pc);
PKG_EXPORT extern int pkg_mux_add_listener(pkg_mux_t *m, const pkg_listener_t *L);
PKG_EXPORT extern int pkg_mux_add_fd(pkg_mux_t *m, int fd, int is_socket);
PKG_EXPORT extern void pkg_mux_remove_fd(pkg_mux_t *m, int fd);
PKG_EXPORT extern int pkg_mux_wait(pkg_mux_t *m, int timeout_ms);
PKG_EXPORT extern int pkg_mux_is_ready_conn(const pkg_mux_t *m, const struct pkg_conn *pc);
PKG_EXPORT extern int pkg_mux_is_ready_listener(const pkg_mux_t *m, const pkg_listener_t *L);
PKG_EXPORT extern int pkg_mux_is_ready_fd(const pkg_mux_t *m, int fd);


/****************************
 * Data conversion routines *
 ****************************/

/**
 * Get a 16-bit short from a char[2] array
 */
PKG_EXPORT extern unsigned short pkg_gshort(char *buf);

/**
 * Get a 32-bit long from a char[4] array
 */
PKG_EXPORT extern unsigned long pkg_glong(char *buf);

/**
 * Put a 16-bit short into a char[2] array
 */
PKG_EXPORT extern char *pkg_pshort(char *buf, unsigned short s);

/**
 * Put a 32-bit long into a char[4] array
 */
PKG_EXPORT extern char *pkg_plong(char *buf, unsigned long l);

/**
 * returns a human-readable string describing this version of the
 * LIBPKG library.
 */
PKG_EXPORT extern const char *pkg_version(void);

#ifdef __cplusplus
}
#endif

#endif /* PKG_H */

/** @} */
/*
 * Local Variables:
 * mode: C
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8
 */
