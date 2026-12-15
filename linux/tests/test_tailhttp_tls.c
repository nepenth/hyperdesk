#include "tailhttp/tailhttp.h"

#include <arpa/inet.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            exit(1);                                                              \
        }                                                                         \
    } while (0)

static bool generate_self_signed_pem(const char *cert_path, const char *key_path) {
    EVP_PKEY_CTX *pctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, NULL);
    if (!pctx) return false;
    EVP_PKEY *pkey = NULL;
    if (EVP_PKEY_keygen_init(pctx) <= 0 ||
        EVP_PKEY_CTX_set_rsa_keygen_bits(pctx, 2048) <= 0 ||
        EVP_PKEY_keygen(pctx, &pkey) <= 0) {
        EVP_PKEY_CTX_free(pctx);
        return false;
    }
    EVP_PKEY_CTX_free(pctx);

    X509 *x509 = X509_new();
    if (!x509) {
        EVP_PKEY_free(pkey);
        return false;
    }
    X509_set_version(x509, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(x509), 1);
    X509_gmtime_adj(X509_get_notBefore(x509), 0);
    X509_gmtime_adj(X509_get_notAfter(x509), 3600);
    X509_set_pubkey(x509, pkey);
    X509_NAME *name = X509_NAME_new();
    if (!name) {
        X509_free(x509);
        EVP_PKEY_free(pkey);
        return false;
    }
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, (const unsigned char *)"localhost", -1, -1, 0);
    X509_set_subject_name(x509, name);
    X509_set_issuer_name(x509, name);
    X509_NAME_free(name);
    bool ok = (X509_sign(x509, pkey, EVP_sha256()) > 0);

    FILE *kf = fopen(key_path, "wb");
    FILE *cf = fopen(cert_path, "wb");
    if (!kf || !cf || !ok) {
        if (kf) fclose(kf);
        if (cf) fclose(cf);
        X509_free(x509);
        EVP_PKEY_free(pkey);
        return false;
    }
    ok = (PEM_write_PrivateKey(kf, pkey, NULL, NULL, 0, NULL, NULL) == 1) &&
         (PEM_write_X509(cf, x509) == 1);
    fclose(kf);
    fclose(cf);
    X509_free(x509);
    EVP_PKEY_free(pkey);
    return ok;
}

static void on_tls_request(tailhttp_conn_t *conn, const tailhttp_req_t *req, void *userdata) {
    (void)userdata;
    if (strcmp(req->method, "GET") == 0 && strcmp(req->path, "/ping") == 0) {
        tailhttp_send_json(conn, 200, "{\"tls\":true}", 12, NULL);
        return;
    }
    if (strcmp(req->method, "POST") == 0 && strcmp(req->path, "/echo") == 0) {
        tailhttp_send_bytes(conn, 200, "text/plain",
                            req->body ? req->body : "", req->body_len, NULL);
        return;
    }
    tailhttp_send_error(conn, 404, "Not found", NULL, false);
}

static void tls_http_exchange(uint16_t port, const char *raw_req, char *resp, size_t cap) {
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    CHECK(ctx != NULL);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(fd >= 0);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);

    SSL *ssl = SSL_new(ctx);
    CHECK(ssl != NULL);
    SSL_set_fd(ssl, fd);
    CHECK(SSL_connect(ssl) == 1);

    size_t req_len = strlen(raw_req);
    CHECK(SSL_write(ssl, raw_req, (int)req_len) == (int)req_len);

    size_t total = 0;
    while (total + 1 < cap) {
        int r = SSL_read(ssl, resp + total, (int)(cap - 1 - total));
        if (r <= 0) break;
        total += (size_t)r;
    }
    resp[total] = '\0';

    SSL_shutdown(ssl);
    SSL_free(ssl);
    close(fd);
    SSL_CTX_free(ctx);
}

int main(void) {
    char cert_path[128];
    char key_path[128];
    snprintf(cert_path, sizeof(cert_path), "/tmp/hd_tls_test_%ld.crt", (long)getpid());
    snprintf(key_path, sizeof(key_path), "/tmp/hd_tls_test_%ld.key", (long)getpid());

    CHECK(generate_self_signed_pem(cert_path, key_path));

    /* Missing cert/key must fail cleanly */
    tailhttp_config_t bad_cfg;
    memset(&bad_cfg, 0, sizeof(bad_cfg));
    bad_cfg.bind_addr = "127.0.0.1";
    bad_cfg.port = 0;
    bad_cfg.tls_cert_path = "/tmp/nonexistent-cert-hyperdesk.pem";
    bad_cfg.tls_key_path = "/tmp/nonexistent-key-hyperdesk.pem";
    bad_cfg.on_request = on_tls_request;
    CHECK(tailhttp_create(&bad_cfg) == NULL);

    /* Valid cert+key starts HTTPS listener */
    tailhttp_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.bind_addr = "127.0.0.1";
    cfg.port = 0;
    cfg.tls_cert_path = cert_path;
    cfg.tls_key_path = key_path;
    cfg.on_request = on_tls_request;

    tailhttp_server_t *srv = tailhttp_create(&cfg);
    CHECK(srv != NULL);
    CHECK(tailhttp_is_tls(srv) == true);
    CHECK(tailhttp_start(srv) == 0);
    uint16_t port = tailhttp_port(srv);
    CHECK(port > 0);

    char resp[4096];
    tls_http_exchange(port,
                      "GET /ping HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n",
                      resp, sizeof(resp));
    CHECK(strstr(resp, "200 OK") != NULL);
    CHECK(strstr(resp, "{\"tls\":true}") != NULL);

    tls_http_exchange(port,
                      "POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 11\r\nConnection: close\r\n\r\nhello-https",
                      resp, sizeof(resp));
    CHECK(strstr(resp, "200 OK") != NULL);
    CHECK(strstr(resp, "hello-https") != NULL);

    tailhttp_stop(srv);
    tailhttp_destroy(srv);

    unlink(cert_path);
    unlink(key_path);
    printf("test_tailhttp_tls: all assertions passed\n");
    return 0;
}
