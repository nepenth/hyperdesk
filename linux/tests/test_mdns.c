#include "tr_mdns.h"
#include "tr_net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            exit(1);                                                              \
        }                                                                         \
    } while (0)

static void test_mdns_roundtrip(void) {
    tr_mdns_service_t svc;
    memset(&svc, 0, sizeof(svc));
    snprintf(svc.instance_name, sizeof(svc.instance_name), "macbook-pro");
    snprintf(svc.host_label, sizeof(svc.host_label), "macbook-pro");
    snprintf(svc.id, sizeof(svc.id), "macbook-pro-id");
    snprintf(svc.device_type, sizeof(svc.device_type), "laptop");
    snprintf(svc.public_host, sizeof(svc.public_host), "macbook.lan.example");
    snprintf(svc.ipv4, sizeof(svc.ipv4), "192.168.1.42");
    svc.port = 7444;
    svc.tls = true;

    uint8_t pkt[1500];
    size_t plen = tr_mdns_build_announce_packet(&svc, 120, pkt, sizeof(pkt));
    CHECK(plen > 48);

    tr_mdns_peer_t peers[4];
    size_t count = 0;
    CHECK(tr_mdns_parse_packet(pkt, plen, "192.168.1.42", peers, &count, 4));
    CHECK(count == 1);
    CHECK(strcmp(peers[0].name, "macbook-pro") == 0);
    CHECK(strcmp(peers[0].id, "macbook-pro-id") == 0);
    CHECK(strcmp(peers[0].ipv4, "192.168.1.42") == 0);
    CHECK(strcmp(peers[0].public_host, "macbook.lan.example") == 0);
    CHECK(strcmp(peers[0].host, "macbook.lan.example") == 0);
    CHECK(strcmp(peers[0].device_type, "laptop") == 0);
    CHECK(peers[0].port == 7444);
    CHECK(peers[0].tls == true);

    /* Without public_host, preferred host falls back to IPv4 */
    svc.public_host[0] = '\0';
    svc.tls = false;
    plen = tr_mdns_build_announce_packet(&svc, 120, pkt, sizeof(pkt));
    CHECK(plen > 48);
    count = 0;
    CHECK(tr_mdns_parse_packet(pkt, plen, "192.168.1.42", peers, &count, 4));
    CHECK(count == 1);
    CHECK(strcmp(peers[0].host, "192.168.1.42") == 0);
    CHECK(peers[0].tls == false);

    /* Goodbye packet (TTL=0) should not emit a live peer */
    plen = tr_mdns_build_announce_packet(&svc, 0, pkt, sizeof(pkt));
    CHECK(plen > 48);
    count = 0;
    CHECK(!tr_mdns_parse_packet(pkt, plen, "192.168.1.42", peers, &count, 4));
    CHECK(count == 0);

    /* Query packet builds cleanly */
    uint8_t qpkt[256];
    size_t qlen = tr_mdns_build_query_packet(qpkt, sizeof(qpkt));
    CHECK(qlen > 12);
    CHECK(qpkt[4] == 0 && qpkt[5] == 1); /* QDCOUNT = 1 */
}

static void test_net_helpers(void) {
    char host[128];
    tr_net_strip_port("192.168.1.10:7444", host, sizeof(host));
    CHECK(strcmp(host, "192.168.1.10") == 0);

    tr_net_strip_port("desktop.lan.example:7444", host, sizeof(host));
    CHECK(strcmp(host, "desktop.lan.example") == 0);

    tr_net_strip_port("desktop.lan.example", host, sizeof(host));
    CHECK(strcmp(host, "desktop.lan.example") == 0);

    tr_net_strip_port("[fe80::1]:7444", host, sizeof(host));
    CHECK(strcmp(host, "fe80::1") == 0);

    CHECK(tr_parse_rfc3339_utc("2025-01-01T00:00:00Z") == 1735689600);
    CHECK(tr_parse_rfc3339_utc("0001-01-01T00:00:00Z") == 0);
    CHECK(tr_parse_rfc3339_utc("not-a-timestamp") == 0);
}

static void test_advertiser_lifecycle(void) {
    tr_mdns_service_t svc;
    memset(&svc, 0, sizeof(svc));
    snprintf(svc.instance_name, sizeof(svc.instance_name), "test-host");
    snprintf(svc.host_label, sizeof(svc.host_label), "test-host");
    snprintf(svc.id, sizeof(svc.id), "test-host-id");
    snprintf(svc.device_type, sizeof(svc.device_type), "desktop");
    snprintf(svc.ipv4, sizeof(svc.ipv4), "192.168.1.99");
    svc.port = 7444;
    svc.tls = false;

    /* Regression test: non-blocking wake pipe ensures update() and stop()
     * never deadlock waiting for another byte on the wake pipe. */
    tr_mdns_advertiser_t *adv = tr_mdns_advertiser_start(&svc);
    if (!adv) {
        /* Restricted CI/container without multicast support: skip gracefully. */
        return;
    }
    svc.tls = true;
    snprintf(svc.public_host, sizeof(svc.public_host), "test.lan.example");
    tr_mdns_advertiser_update(adv, &svc);
    usleep(30000);
    tr_mdns_advertiser_stop(adv);
}

int main(void) {
    test_mdns_roundtrip();
    test_net_helpers();
    test_advertiser_lifecycle();
    printf("test_mdns: all assertions passed\n");
    return 0;
}
