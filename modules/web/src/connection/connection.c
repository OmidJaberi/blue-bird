#include <blue-bird/utils/platform.h>
#include "blue-bird/web/error.h"

#include <stdlib.h>
#include <string.h>

#include "connection/connection.h"

#define BB_CONNECTION_INITIAL_BUFFER_SIZE 4096

bb_connection_t *bb_connection_create(bb_socket_t fd)
{
    bb_connection_t *connection = malloc(sizeof(bb_connection_t));

    if (!connection)
    {
        return NULL;
    }

    connection->fd = fd;
    connection->connect_pending = false;
    connection->state = BB_CONNECTION_READING;

    // Read buffer
    connection->buffer = malloc(BB_CONNECTION_INITIAL_BUFFER_SIZE);
    if (!connection->buffer)
    {
        free(connection);
        return NULL;
    }

    connection->buffer_length = 0;
    connection->buffer_capacity = BB_CONNECTION_INITIAL_BUFFER_SIZE;
    connection->buffer[0] = '\0';

    // Write buffer
    connection->write_data = NULL;
    connection->write_pending = false;

    // Transport: every connection starts out as plain TCP. Server-side
    // TLS connections are upgraded in place via bb_connection_upgrade_to_tls()
    // right after accept, before any data is read.
    connection->transport = bb_transport_create_tcp(fd);
    if (!connection->transport)
    {
        free(connection->buffer);
        free(connection);
        return NULL;
    }
    connection->read_io_hint = BB_CONN_IO_DEFAULT;
    connection->write_io_hint = BB_CONN_IO_DEFAULT;

    return connection;
}

bb_connection_t *bb_connection_create_non_blocking(bb_socket_t fd)
{
    bb_connection_t *conn = bb_connection_create(fd);
    if (conn)
    {
        bb_socket_set_nonblocking(fd);
    }
    return conn;
}

void bb_connection_destroy(bb_connection_t *connection)
{
    if (!connection)
    {
        return;
    }

    if (connection->transport)
    {
        // Best-effort, non-blocking: we don't loop waiting for the
        // peer's close_notify, but we do give OpenSSL a chance to send
        // ours. Cleanup must never block on network I/O.
        bb_transport_shutdown(connection->transport);
        bb_transport_destroy(connection->transport);
        connection->transport = NULL;
    }

    bb_socket_close(connection->fd);
    free(connection->buffer);

    while (connection->write_data)
    {
        write_buffer_t *next = connection->write_data->next;
        free(connection->write_data->write_buffer);
        free(connection->write_data);
        connection->write_data = next;
    }

    free(connection);
}

bb_transport_status_t bb_connection_shutdown_step(bb_connection_t *connection)
{
    if (!connection || !connection->transport)
    {
        return BB_TRANSPORT_OK;
    }

    return bb_transport_shutdown(connection->transport);
}

int bb_connection_buffer_add(bb_connection_t *connection, char *buffer, size_t length)
{
    if (!connection)
    {
        return -1;
    }
    if (length == 0)
        return 0;

    write_buffer_t **write_data = &(connection->write_data);
    while (*write_data)
    {
        write_data = &((*write_data)->next);
    }
    *write_data = calloc(1, sizeof(write_buffer_t));
    if (!*write_data)
    {
        free(buffer);
        return 1;
    }
    
    (*write_data)->write_buffer = buffer;
    (*write_data)->write_length = length;
    (*write_data)->write_offset = 0;

    return 0;
}

/* An emptied read buffer larger than this goes back to its initial size. */
#define BB_CONNECTION_SHRINK_THRESHOLD (4 * BB_CONNECTION_INITIAL_BUFFER_SIZE)

void bb_connection_discard_read(bb_connection_t *connection, size_t n)
{
    if (!connection || !connection->buffer)
    {
        return;
    }

    if (n > connection->buffer_length)
    {
        n = connection->buffer_length;
    }

    if (n > 0)
    {
        size_t remaining = connection->buffer_length - n;
        if (remaining > 0)
        {
            memmove(connection->buffer, connection->buffer + n, remaining);
        }
        connection->buffer_length = remaining;
        connection->buffer[remaining] = '\0';
    }

    if (connection->buffer_length == 0 && connection->buffer_capacity > BB_CONNECTION_SHRINK_THRESHOLD)
    {
        /* Best effort: if the smaller block cannot be had, keep the big one. */
        char *smaller = realloc(connection->buffer, BB_CONNECTION_INITIAL_BUFFER_SIZE);
        if (smaller)
        {
            connection->buffer = smaller;
            connection->buffer_capacity = BB_CONNECTION_INITIAL_BUFFER_SIZE;
            connection->buffer[0] = '\0';
        }
    }
}

bb_connection_t *bb_connection_serve(int port)
{
    bb_socket_t server_fd = -1;
    struct sockaddr_in address;
    int opt = 1;

    // Create socket
    if ((server_fd = socket(AF_INET, SOCK_STREAM, 0)) < 0)
    {
        return NULL;
    }

    if (bb_socket_set_nonblocking(server_fd) != 0)
    {
        bb_socket_close(server_fd);
        return NULL;
    }

    // Reuse port
    if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof(opt)))
    {
        bb_socket_close(server_fd);
        return NULL;
    }

    address.sin_family = AF_INET;
    address.sin_addr.s_addr = INADDR_ANY;
    address.sin_port = htons(port);

    // Bind
    if (bind(server_fd, (struct sockaddr *)&address, sizeof(address)) < 0)
    {
        bb_socket_close(server_fd);
        return NULL;
    }

    // Listen. The accept queue must absorb connection bursts while the event
    // loop is busy; the platform default is the largest queue the OS allows
    // (or a generous fixed size), see BB_LISTEN_BACKLOG in platform.h.
    if (bb_socket_listen(server_fd, BB_LISTEN_BACKLOG) != 0)
    {
        bb_socket_close(server_fd);
        return NULL;
    }

    bb_connection_t *connection = bb_connection_create(server_fd);
    if (!connection)
    {
        bb_socket_close(server_fd);
    }
    return connection;
}

/* --------------------------------------------------------------------- */
/* Descriptor-exhaustion rejection (EMFILE/ENFILE)                       */
/* --------------------------------------------------------------------- */

/*
 * accept() hands out a brand-new descriptor per completed connection.
 * When the process (EMFILE) or system (ENFILE) runs out of descriptors,
 * accept() fails with no way to hand the pending client an fd. If we
 * just return NULL at that point, the completed connection stays in the
 * listen backlog: the listener remains readable, so the event loop's
 * accept task re-fires on every tick and hits the same EMFILE/ENFILE
 * forever -- a busy loop that never makes progress and starves the
 * connections already being served.
 *
 * The standard cure (the same "spare descriptor" trick nginx and
 * lighttpd use) is to hold one descriptor permanently in reserve that is
 * not a live connection. When accept() reports EMFILE/ENFILE, close the
 * spare to free exactly one slot, accept() the pending connection, close
 * it right away -- a clean, decisive rejection the peer observes as EOF
 * or a reset instead of a hang -- and then reopen the spare. Draining a
 * single connection per accept() call bounds the work done per event
 * loop tick; the accept task is naturally re-invoked for any backlog
 * that remains.
 */
static bb_socket_t _bb_connection_spare_fd = BB_INVALID_SOCKET;

static bb_socket_t _bb_connection_spare_fd_open(void)
{
#if defined(_WIN32)
    /* A bare socket occupies one slot of the process's socket-handle
     * table -- the same table accept() draws from. */
    return socket(AF_INET, SOCK_STREAM, 0);
#else
    /* An empty file is enough to hold one descriptor. */
    return open("/dev/null", O_RDWR);
#endif
}

/* Establishes the reserved descriptor the first time it is needed.
 * Must only run while the table still has room; the rejection path
 * handles the case where even this fails. */
static void _bb_connection_ensure_spare_fd(void)
{
    if (_bb_connection_spare_fd == BB_INVALID_SOCKET)
    {
        _bb_connection_spare_fd = _bb_connection_spare_fd_open();
    }
}

/*
 * Accepts and rejects a single pending connection using the reserved
 * spare descriptor. Returns 0 if a connection was drained, -1 if there
 * was nothing to drain or no spare was established.
 */
static int _bb_connection_reject_pending(bb_socket_t server_fd)
{
    if (_bb_connection_spare_fd == BB_INVALID_SOCKET)
    {
        /* The process was already out of descriptors before the first
         * accept() ran, so no reserve could be established. Nothing we
         * can trade; fall back to plain failure. */
        return -1;
    }

    bb_socket_close(_bb_connection_spare_fd);
    _bb_connection_spare_fd = BB_INVALID_SOCKET;

    bb_socket_t rejected = accept(server_fd, NULL, NULL);

    if (!bb_socket_is_invalid(rejected))
    {
        /* Peer was connected but has no slot to be served in; closing
         * immediately is the rejection. */
        bb_socket_close(rejected);
    }

    /* Re-arm the reserve for the next exhaustion event. If this fails it
     * is harmless: the reserve is re-created lazily on a later accept. */
    _bb_connection_spare_fd = _bb_connection_spare_fd_open();

    return bb_socket_is_invalid(rejected) ? -1 : 0;
}

bb_connection_t *bb_connection_accept(bb_socket_t server_fd)
{
    _bb_connection_ensure_spare_fd();

    struct sockaddr_in address;

    socklen_t addrlen = sizeof(address);

    bb_socket_t client_fd = accept(server_fd, (struct sockaddr *)&address, &addrlen);

    if (!bb_socket_is_invalid(client_fd))
    {
        if (bb_socket_set_nonblocking(client_fd) != 0)
        {
            bb_socket_close(client_fd);
            return NULL;
        }

        bb_connection_t *connection = bb_connection_create(client_fd);

        if (!connection)
        {
            bb_socket_close(client_fd);
        }
        return connection;
    }

    /*
    * Nonblocking socket: no more pending connections (EAGAIN/EWOULDBLOCK
    * are the normal "nothing waiting" case). The exception is a full
    * descriptor table: the pending connection cannot be served, and
    * leaving it queued would keep the listener readable forever, so it
    * must be drained and rejected outright.
    */
    if (bb_socket_fd_exhausted())
    {
        _bb_connection_reject_pending(server_fd);
    }

    return NULL;
}

static int _connect(const char *host, const char *port_str)
{
    struct addrinfo hints = {0};
    struct addrinfo *res = NULL;

    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    int rc = getaddrinfo(host, port_str, &hints, &res);
    if (rc != 0)
    {
        return -1;
    }

    bb_socket_t fd = -1;

    for (struct addrinfo *p = res; p != NULL; p = p->ai_next)
    {
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0)
            continue;

        if (!bb_socket_is_invalid(connect(fd, p->ai_addr, p->ai_addrlen)))
        {
            break;
        }

        bb_socket_close(fd);
        fd = -1;
    }

    freeaddrinfo(res);

    return fd;
}

bb_connection_t *bb_connection_connect(const char *host, const char *port_str)
{
    bb_socket_t fd = _connect(host, port_str);

    if (fd < 0)
    {
        return NULL;
    }

    bb_connection_t *connection = bb_connection_create(fd);
    if (!connection)
    {
        bb_socket_close(fd);
    }
    return connection;
}

static int _bb_socket_connect_in_progress(void)
{
#if defined(_WIN32)
    int error = bb_socket_last_error();
    return error == WSAEWOULDBLOCK || error == WSAEINPROGRESS || error == WSAEALREADY;
#else
    int error = bb_socket_last_error();
    return error == EINPROGRESS || error == EALREADY || error == EWOULDBLOCK || error == EAGAIN;
#endif
}

bb_connection_t *bb_connection_connect_nonblocking(const char *host, const char *port_str)
{
    if (!host || !*host || !port_str || !*port_str)
        return NULL;

    struct addrinfo hints = {0};
    struct addrinfo *res = NULL;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    /* Name resolution is currently synchronous; socket connect itself is not. */
    if (getaddrinfo(host, port_str, &hints, &res) != 0)
        return NULL;

    bb_connection_t *connection = NULL;
    for (struct addrinfo *p = res; p; p = p->ai_next)
    {
        bb_socket_t fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (bb_socket_is_invalid(fd))
            continue;

        if (bb_socket_set_nonblocking(fd) != 0)
        {
            bb_socket_close(fd);
            continue;
        }

        int rc = connect(fd, p->ai_addr, (int)p->ai_addrlen);
        bool pending = false;
        if (rc == BB_SOCKET_ERROR)
        {
            if (!_bb_socket_connect_in_progress())
            {
                bb_socket_close(fd);
                continue;
            }
            pending = true;
        }

        connection = bb_connection_create(fd);
        if (!connection)
        {
            bb_socket_close(fd);
            break;
        }
        connection->connect_pending = pending;
        break;
    }

    freeaddrinfo(res);
    return connection;
}

bb_error_t bb_connection_complete_connect(bb_connection_t *connection)
{
    if (!connection)
        return BB_ERROR(BB_ERR_NULL, "Null connection.");
    if (!connection->connect_pending)
        return BB_SUCCESS();

    int socket_error = 0;
#if defined(_WIN32)
    int length = (int)sizeof(socket_error);
    if (getsockopt(connection->fd, SOL_SOCKET, SO_ERROR, (char *)&socket_error, &length) == SOCKET_ERROR)
#else
    socklen_t length = (socklen_t)sizeof(socket_error);
    if (getsockopt(connection->fd, SOL_SOCKET, SO_ERROR, &socket_error, &length) == -1)
#endif
        return BB_ERROR(BB_ERR_NETWORK, "Failed to inspect pending socket connection.");

    if (socket_error != 0)
        return BB_ERROR(BB_ERR_NETWORK, "TCP connection failed.");

    connection->connect_pending = false;
    return BB_SUCCESS();
}

int bb_connection_upgrade_to_tls(bb_connection_t *connection, bb_tls_context_t *tls_ctx)
{
    if (!connection || !tls_ctx)
    {
        return -1;
    }

    bb_transport_t *tls_transport = bb_transport_create_tls_server(connection->fd, tls_ctx);
    if (!tls_transport)
    {
        return -1;
    }

    /* The old (plain TCP) transport never owned the fd, so tearing it
     * down here can't double-close the socket. */
    if (connection->transport)
    {
        bb_transport_destroy(connection->transport);
    }

    connection->transport = tls_transport;
    connection->state = BB_CONNECTION_HANDSHAKE;
    connection->read_io_hint = BB_CONN_IO_DEFAULT;
    connection->write_io_hint = BB_CONN_IO_DEFAULT;

    return 0;
}

int bb_connection_upgrade_to_tls_client(
    bb_connection_t *connection,
    bb_tls_context_t *tls_ctx,
    const char *hostname)
{
    if (!connection || !tls_ctx || !hostname || !*hostname ||
        connection->state == BB_CONNECTION_CLOSED ||
        connection->state == BB_CONNECTION_HANDSHAKE)
    {
        return -1;
    }

    bb_transport_t *tls_transport = bb_transport_create_tls_client(
        connection->fd, tls_ctx, hostname);
    if (!tls_transport)
    {
        return -1;
    }

    if (connection->transport)
    {
        bb_transport_destroy(connection->transport);
    }

    connection->transport = tls_transport;
    connection->state = BB_CONNECTION_HANDSHAKE;
    /* SSL_connect starts by emitting ClientHello; watch writability first. */
    connection->read_io_hint = BB_CONN_IO_NEED_WRITE;
    connection->write_io_hint = BB_CONN_IO_DEFAULT;
    return 0;
}

bb_error_t bb_connection_perform_tls_handshake(bb_connection_t *connection)
{
    if (!connection || !connection->transport ||
        connection->state != BB_CONNECTION_HANDSHAKE)
    {
        return BB_ERROR(BB_ERR_TLS_HANDSHAKE, "Connection is not awaiting a TLS handshake.");
    }

    bb_transport_status_t status = bb_transport_handshake(connection->transport);
    switch (status)
    {
        case BB_TRANSPORT_OK:
            connection->state = BB_CONNECTION_READING;
            connection->read_io_hint = BB_CONN_IO_DEFAULT;
            return BB_SUCCESS();
        case BB_TRANSPORT_WANT_READ:
        case BB_TRANSPORT_WANT_WRITE:
            return BB_ERROR(BB_ERR_TLS_HANDSHAKE, "Blocking TLS handshake unexpectedly requires readiness polling.");
        case BB_TRANSPORT_CLOSED:
            connection->state = BB_CONNECTION_CLOSED;
            return BB_ERROR(BB_ERR_CONNECTION_CLOSED, "Peer closed connection during TLS handshake.");
        case BB_TRANSPORT_ERROR:
        default:
            connection->state = BB_CONNECTION_CLOSED;
            return BB_ERROR(BB_ERR_TLS_HANDSHAKE, "TLS handshake failed.");
    }
}

bb_error_t bb_connection_read(bb_connection_t *connection)
{
    if (!connection)
    {
        return BB_ERROR(BB_ERR_NULL, "Null connection.");
    }

    if (connection->state == BB_CONNECTION_CLOSED)
    {
        return BB_ERROR(BB_ERR_CONNECTION_CLOSED, "Connection closed.");
    }

    /* Outbound TLS may be layered over a socket whose nonblocking TCP
     * connect has not completed yet. The async driver invokes this only
     * after the socket's initial writable notification. */
    if (connection->connect_pending)
    {
        bb_error_t connect_err = bb_connection_complete_connect(connection);
        if (BB_FAILED(connect_err))
        {
            connection->state = BB_CONNECTION_CLOSED;
            return connect_err;
        }
    }

    /* TLS handshake gates everything: HTTP/WebSocket parsing must never
     * see bytes until the transport says the handshake is complete. */
    if (connection->state == BB_CONNECTION_HANDSHAKE)
    {
        bb_transport_status_t hs = bb_transport_handshake(connection->transport);

        switch (hs)
        {
            case BB_TRANSPORT_OK:
                connection->state = BB_CONNECTION_READING;
                break; /* fall through into the normal read loop below */

            case BB_TRANSPORT_WANT_READ:
                connection->read_io_hint = BB_CONN_IO_DEFAULT;
                return BB_SUCCESS();

            case BB_TRANSPORT_WANT_WRITE:
                connection->read_io_hint = BB_CONN_IO_NEED_WRITE;
                return BB_SUCCESS();

            case BB_TRANSPORT_CLOSED:
                connection->state = BB_CONNECTION_CLOSED;
                return BB_ERROR(BB_ERR_CONNECTION_CLOSED, "Peer closed connection during TLS handshake.");

            case BB_TRANSPORT_ERROR:
            default:
                connection->state = BB_CONNECTION_CLOSED;
                return BB_ERROR(BB_ERR_TLS_HANDSHAKE, "TLS handshake failed.");
        }
    }

    connection->read_io_hint = BB_CONN_IO_DEFAULT;

    while (1)
    {
        /* Ensure space for incoming data and terminating '\0'. */
        if (connection->buffer_length + 1 >= connection->buffer_capacity)
        {
            /* Already at the hard cap: refuse to grow any further
             * rather than let a slow/never-completing payload double
             * the buffer forever. */
            if (connection->buffer_capacity >= BB_CONNECTION_MAX_BUFFER_SIZE)
            {
                connection->state = BB_CONNECTION_CLOSED;
                return BB_ERROR(BB_ERR_PAYLOAD_TOO_LARGE, "Request payload exceeded the maximum buffer size.");
            }

            size_t new_capacity = connection->buffer_capacity * 2;

            /* Guard against size_t overflow on the doubling above, and
             * clamp so a single growth step can never overshoot the
             * hard cap. */
            if (new_capacity < connection->buffer_capacity || new_capacity > BB_CONNECTION_MAX_BUFFER_SIZE)
            {
                new_capacity = BB_CONNECTION_MAX_BUFFER_SIZE;
            }

            char *tmp = realloc(connection->buffer, new_capacity);
            if (!tmp)
            {
                return BB_ERROR(BB_ERR_ALLOC, "Failed to grow connection buffer.");
            }
            connection->buffer = tmp;
            connection->buffer_capacity = new_capacity;
        }

        size_t n = 0;
        bb_transport_status_t st = bb_transport_read(
            connection->transport,
            connection->buffer + connection->buffer_length,
            connection->buffer_capacity - connection->buffer_length - 1,
            &n
        );

        if (st == BB_TRANSPORT_OK)
        {
            connection->buffer_length += n;
            connection->buffer[connection->buffer_length] = '\0';
            continue;
        }

        /* Peer performed an orderly shutdown (EOF). */
        if (st == BB_TRANSPORT_CLOSED)
        {
            connection->state = BB_CONNECTION_CLOSED;
            return BB_SUCCESS();
        }

        /* No more data available right now. */
        if (st == BB_TRANSPORT_WANT_READ)
        {
            break;
        }

        /* TLS needs to write before it can make read progress
         * (handshake renegotiation, session ticket update, etc). The
         * async connection layer watches for this and flips the
         * poller's interest to WRITE for us. */
        if (st == BB_TRANSPORT_WANT_WRITE)
        {
            connection->read_io_hint = BB_CONN_IO_NEED_WRITE;
            break;
        }

        return BB_ERROR(BB_ERR_IO, "Socket read failed.");
    }
    return BB_SUCCESS();
}

bb_error_t bb_connection_write(bb_connection_t *connection)
{
    if (!connection)
    {
        return BB_ERROR(BB_ERR_NULL, "Null connection.");
    }

    if (connection->state == BB_CONNECTION_CLOSED)
    {
        return BB_ERROR(BB_ERR_CONNECTION_CLOSED, "Connection closed.");
    }

    if (connection->state == BB_CONNECTION_HANDSHAKE)
    {
        return BB_ERROR(BB_ERR_TLS_HANDSHAKE, "Application data cannot be written before the TLS handshake completes.");
    }

    connection->write_io_hint = BB_CONN_IO_DEFAULT;

    while (connection->write_data != NULL)
    {
        while (connection->write_data->write_offset < connection->write_data->write_length)
        {
            size_t n = 0;
            bb_transport_status_t st = bb_transport_write(
                connection->transport,
                connection->write_data->write_buffer + connection->write_data->write_offset,
                connection->write_data->write_length - connection->write_data->write_offset,
                &n
            );

            if (st == BB_TRANSPORT_OK)
            {
                connection->write_data->write_offset += n;
                continue;
            }

            /* Send buffer is full right now -- normal backpressure. */
            if (st == BB_TRANSPORT_WANT_WRITE)
            {
                return BB_SUCCESS();
            }

            /* TLS needs to read before it can make write progress. The
             * async connection layer flips the poller's interest to
             * READ for us; the write buffer is left exactly as-is
             * (no bytes discarded), so the retry resumes cleanly. */
            if (st == BB_TRANSPORT_WANT_READ)
            {
                connection->write_io_hint = BB_CONN_IO_NEED_READ;
                return BB_SUCCESS();
            }

            /* Peer disconnected. */
            if (st == BB_TRANSPORT_CLOSED)
            {
                connection->state = BB_CONNECTION_CLOSED;
                return BB_ERROR(BB_ERR_CONNECTION_CLOSED, "Connection closed.");
            }

            return BB_ERROR(BB_ERR_IO, "Socket write failed.");
        }

        /* Finished writing the current buffer. */
        write_buffer_t *completed = connection->write_data;
        connection->write_data = completed->next;

        free(completed->write_buffer);
        free(completed);
    }

    return BB_SUCCESS();
}
