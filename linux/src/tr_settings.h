#pragma once

#include "tr_json.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TR_DEFAULT_ADMIN_PORT  7442
#define TR_DEFAULT_PORT        7444
#define TR_MAX_SAVED_PEERS     32

typedef struct {
    bool enabled;
    uint16_t port;
    char bind_addr[64];
    char token[65];
    char password_hash[160];
    char tls_cert[512];
    char tls_key[512];
    char public_host[256];
} tr_network_settings_t;

typedef struct {
    char id[128];
    char name[128];
    char host[256];
    uint16_t port;
    bool tls;
    char token[65];
    char mac[18];
    char broadcast[16];
    char subnet[24];
    char device_type[32];
} tr_saved_peer_t;

bool tr_settings_config_dir(char *out, size_t cap);
bool tr_settings_path(char *out, size_t cap);
int tr_settings_lock_acquire(const char *path);
void tr_settings_lock_release(int lock_fd);
bool tr_settings_write_atomic_0600(const char *path, const char *data, size_t len);

bool tr_settings_is_valid_port(int port, uint16_t admin_port);
bool tr_settings_parse_port_jv(const tr_jv_t *v, uint16_t admin_port, uint16_t *port_out);

void tr_settings_load_network(tr_network_settings_t *out);
bool tr_settings_save_network(const tr_network_settings_t *cfg);

size_t tr_settings_load_peers(tr_saved_peer_t *out, size_t max_out);
bool tr_settings_upsert_peer(const tr_saved_peer_t *peer);
bool tr_settings_remove_peer(const char *id_or_name);

#ifdef __cplusplus
}
#endif
