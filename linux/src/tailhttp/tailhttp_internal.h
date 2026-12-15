#pragma once

#include "tailhttp.h"

#include <pthread.h>
#include <stdatomic.h>

#ifdef TAILHTTP_HAS_OPENSSL
#include <openssl/ssl.h>
#endif

struct tailhttp_conn {
    int fd;
#ifdef TAILHTTP_HAS_OPENSSL
    SSL *ssl;
#endif
    char peer_ip[64];
    uint8_t *rx_buf;
    size_t rx_len;
    size_t rx_pos;
    size_t rx_cap;
    int64_t content_length;
    bool chunked;
    bool response_sent;
    bool keep_alive;
    bool body_complete;
    bool send_failed;
    bool is_head;
    tailhttp_server_t *srv;
};

struct tailhttp_server {
    char bind_addr[64];
    uint16_t port;
    int listen_fd;
    int wake_pipe[2];
#ifdef TAILHTTP_HAS_OPENSSL
    SSL_CTX *ssl_ctx;
#endif
    tailhttp_handler_cb on_request;
    tailhttp_is_streaming_cb is_streaming;
    void *userdata;
    pthread_t accept_thread;
    bool started;
    atomic_bool running;
    atomic_int active_conns;
};
