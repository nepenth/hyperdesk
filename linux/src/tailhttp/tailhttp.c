#include "tailhttp_request_internal.h"
#include <fcntl.h>
#ifdef TAILHTTP_HAS_OPENSSL
#include <openssl/err.h>
#endif

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool overflow;
} body_accum_t;

static bool accum_chunk(const uint8_t *data, size_t len, void *userdata) {
    body_accum_t *a = (body_accum_t *)userdata;
    if (a->len + len > TAILHTTP_MAX_BODY_BYTES) {
        a->overflow = true;
        return false;
    }
    if (a->len + len + 1 > a->cap) {
        size_t ncap = a->cap ? a->cap * 2 : 4096;
        while (ncap < a->len + len + 1) ncap *= 2;
        if (ncap > TAILHTTP_MAX_BODY_BYTES + 1) ncap = TAILHTTP_MAX_BODY_BYTES + 1;
        char *nb = (char *)realloc(a->buf, ncap);
        if (!nb) {
            a->overflow = true;
            return false;
        }
        a->buf = nb;
        a->cap = ncap;
    }
    memcpy(a->buf + a->len, data, len);
    a->len += len;
    a->buf[a->len] = '\0';
    return true;
}

static int wait_for_request_bytes(tailhttp_conn_t *conn, int timeout_ms) {
    if (conn->rx_pos < conn->rx_len) return 1;
    ssize_t n = tailhttp_recv_interruptible(conn, conn->rx_buf, conn->rx_cap, timeout_ms);
    if (n > 0) {
        conn->rx_pos = 0;
        conn->rx_len = (size_t)n;
        return 1;
    }
    return 0;
}

static void *conn_worker(void *arg) {
    tailhttp_conn_t *conn = (tailhttp_conn_t *)arg;
    tailhttp_server_t *srv = conn->srv;

    sigset_t pipe_mask;
    sigemptyset(&pipe_mask);
    sigaddset(&pipe_mask, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_mask, NULL);

    struct timeval tv = { .tv_sec = 30, .tv_usec = 0 };
    setsockopt(conn->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(conn->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#ifdef SO_NOSIGPIPE
    int one = 1;
    setsockopt(conn->fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    int nodelay = 1;
    setsockopt(conn->fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

#ifdef TAILHTTP_HAS_OPENSSL
    if (srv->ssl_ctx) {
        int fl = fcntl(conn->fd, F_GETFL, 0);
        if (fl >= 0) (void)fcntl(conn->fd, F_SETFL, fl | O_NONBLOCK);
        conn->ssl = SSL_new(srv->ssl_ctx);
        if (!conn->ssl || SSL_set_fd(conn->ssl, conn->fd) != 1) {
            if (conn->ssl) {
                SSL_free(conn->ssl);
                conn->ssl = NULL;
            }
            close(conn->fd);
            free(conn->rx_buf);
            free(conn);
            atomic_fetch_sub(&srv->active_conns, 1);
            return NULL;
        }
        struct timespec hs_ts;
        clock_gettime(CLOCK_MONOTONIC, &hs_ts);
        int64_t hs_deadline = (int64_t)hs_ts.tv_sec * 1000LL + (int64_t)(hs_ts.tv_nsec / 1000000L) + 10000LL;
        bool hs_ok = false;
        while (atomic_load_explicit(&srv->running, memory_order_relaxed)) {
            int arc = SSL_accept(conn->ssl);
            if (arc == 1) {
                hs_ok = true;
                break;
            }
            int ssl_err = SSL_get_error(conn->ssl, arc);
            if (ssl_err != SSL_ERROR_WANT_READ && ssl_err != SSL_ERROR_WANT_WRITE) {
                break;
            }
            clock_gettime(CLOCK_MONOTONIC, &hs_ts);
            int64_t now_ms = (int64_t)hs_ts.tv_sec * 1000LL + (int64_t)(hs_ts.tv_nsec / 1000000L);
            if (now_ms >= hs_deadline) break;
            int rem = (int)(hs_deadline - now_ms);
            if (rem > TAILHTTP_POLL_SLICE_MS) rem = TAILHTTP_POLL_SLICE_MS;
            struct pollfd pfd;
            pfd.fd = conn->fd;
            pfd.events = (ssl_err == SSL_ERROR_WANT_WRITE) ? POLLOUT : POLLIN;
            pfd.revents = 0;
            int prc = poll(&pfd, 1, rem);
            if (prc < 0 && errno != EINTR) break;
            if (prc > 0 && (pfd.revents & (POLLERR | POLLNVAL))) break;
        }
        if (!hs_ok) {
            SSL_free(conn->ssl);
            conn->ssl = NULL;
            close(conn->fd);
            free(conn->rx_buf);
            free(conn);
            atomic_fetch_sub(&srv->active_conns, 1);
            return NULL;
        }
    }
#endif

    int req_count = 0;
    while (atomic_load_explicit(&srv->running, memory_order_relaxed)) {
        if (conn->rx_pos >= conn->rx_len) {
            int idle_ms = (req_count == 0) ? TAILHTTP_INITIAL_IDLE_MS : TAILHTTP_KEEPALIVE_IDLE_MS;
            if (wait_for_request_bytes(conn, idle_ms) <= 0) {
                break;
            }
        }

        conn->content_length = -1;
        conn->chunked = false;
        conn->response_sent = false;
        conn->keep_alive = false;
        conn->body_complete = true;
        conn->send_failed = false;
        conn->is_head = false;

        tailhttp_req_t req;
        parse_status_t ps = tailhttp_parse_request_head(conn, &req);
        if (ps == PARSE_EOF) {
            break;
        }
        if (ps == PARSE_BAD_REQUEST) {
            conn->keep_alive = false;
            tailhttp_send_error(conn, 400, "Bad request", NULL, false);
            break;
        }
        if (ps == PARSE_HEADER_TOO_LARGE) {
            conn->keep_alive = false;
            tailhttp_send_error(conn, 431, "Request header fields too large", NULL, false);
            break;
        }

        req_count++;
        bool streaming = srv->is_streaming && srv->is_streaming(&req, srv->userdata);
        bool body_ok = true;
        if (!streaming && (req.chunked || req.content_length > 0)) {
            if (!req.chunked && req.content_length > TAILHTTP_MAX_BODY_BYTES) {
                conn->keep_alive = false;
                tailhttp_send_error(conn, 413, "Payload too large", NULL, false);
                body_ok = false;
            } else {
                body_accum_t acc = {0};
                if (tailhttp_stream_body(conn, accum_chunk, &acc) != 0) {
                    free(acc.buf);
                    conn->keep_alive = false;
                    tailhttp_send_error(conn, acc.overflow ? 413 : 400,
                                        acc.overflow ? "Payload too large" : "Invalid request body",
                                        NULL, false);
                    body_ok = false;
                } else {
                    req.body = acc.buf;
                    req.body_len = acc.len;
                }
            }
        }
        if (body_ok && srv->on_request) {
            srv->on_request(conn, &req, srv->userdata);
            if (!conn->response_sent) {
                conn->keep_alive = false;
                tailhttp_send_error(conn, 404, "Not found", NULL, false);
            }
        }
        tailhttp_free_req(&req);

        if (!body_ok || !conn->keep_alive || !conn->body_complete || conn->send_failed) {
            break;
        }
    }

#ifdef TAILHTTP_HAS_OPENSSL
    if (conn->ssl) {
        if (!conn->send_failed) {
            (void)SSL_shutdown(conn->ssl);
        }
        SSL_free(conn->ssl);
        conn->ssl = NULL;
    }
#endif
    if (!conn->body_complete && conn->response_sent && !conn->send_failed) {
        shutdown(conn->fd, SHUT_WR);
    }
    close(conn->fd);
    free(conn->rx_buf);
    free(conn);
    atomic_fetch_sub(&srv->active_conns, 1);
    return NULL;
}

static void *accept_loop(void *arg) {
    tailhttp_server_t *srv = (tailhttp_server_t *)arg;
    struct pollfd pfds[2];
    pfds[0].fd = srv->listen_fd;
    pfds[0].events = POLLIN;
    pfds[1].fd = srv->wake_pipe[0];
    pfds[1].events = POLLIN;

    while (atomic_load(&srv->running)) {
        int rc = poll(pfds, 2, 500);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc == 0) continue;
        if (pfds[1].revents & POLLIN) {
            char drain[16];
            ssize_t ign = read(srv->wake_pipe[0], drain, sizeof(drain));
            (void)ign;
            if (!atomic_load(&srv->running)) break;
        }
        if (pfds[0].revents & POLLIN) {
            struct sockaddr_storage ss;
            socklen_t slen = sizeof(ss);
            int cfd = accept(srv->listen_fd, (struct sockaddr *)&ss, &slen);
            if (cfd < 0) continue;

            if (atomic_load(&srv->active_conns) >= TAILHTTP_MAX_CONNS) {
                close(cfd);
                continue;
            }

            tailhttp_conn_t *conn = (tailhttp_conn_t *)calloc(1, sizeof(*conn));
            if (!conn) {
                close(cfd);
                continue;
            }
            conn->fd = cfd;
            conn->srv = srv;
            conn->rx_cap = 16384;
            conn->rx_buf = (uint8_t *)malloc(conn->rx_cap);
            if (!conn->rx_buf) {
                close(cfd);
                free(conn);
                continue;
            }
            if (ss.ss_family == AF_INET) {
                struct sockaddr_in *s4 = (struct sockaddr_in *)&ss;
                inet_ntop(AF_INET, &s4->sin_addr, conn->peer_ip, sizeof(conn->peer_ip));
            } else if (ss.ss_family == AF_INET6) {
                struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)&ss;
                inet_ntop(AF_INET6, &s6->sin6_addr, conn->peer_ip, sizeof(conn->peer_ip));
            }

            atomic_fetch_add(&srv->active_conns, 1);
            pthread_t th;
            pthread_attr_t attr;
            pthread_attr_init(&attr);
            pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
            if (pthread_create(&th, &attr, conn_worker, conn) != 0) {
                atomic_fetch_sub(&srv->active_conns, 1);
                close(cfd);
                free(conn->rx_buf);
                free(conn);
            }
            pthread_attr_destroy(&attr);
        }
    }
    return NULL;
}

tailhttp_server_t *tailhttp_create(const tailhttp_config_t *cfg) {
    if (!cfg || !cfg->on_request) return NULL;
    tailhttp_server_t *srv = (tailhttp_server_t *)calloc(1, sizeof(*srv));
    if (!srv) return NULL;
    snprintf(srv->bind_addr, sizeof(srv->bind_addr), "%s",
             (cfg->bind_addr && cfg->bind_addr[0]) ? cfg->bind_addr : "127.0.0.1");
    srv->port = cfg->port;
    srv->listen_fd = -1;
    srv->wake_pipe[0] = -1;
    srv->wake_pipe[1] = -1;
    srv->on_request = cfg->on_request;
    srv->is_streaming = cfg->is_streaming;
    srv->userdata = cfg->userdata;
    atomic_init(&srv->running, false);
    atomic_init(&srv->active_conns, 0);

    bool has_cert = (cfg->tls_cert_path && cfg->tls_cert_path[0] != '\0');
    bool has_key = (cfg->tls_key_path && cfg->tls_key_path[0] != '\0');
    if (has_cert || has_key) {
#ifdef TAILHTTP_HAS_OPENSSL
        if (!has_cert || !has_key) {
            free(srv);
            return NULL;
        }
        SSL_CTX *ctx = SSL_CTX_new(TLS_server_method());
        if (!ctx) {
            free(srv);
            return NULL;
        }
        if (SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION) != 1 ||
            SSL_CTX_use_certificate_chain_file(ctx, cfg->tls_cert_path) != 1 ||
            SSL_CTX_use_PrivateKey_file(ctx, cfg->tls_key_path, SSL_FILETYPE_PEM) != 1 ||
            SSL_CTX_check_private_key(ctx) != 1) {
            SSL_CTX_free(ctx);
            free(srv);
            return NULL;
        }
        SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
        srv->ssl_ctx = ctx;
#else
        free(srv);
        return NULL;
#endif
    }
    return srv;
}

int tailhttp_start(tailhttp_server_t *srv) {
    if (!srv || srv->started) return -1;
    if (pipe(srv->wake_pipe) != 0) return -1;

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        close(srv->wake_pipe[0]);
        close(srv->wake_pipe[1]);
        srv->wake_pipe[0] = srv->wake_pipe[1] = -1;
        return -1;
    }

    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(srv->port);
    if (inet_pton(AF_INET, srv->bind_addr, &addr.sin_addr) != 1) {
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    }

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 64) != 0) {
        close(fd);
        close(srv->wake_pipe[0]);
        close(srv->wake_pipe[1]);
        srv->wake_pipe[0] = srv->wake_pipe[1] = -1;
        return -1;
    }

    socklen_t alen = sizeof(addr);
    if (getsockname(fd, (struct sockaddr *)&addr, &alen) == 0) {
        srv->port = ntohs(addr.sin_port);
    }

    srv->listen_fd = fd;
    atomic_store(&srv->running, true);
    if (pthread_create(&srv->accept_thread, NULL, accept_loop, srv) != 0) {
        atomic_store(&srv->running, false);
        close(fd);
        srv->listen_fd = -1;
        close(srv->wake_pipe[0]);
        close(srv->wake_pipe[1]);
        srv->wake_pipe[0] = srv->wake_pipe[1] = -1;
        return -1;
    }
    srv->started = true;
    return 0;
}

void tailhttp_stop(tailhttp_server_t *srv) {
    if (!srv || !srv->started) return;
    atomic_store(&srv->running, false);
    if (srv->wake_pipe[1] >= 0) {
        char b = 1;
        ssize_t ign = write(srv->wake_pipe[1], &b, 1);
        (void)ign;
    }
    pthread_join(srv->accept_thread, NULL);
    while (atomic_load(&srv->active_conns) > 0) {
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 5000000L };
        nanosleep(&ts, NULL);
    }
    srv->started = false;
    if (srv->listen_fd >= 0) {
        close(srv->listen_fd);
        srv->listen_fd = -1;
    }
    if (srv->wake_pipe[0] >= 0) {
        close(srv->wake_pipe[0]);
        srv->wake_pipe[0] = -1;
    }
    if (srv->wake_pipe[1] >= 0) {
        close(srv->wake_pipe[1]);
        srv->wake_pipe[1] = -1;
    }
}

void tailhttp_destroy(tailhttp_server_t *srv) {
    if (!srv) return;
    tailhttp_stop(srv);
#ifdef TAILHTTP_HAS_OPENSSL
    if (srv->ssl_ctx) {
        SSL_CTX_free(srv->ssl_ctx);
        srv->ssl_ctx = NULL;
    }
#endif
    free(srv);
}

uint16_t tailhttp_port(const tailhttp_server_t *srv) {
    return srv ? srv->port : 0;
}

bool tailhttp_is_tls(const tailhttp_server_t *srv) {
#ifdef TAILHTTP_HAS_OPENSSL
    return srv && srv->ssl_ctx != NULL;
#else
    (void)srv;
    return false;
#endif
}
