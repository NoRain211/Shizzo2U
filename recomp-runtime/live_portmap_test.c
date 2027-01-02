/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Loopback unit tests for live_portmap*.c: URL SSRF checks, UPnP IGD XML
   parsing, PCP (RFC 6887), NAT-PMP (RFC 6886), UPnP IGD SSDP + HTTP/SOAP
   (725 retry, 501 reporting, multi-service fallback, pre-existing rule
   preservation, keep-alive Content-Length and chunked framing, malformed
   status lines, 718 on renewal, cross-host SSRF pinning, and DeletePortMapping
   on teardown), and mismatched external ports. Touches only 127.0.0.1. */

#include "live_portmap_internal.h"
#include "live_portmap.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
typedef DWORD (WINAPI *TestThreadFn)(void *);
typedef HANDLE TestThread;
typedef volatile LONG TestStopFlag;
static void stop_set(TestStopFlag *f) { InterlockedExchange(f, 1); }
static bool stop_get(const TestStopFlag *f) { return InterlockedCompareExchange((TestStopFlag *)f, 0, 0) != 0; }
#else
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
typedef void *(*TestThreadFn)(void *);
typedef pthread_t TestThread;
typedef atomic_int TestStopFlag;
static void stop_set(TestStopFlag *f) { atomic_store(f, 1); }
static bool stop_get(const TestStopFlag *f) { return atomic_load(f) != 0; }
#endif

static int failures;

static void check(const char *name, bool ok)
{
    if (!ok) {
        fprintf(stderr, "FAIL live_portmap_test: %s\n", name);
        ++failures;
    }
}

static void sleep_ms(unsigned ms)
{
#ifdef _WIN32
    Sleep(ms);
#else
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)((ms % 1000u) * 1000000u);
    (void)nanosleep(&ts, NULL);
#endif
}

static uint16_t get16be(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] << 8 | (uint16_t)p[1]);
}

static uint32_t get32be(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];
}

static void put16be(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xffu);
}

static void put32be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v & 0xffu);
}

static bool wait_readable(SOCKET s, unsigned ms)
{
#ifdef _WIN32
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(s, &fds);
    struct timeval tv;
    tv.tv_sec = (long)(ms / 1000u);
    tv.tv_usec = (long)((ms % 1000u) * 1000u);
    return select((int)s + 1, &fds, NULL, NULL, &tv) > 0;
#else
    struct pollfd pfd;
    pfd.fd = s;
    pfd.events = POLLIN;
    pfd.revents = 0;
    return poll(&pfd, 1, (int)ms) > 0;
#endif
}

static SOCKET bind_udp_loopback(uint16_t *port_out)
{
    const SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return INVALID_SOCKET;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0u;
    PortmapSockLen len = sizeof addr;
    if (bind(s, (const struct sockaddr *)&addr, sizeof addr) != 0 ||
        getsockname(s, (struct sockaddr *)&addr, &len) != 0) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    *port_out = ntohs(addr.sin_port);
    return s;
}

static SOCKET bind_tcp_loopback_ip(uint32_t ipv4_net, uint16_t *port_out)
{
    const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return INVALID_SOCKET;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ipv4_net;
    addr.sin_port = 0u;
    PortmapSockLen len = sizeof addr;
    if (bind(s, (const struct sockaddr *)&addr, sizeof addr) != 0 ||
        listen(s, 8) != 0 ||
        getsockname(s, (struct sockaddr *)&addr, &len) != 0) {
        closesocket(s);
        return INVALID_SOCKET;
    }
    *port_out = ntohs(addr.sin_port);
    return s;
}

static SOCKET bind_tcp_loopback(uint16_t *port_out)
{
    return bind_tcp_loopback_ip(htonl(INADDR_LOOPBACK), port_out);
}

/* Waits until the mapper reaches want, or settles on another final state. */
static bool wait_for_state(RecompLivePortmapStatus *out, RecompLivePortmapState want, unsigned max_ms)
{
    for (unsigned elapsed = 0u; elapsed < max_ms; elapsed += 10u) {
        recomp_live_portmap_status(out);
        if (out->state == want || out->state == RECOMP_LIVE_PORTMAP_FAILED) return true;
        sleep_ms(10u);
    }
    recomp_live_portmap_status(out);
    return false;
}

static void start_thread(TestThreadFn fn, void *arg, TestThread *out)
{
#ifdef _WIN32
    *out = CreateThread(NULL, 0u, fn, arg, 0u, NULL);
#else
    (void)pthread_create(out, NULL, fn, arg);
#endif
}

static void join_thread(TestThread t)
{
#ifdef _WIN32
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
#else
    pthread_join(t, NULL);
#endif
}

/* Reads a complete HTTP request (headers + Content-Length body) without assuming a single recv(). */
static int recv_http_request(SOCKET cli, char *buf, size_t cap)
{
    size_t total = 0u;
    size_t want_total = 0u;
    bool have_headers = false;
    for (unsigned spins = 0u; spins < 50u && total + 1u < cap; ++spins) {
        if (!wait_readable(cli, 20u)) {
            if (have_headers && total >= want_total) break;
            continue;
        }
        const int n = (int)recv(cli, buf + total, (int)(cap - 1u - total), 0);
        if (n <= 0) break;
        total += (size_t)n;
        buf[total] = '\0';
        if (!have_headers) {
            const char *sep = strstr(buf, "\r\n\r\n");
            if (sep != NULL) {
                have_headers = true;
                want_total = (size_t)(sep - buf) + 4u;
                const char *cl = strstr(buf, "Content-Length:");
                if (cl != NULL && cl < sep) want_total += (size_t)strtoul(cl + 15, NULL, 10);
            }
        }
        if (have_headers && total >= want_total) break;
    }
    buf[total] = '\0';
    return (int)total;
}

/* --- Stub server threads (observations read strictly after join_thread) --- */

typedef struct UdpGatewayStub {
    SOCKET sock;
    bool mode_pcp; /* true: answer PCP, false: answer NAT-PMP only */
    bool return_zero_lease;
    unsigned wrong_port_from; /* from this map request on, grant another external port (0: never) */
    TestStopFlag stop;
    unsigned map_calls;
    bool saw_unmap;
    uint16_t mapped_internal;
    uint8_t pcp_nonce[12];
    bool unmap_nonce_matched;
} UdpGatewayStub;

/* The external port granted for one map (life != 0) or unmap request. */
static uint16_t stub_grant_port(UdpGatewayStub *st, uint32_t life, uint16_t iport, uint16_t eport)
{
    if (life == 0u) {
        st->saw_unmap = true;
        return 0u;
    }
    ++st->map_calls;
    st->mapped_internal = iport;
    if (st->wrong_port_from != 0u && st->map_calls >= st->wrong_port_from) return (uint16_t)(iport + 1u);
    return eport != 0u ? eport : iport;
}

#ifdef _WIN32
static DWORD WINAPI udp_gateway_thread(void *arg)
#else
static void *udp_gateway_thread(void *arg)
#endif
{
    UdpGatewayStub *st = (UdpGatewayStub *)arg;
    uint8_t pkt[256];
    while (!stop_get(&st->stop)) {
        if (!wait_readable(st->sock, 25u)) continue;
        struct sockaddr_in from;
        PortmapSockLen from_len = sizeof from;
        const int n = (int)recvfrom(st->sock, (char *)pkt, (int)sizeof pkt, 0,
            (struct sockaddr *)&from, &from_len);
        if (n <= 0) continue;
        if (st->mode_pcp && n >= 60 && pkt[0] == 2u && pkt[1] == 1u) {
            const uint32_t life = get32be(pkt + 4u);
            const uint16_t iport = get16be(pkt + 40u);
            const uint16_t eport = get16be(pkt + 42u);
            const uint16_t granted = stub_grant_port(st, life, iport, eport);
            if (life != 0u) memcpy(st->pcp_nonce, pkt + 24u, 12u);
            else st->unmap_nonce_matched = memcmp(st->pcp_nonce, pkt + 24u, 12u) == 0;
            uint8_t resp[60];
            memset(resp, 0, sizeof resp);
            resp[0] = 2u;
            resp[1] = 0x81u;
            resp[3] = 0u; /* SUCCESS */
            put32be(resp + 4u, st->return_zero_lease ? 0u : life);
            memcpy(resp + 24u, pkt + 24u, 12u);
            resp[36] = 17u;
            put16be(resp + 40u, iport);
            put16be(resp + 42u, granted);
            (void)sendto(st->sock, (const char *)resp, (int)sizeof resp, 0,
                (const struct sockaddr *)&from, from_len);
        } else if (!st->mode_pcp && n >= 60 && pkt[0] == 2u) {
            /* NAT-PMP-only router answers PCP v2 with NAT-PMP unsupported-version (rc=1). */
            uint8_t resp[8];
            memset(resp, 0, sizeof resp);
            resp[0] = 0u;
            resp[1] = 0x81u;
            put16be(resp + 2u, 1u);
            (void)sendto(st->sock, (const char *)resp, (int)sizeof resp, 0,
                (const struct sockaddr *)&from, from_len);
        } else if (!st->mode_pcp && n == 12 && pkt[0] == 0u && pkt[1] == 1u) {
            const uint16_t iport = get16be(pkt + 4u);
            const uint16_t eport = get16be(pkt + 6u);
            const uint32_t life = get32be(pkt + 8u);
            uint8_t resp[16];
            memset(resp, 0, sizeof resp);
            resp[0] = 0u;
            resp[1] = 129u;
            put16be(resp + 2u, 0u);
            put16be(resp + 8u, iport);
            put16be(resp + 10u, stub_grant_port(st, life, iport, eport));
            put32be(resp + 12u, life);
            (void)sendto(st->sock, (const char *)resp, (int)sizeof resp, 0,
                (const struct sockaddr *)&from, from_len);
        }
    }
    return 0;
}

typedef struct UpnpStub {
    SOCKET ssdp_sock;
    SOCKET http_sock;
    SOCKET redirect_sock; /* 127.0.0.2 listener (valid only when cross_host_control is true) */
    uint16_t http_port;
    uint16_t redirect_port;
    bool require_permanent_725;
    bool reject_501;
    bool trailing_space_location;
    bool multi_service_fallback;
    bool existing_user_rule;
    const char *existing_enabled;   /* NULL: "1", "": omit <NewEnabled>, else literal value */
    bool stall_existing_check;
    bool cross_host_control;
    bool keep_alive_response;
    int renew_error;                /* answer every AddPortMapping after the first with this error */
    bool malformed_add_status;      /* answer AddPortMapping with "HTTP/1.1 200x OK" */
    bool non_soap_add_body;         /* answer AddPortMapping 200 OK with HTML instead of SOAP */
    bool reassign_after_map;        /* report another client on GetSpecificPortMappingEntry after Add */
    const char *desc_chunk_prefix;  /* send the description chunked, with this before the chunk size */
    uint16_t existing_port;
    bool mapped_active;
    uint16_t mapped_port;
    TestStopFlag stop;
    int add_calls;
    int redirect_hits;
    bool saw_zero_lease;
    bool saw_delete;
    bool saw_ppp_add;
    bool saw_existing_check;
} UpnpStub;

static int format_http(char *out, size_t cap, const char *status, const char *conn, const char *body)
{
    return snprintf(out, cap, "HTTP/1.1 %s\r\nContent-Length: %u\r\nConnection: %s\r\n\r\n%s",
        status, (unsigned)strlen(body), conn, body);
}

static int format_soap_fault(char *out, size_t cap, const char *conn, int code, const char *description)
{
    char body[512];
    snprintf(body, sizeof body,
        "<s:Envelope><s:Body><s:Fault><detail><UPnPError>"
        "<errorCode>%d</errorCode><errorDescription>%s</errorDescription>"
        "</UPnPError></detail></s:Fault></s:Body></s:Envelope>", code, description);
    return format_http(out, cap, "500 Internal Server Error", conn, body);
}

#ifdef _WIN32
static DWORD WINAPI upnp_stub_thread(void *arg)
#else
static void *upnp_stub_thread(void *arg)
#endif
{
    UpnpStub *st = (UpnpStub *)arg;
    char buf[4096];
    while (!stop_get(&st->stop)) {
        if (wait_readable(st->ssdp_sock, 15u)) {
            struct sockaddr_in from;
            PortmapSockLen flen = sizeof from;
            const int n = (int)recvfrom(st->ssdp_sock, buf, (int)sizeof buf - 1, 0,
                (struct sockaddr *)&from, &flen);
            if (n > 0) {
                char reply[512];
                const int rlen = snprintf(reply, sizeof reply,
                    "HTTP/1.1 200 OK\r\n"
                    "CACHE-CONTROL: max-age=120\r\n"
                    "ST: urn:schemas-upnp-org:service:WANIPConnection:1\r\n"
                    "LOCATION: http://127.0.0.1:%u/rootDesc.xml%s\r\n\r\n",
                    (unsigned)st->http_port, st->trailing_space_location ? "   " : "");
                (void)sendto(st->ssdp_sock, reply, rlen, 0, (const struct sockaddr *)&from, flen);
            }
        }
        if (st->cross_host_control && st->redirect_sock != INVALID_SOCKET &&
            wait_readable(st->redirect_sock, 5u)) {
            const SOCKET rcli = accept(st->redirect_sock, NULL, NULL);
            if (rcli != INVALID_SOCKET) {
                ++st->redirect_hits;
                const char *ok = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nOK";
                (void)send(rcli, ok, (int)strlen(ok), 0);
                closesocket(rcli);
            }
        }
        if (wait_readable(st->http_sock, 15u)) {
            const SOCKET cli = accept(st->http_sock, NULL, NULL);
            if (cli == INVALID_SOCKET) continue;
            const int n = recv_http_request(cli, buf, sizeof buf);
            if (n > 0) {
                char resp[2048];
                int rlen = 0;
                const char *conn = st->keep_alive_response ? "keep-alive" : "close";
                if (strncmp(buf, "GET /rootDesc.xml", 17u) == 0) {
                    char xml_buf[768];
                    const char *xml = NULL;
                    if (st->cross_host_control) {
                        snprintf(xml_buf, sizeof xml_buf,
                            "<?xml version=\"1.0\"?><root><device><serviceList>"
                            "<service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType>"
                            "<controlURL>http://127.0.0.2:%u/ctl/IPConn</controlURL></service>"
                            "</serviceList></device></root>",
                            (unsigned)st->redirect_port);
                        xml = xml_buf;
                    } else if (st->multi_service_fallback) {
                        xml = "<?xml version=\"1.0\"?><root><device><serviceList>"
                              "<d:service><d:serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</d:serviceType>"
                              "<d:controlURL>/ctl/IPConn</d:controlURL></d:service>"
                              "<d:service><d:serviceType>urn:schemas-upnp-org:service:WANPPPConnection:1</d:serviceType>"
                              "<d:controlURL>/ctl/PPPConn?a=1&amp;b=2</d:controlURL></d:service>"
                              "</serviceList></device></root>";
                    } else {
                        xml = "<?xml version=\"1.0\"?><root><device><serviceList>"
                              "<service><serviceType>urn:schemas-upnp-org:service:WANCommonInterfaceConfig:1</serviceType>"
                              "<controlURL>/ctl/CmnIfCfg</controlURL></service>"
                              "<service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType>"
                              "<controlURL>/ctl/IPConn</controlURL></service>"
                              "</serviceList></device></root>";
                    }
                    if (st->desc_chunk_prefix != NULL) {
                        rlen = snprintf(resp, sizeof resp,
                            "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                            "5\r\n%.5s\r\n%s%X;ext=1\r\n%s\r\n0\r\n\r\n",
                            xml, st->desc_chunk_prefix, (unsigned)strlen(xml + 5), xml + 5);
                    } else {
                        rlen = format_http(resp, sizeof resp, "200 OK", conn, xml);
                    }
                } else if (strstr(buf, "GetSpecificPortMappingEntry") != NULL) {
                    st->saw_existing_check = true;
                    if (st->stall_existing_check) {
                        /* Hold connection open past client timeout without replying (fail-closed check). */
                        for (unsigned w = 0u; w < 80u && !stop_get(&st->stop); ++w) {
                            if (wait_readable(cli, 10u)) {
                                char drain[16];
                                if (recv(cli, drain, (int)sizeof drain, 0) <= 0) break;
                            }
                        }
                    } else if (st->existing_user_rule) {
                        char body[512], enabled_tag[64];
                        if (st->existing_enabled != NULL && st->existing_enabled[0] == '\0') {
                            enabled_tag[0] = '\0';
                        } else {
                            snprintf(enabled_tag, sizeof enabled_tag, "<NewEnabled>%s</NewEnabled>",
                                st->existing_enabled != NULL ? st->existing_enabled : "1");
                        }
                        snprintf(body, sizeof body,
                            "<s:Envelope><s:Body><u:GetSpecificPortMappingEntryResponse>"
                            "<NewInternalPort>%u</NewInternalPort>"
                            "<NewInternalClient>127.0.0.1</NewInternalClient>"
                            "%s"
                            "<NewPortMappingDescription>Manual Forward</NewPortMappingDescription>"
                            "</u:GetSpecificPortMappingEntryResponse></s:Body></s:Envelope>",
                            (unsigned)st->existing_port, enabled_tag);
                        rlen = format_http(resp, sizeof resp, "200 OK", conn, body);
                    } else if (st->mapped_active) {
                        char body[512];
                        snprintf(body, sizeof body,
                            "<s:Envelope><s:Body><u:GetSpecificPortMappingEntryResponse>"
                            "<NewInternalPort>%u</NewInternalPort>"
                            "<NewInternalClient>%s</NewInternalClient>"
                            "<NewEnabled>1</NewEnabled>"
                            "</u:GetSpecificPortMappingEntryResponse></s:Body></s:Envelope>",
                            (unsigned)st->mapped_port,
                            st->reassign_after_map ? "192.0.2.9" : "127.0.0.1");
                        rlen = format_http(resp, sizeof resp, "200 OK", conn, body);
                    } else {
                        rlen = format_soap_fault(resp, sizeof resp, conn, 714, "NoSuchEntryInArray");
                    }
                } else if (strstr(buf, "AddPortMapping") != NULL) {
                    ++st->add_calls;
                    const bool is_ppp = strncmp(buf, "POST /ctl/PPPConn?a=1&b=2 ", 26u) == 0;
                    const bool is_zero_lease = strstr(buf, "<NewLeaseDuration>0</NewLeaseDuration>") != NULL;
                    const char *iport_tag = strstr(buf, "<NewInternalPort>");
                    const uint16_t req_port = iport_tag != NULL ? (uint16_t)strtoul(iport_tag + 17, NULL, 10) : 0u;
                    if (is_zero_lease) st->saw_zero_lease = true;
                    if (st->reject_501 || (st->multi_service_fallback && !is_ppp)) {
                        rlen = format_soap_fault(resp, sizeof resp, conn, 501, "203.0.113.7 Action Failed");
                    } else if (st->require_permanent_725 && !is_zero_lease) {
                        rlen = format_soap_fault(resp, sizeof resp, conn, 725, "OnlyPermanentLeasesSupported");
                    } else if (st->renew_error != 0 && st->add_calls > 1) {
                        rlen = format_soap_fault(resp, sizeof resp, conn, st->renew_error, "Renewal refused");
                    } else {
                        if (is_ppp) st->saw_ppp_add = true;
                        st->mapped_active = true;
                        st->mapped_port = req_port;
                        const char *ok = st->non_soap_add_body
                            ? "<html><body>OK</body></html>"
                            : "<s:Envelope><s:Body><u:AddPortMappingResponse/></s:Body></s:Envelope>";
                        rlen = format_http(resp, sizeof resp, st->malformed_add_status ? "200x OK" : "200 OK", conn, ok);
                    }
                } else if (strstr(buf, "DeletePortMapping") != NULL) {
                    st->saw_delete = true;
                    st->mapped_active = false;
                    const char *ok = "<s:Envelope><s:Body><u:DeletePortMappingResponse/></s:Body></s:Envelope>";
                    rlen = format_http(resp, sizeof resp, "200 OK", conn, ok);
                }
                if (rlen > 0) (void)send(cli, resp, rlen, 0);
                /* Hold keep-alive open well past client timeout (500 ms); exits
                   immediately when client finishes Content-Length and closes. */
                if (st->keep_alive_response) {
                    for (unsigned w = 0u; w < 120u && !stop_get(&st->stop); ++w) {
                        if (wait_readable(cli, 10u)) {
                            char drain[16];
                            if (recv(cli, drain, (int)sizeof drain, 0) <= 0) break;
                        }
                    }
                }
            }
            closesocket(cli);
        }
    }
    return 0;
}

/* --- Case runners: start the stub and the mapper, wait for want, then stop both.
   Returns the status seen before the stop. --- */

static RecompLivePortmapStatus run_case(const char *name, const RecompLivePortmapTestConfig *cfg, uint16_t udp_port,
    RecompLivePortmapState want, TestThreadFn stub_fn, void *stub, TestStopFlag *stub_stop)
{
    TestThread th;
    start_thread(stub_fn, stub, &th);
    recomp_live_portmap_set_test_config(cfg);
    recomp_live_portmap_start(htonl(INADDR_LOOPBACK), udp_port, htonl(INADDR_LOOPBACK));
    RecompLivePortmapStatus st;
    const bool settled = wait_for_state(&st, want, 3000u);
    recomp_live_portmap_stop();
    stop_set(stub_stop);
    join_thread(th);
    char label[96];
    snprintf(label, sizeof label, "%s settles", name);
    check(label, settled);
    return st;
}

static RecompLivePortmapStatus run_udp_gateway_case(const char *name, UdpGatewayStub *stub, uint16_t udp_port,
    unsigned timeout_ms, uint32_t lease_s, RecompLivePortmapState want)
{
    RecompLivePortmapTestConfig cfg = {.enabled = true, .allow_loopback = true,
        .gateway_ipv4 = htonl(INADDR_LOOPBACK), .timeout_ms = timeout_ms, .lease_seconds = lease_s};
    stub->sock = bind_udp_loopback(&cfg.pcp_port);
    check("UDP gateway stub bound", stub->sock != INVALID_SOCKET);
    const RecompLivePortmapStatus st =
        run_case(name, &cfg, udp_port, want, udp_gateway_thread, stub, &stub->stop);
    closesocket(stub->sock);
    return st;
}

static RecompLivePortmapStatus run_upnp_case(const char *name, UpnpStub *stub, uint16_t udp_port,
    unsigned timeout_ms, uint32_t lease_s, RecompLivePortmapState want)
{
    RecompLivePortmapTestConfig cfg = {.enabled = true, .allow_loopback = true,
        .ssdp_ipv4 = htonl(INADDR_LOOPBACK), .timeout_ms = timeout_ms, .lease_seconds = lease_s};
    stub->ssdp_sock = bind_udp_loopback(&cfg.ssdp_port);
    stub->http_sock = bind_tcp_loopback(&stub->http_port);
    check("UPnP stub bound", stub->ssdp_sock != INVALID_SOCKET && stub->http_sock != INVALID_SOCKET);
    const RecompLivePortmapStatus st =
        run_case(name, &cfg, udp_port, want, upnp_stub_thread, stub, &stub->stop);
    closesocket(stub->ssdp_sock);
    closesocket(stub->http_sock);
    return st;
}

int main(void)
{
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
#endif

    /* --- 1. SSRF URL guard --- */
    {
        uint32_t ip = 0u;
        uint16_t port = 0u;
        char path[256];
        check("RFC 1918 192.168 URL allowed",
            recomp_live_portmap_url_allowed("http://192.168.1.1:5000/rootDesc.xml", false, &ip, &port, path, sizeof path) &&
            port == 5000u && strcmp(path, "/rootDesc.xml") == 0);
        check("RFC 1918 10/8 default port allowed",
            recomp_live_portmap_url_allowed("http://10.0.0.1/igd.xml", false, &ip, &port, path, sizeof path) &&
            port == 80u && strcmp(path, "/igd.xml") == 0);
        check("RFC 6598 CGNAT LAN URL allowed",
            recomp_live_portmap_url_allowed("http://100.64.0.1:49152/desc", false, &ip, &port, path, sizeof path));
        check("link-local metadata IP rejected (SSRF)",
            !recomp_live_portmap_url_allowed("http://169.254.169.254/latest/meta-data/", false, NULL, NULL, NULL, 0u));
        check("public IP rejected (SSRF)",
            !recomp_live_portmap_url_allowed("http://8.8.8.8:80/desc.xml", false, NULL, NULL, NULL, 0u));
        check("hostname rejected (SSRF)",
            !recomp_live_portmap_url_allowed("http://router.local/desc.xml", false, NULL, NULL, NULL, 0u));
        check("https rejected",
            !recomp_live_portmap_url_allowed("https://192.168.1.1/desc.xml", false, NULL, NULL, NULL, 0u));
        check("userinfo @ rejected",
            !recomp_live_portmap_url_allowed("http://192.168.1.1@8.8.8.8/desc.xml", false, NULL, NULL, NULL, 0u));
        check("loopback rejected in production mode",
            !recomp_live_portmap_url_allowed("http://127.0.0.1:5000/desc.xml", false, NULL, NULL, NULL, 0u));
        check("loopback allowed in test mode",
            recomp_live_portmap_url_allowed("http://127.0.0.1:5000/desc.xml", true, &ip, &port, path, sizeof path) &&
            port == 5000u);
    }

    /* --- 2. UPnP IGD XML parser --- */
    {
        const char *xml =
            "<root><URLBase/><URLBase>http://192.168.1.1:49152/</URLBase><device><serviceList>"
            "<!-- <service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType>"
            "<controlURL>/bad</controlURL></service> -->"
            "<service/><service><serviceType>urn:schemas-upnp-org:service:Layer3Forwarding:1</serviceType>"
            "<controlURL>/ctl/L3F</controlURL></service>"
            "<d:service><d:serviceType>urn:schemas-upnp-org:service:WANPPPConnection:1</d:serviceType>"
            "<d:controlURL>ctl/PPPConn</d:controlURL></d:service>"
            "</serviceList></device></root>";
        PortmapIgdService svc;
        char ubase[256];
        check("skips comments and empty elements and finds namespaced WANPPPConnection:1 and URLBase",
            portmap_upnp_find_igd_services(xml, &svc, 1u, ubase, sizeof ubase) == 1u &&
            strcmp(svc.service_type, "urn:schemas-upnp-org:service:WANPPPConnection:1") == 0 &&
            strcmp(svc.control_url, "ctl/PPPConn") == 0 &&
            strcmp(ubase, "http://192.168.1.1:49152/") == 0);
        check("rejects XML without IGD service",
            portmap_upnp_find_igd_services(
                "<root><service><serviceType>urn:other:1</serviceType><controlURL>/x</controlURL></service></root>",
                &svc, 1u, ubase, sizeof ubase) == 0u);
    }

    const RecompLivePortmapState mapped = RECOMP_LIVE_PORTMAP_MAPPED, failed = RECOMP_LIVE_PORTMAP_FAILED;

    /* --- 3. PCP (RFC 6887) map and unmap --- */
    {
        UdpGatewayStub stub = {.mode_pcp = true};
        const RecompLivePortmapStatus st = run_udp_gateway_case("PCP", &stub, 47711u, 500u, 600u, mapped);
        check("PCP mapped expected port and lease",
            st.state == mapped && st.proto == RECOMP_LIVE_PORTMAP_PCP &&
            st.internal_port == 47711u && st.external_port == 47711u && st.lease_seconds == 600u);
        check("PCP stub saw map and matching-nonce unmap",
            stub.map_calls != 0u && stub.saw_unmap && stub.unmap_nonce_matched);
    }

    /* --- 3b. PCP zero-lifetime create response is rejected (RFC 6887 §11.2.1) --- */
    {
        UdpGatewayStub stub = {.mode_pcp = true, .return_zero_lease = true};
        const RecompLivePortmapStatus st = run_udp_gateway_case("PCP zero-lease", &stub, 47719u, 250u, 600u, mapped);
        check("PCP zero-lease create is not treated as mapped", st.state == failed);
        check("PCP zero-lease stub received create request", stub.map_calls != 0u);
    }

    /* --- 3c. PCP grant of another external port is unmapped, not kept --- */
    {
        UdpGatewayStub stub = {.mode_pcp = true, .wrong_port_from = 1u};
        const RecompLivePortmapStatus st = run_udp_gateway_case("PCP wrong port", &stub, 47720u, 250u, 600u, mapped);
        check("PCP mapping on another external port is not used", st.state == failed);
        check("PCP mapping on another external port is unmapped",
            stub.map_calls == 1u && stub.saw_unmap && stub.unmap_nonce_matched);
    }

    /* --- 4. PCP unsupported -> NAT-PMP (RFC 6886) fallback --- */
    {
        UdpGatewayStub stub = {.mode_pcp = false};
        const RecompLivePortmapStatus st = run_udp_gateway_case("NAT-PMP", &stub, 47712u, 500u, 900u, mapped);
        check("NAT-PMP mapped expected port and lease",
            st.state == mapped && st.proto == RECOMP_LIVE_PORTMAP_NATPMP &&
            st.internal_port == 47712u && st.external_port == 47712u && st.lease_seconds == 900u);
        check("NAT-PMP stub saw map and unmap", stub.map_calls != 0u && stub.saw_unmap);
    }

    /* --- 4b. NAT-PMP renewal that moves the external port is unmapped and given up --- */
    {
        UdpGatewayStub stub = {.wrong_port_from = 2u};
        const RecompLivePortmapStatus st = run_udp_gateway_case("NAT-PMP moved port", &stub, 47721u, 500u, 1u, failed);
        check("NAT-PMP renewal on another external port fails the mapping",
            st.state == failed && st.proto == RECOMP_LIVE_PORTMAP_NATPMP);
        check("NAT-PMP renewal on another external port is unmapped", stub.map_calls == 2u && stub.saw_unmap);
    }

    /* --- 5. UPnP IGD: trailing spaces in LOCATION + 725 permanent retry + DeletePortMapping --- */
    {
        UpnpStub stub = {.require_permanent_725 = true, .trailing_space_location = true};
        const RecompLivePortmapStatus st = run_upnp_case("UPnP 725 retry", &stub, 47713u, 500u, 3600u, mapped);
        check("UPnP mapped with permanent lease after 725",
            st.state == mapped && st.proto == RECOMP_LIVE_PORTMAP_UPNP &&
            st.external_port == 47713u && st.lease_seconds == 0u);
        check("UPnP retried with zero lease and deleted on stop",
            stub.add_calls == 2 && stub.saw_zero_lease && stub.saw_delete);
    }

    /* --- 6. UPnP IGD: multi-service fallback (IPConn 501 -> PPPConn ok) + keep-alive + &amp; --- */
    {
        UpnpStub stub = {.multi_service_fallback = true, .keep_alive_response = true};
        const RecompLivePortmapStatus st =
            run_upnp_case("UPnP multi-service fallback", &stub, 47715u, 500u, 0u, mapped);
        check("UPnP mapped via second WANPPPConnection service",
            st.state == mapped && st.proto == RECOMP_LIVE_PORTMAP_UPNP);
        check("UPnP tried both services and decoded &amp; in controlURL",
            stub.add_calls == 2 && stub.saw_ppp_add && stub.saw_delete);
    }

    /* --- 7. UPnP IGD: pre-existing manual rule is preserved (incl. legacy yes/no); missing NewEnabled fails closed --- */
    {
        UpnpStub stub = {.existing_user_rule = true, .existing_port = 47716u};
        const RecompLivePortmapStatus st = run_upnp_case("UPnP existing rule", &stub, 47716u, 500u, 0u, mapped);
        check("UPnP treats pre-existing user rule as mapped",
            st.state == mapped && st.proto == RECOMP_LIVE_PORTMAP_UPNP);
        check("UPnP neither overwrote nor deleted pre-existing user rule",
            stub.add_calls == 0 && !stub.saw_delete);

        UpnpStub yes_rule = {.existing_user_rule = true, .existing_enabled = "Yes", .existing_port = 47731u};
        const RecompLivePortmapStatus st_yes =
            run_upnp_case("UPnP NewEnabled=Yes", &yes_rule, 47731u, 500u, 0u, mapped);
        check("UPnP accepts legacy NewEnabled=Yes",
            st_yes.state == mapped && st_yes.proto == RECOMP_LIVE_PORTMAP_UPNP &&
            yes_rule.add_calls == 0 && !yes_rule.saw_delete);

        UpnpStub no_rule = {.existing_user_rule = true, .existing_enabled = "No", .existing_port = 47732u};
        const RecompLivePortmapStatus st_no =
            run_upnp_case("UPnP NewEnabled=No", &no_rule, 47732u, 500u, 0u, mapped);
        check("UPnP treats legacy NewEnabled=No as conflict",
            st_no.state == failed && st_no.upnp_error == PORTMAP_UPNP_CONFLICT &&
            no_rule.add_calls == 0 && !no_rule.saw_delete);

        UpnpStub no_enabled = {.existing_user_rule = true, .existing_enabled = "", .existing_port = 47727u};
        const RecompLivePortmapStatus st2 =
            run_upnp_case("UPnP missing NewEnabled", &no_enabled, 47727u, 500u, 0u, mapped);
        check("UPnP missing NewEnabled fails closed",
            st2.state == failed && no_enabled.add_calls == 0 && !no_enabled.saw_delete);
    }

    /* --- 7b. UPnP IGD: timed-out ownership check fails closed (no Add or Delete) --- */
    {
        UpnpStub stub = {.stall_existing_check = true};
        const RecompLivePortmapStatus st =
            run_upnp_case("UPnP stalled ownership check", &stub, 47718u, 250u, 0u, mapped);
        check("UPnP stalled ownership check fails closed", st.state == failed);
        check("UPnP queried ownership and sent neither Add nor Delete on timeout",
            stub.saw_existing_check && stub.add_calls == 0 && !stub.saw_delete);
    }

    /* --- 7c. UPnP IGD: 718 on renewal gives the mapping up without deleting it --- */
    {
        UpnpStub stub = {.renew_error = 718};
        const RecompLivePortmapStatus st = run_upnp_case("UPnP 718 renewal", &stub, 47722u, 500u, 1u, failed);
        check("UPnP 718 on renewal reports failure and errorCode",
            st.state == failed && st.proto == RECOMP_LIVE_PORTMAP_UPNP && st.upnp_error == 718);
        check("UPnP 718 on renewal never deletes the other client's entry",
            stub.add_calls == 2 && !stub.saw_delete);
    }

    /* --- 7d. Refused renewals (at 500 and 750 ms) do not turn into a burst before the lease ends --- */
    {
        UpnpStub stub = {.renew_error = 501};
        const RecompLivePortmapStatus st = run_upnp_case("UPnP refused renewal", &stub, 47726u, 500u, 1u, failed);
        check("UPnP refused renewal expires without a retry burst",
            st.state == failed && stub.add_calls >= 2 && stub.add_calls <= 4 && !stub.saw_delete);
    }

    /* --- 7e. Reassigned entry is neither overwritten on renewal nor deleted on stop --- */
    {
        UpnpStub on_stop = {.reassign_after_map = true};
        const RecompLivePortmapStatus st1 =
            run_upnp_case("UPnP reassigned before stop", &on_stop, 47728u, 500u, 3600u, mapped);
        check("UPnP teardown skips DeletePortMapping when entry was reassigned",
            st1.state == mapped && on_stop.add_calls == 1 && !on_stop.saw_delete);

        UpnpStub on_renew = {.reassign_after_map = true};
        const RecompLivePortmapStatus st2 =
            run_upnp_case("UPnP reassigned before renewal", &on_renew, 47729u, 500u, 1u, failed);
        check("UPnP renewal detects reassignment without overwriting or deleting",
            st2.state == failed && st2.upnp_error == PORTMAP_UPNP_CONFLICT &&
            on_renew.add_calls == 1 && !on_renew.saw_delete);
    }

    /* --- 8. UPnP IGD: cross-host controlURL redirect to an active 127.0.0.2 listener is blocked --- */
    {
        uint16_t redirect_port = 0u;
        UpnpStub stub = {.cross_host_control = true};
        stub.redirect_sock = bind_tcp_loopback_ip(htonl(0x7f000002u), &redirect_port);
        stub.redirect_port = redirect_port != 0u ? redirect_port : 80u;
#ifndef __APPLE__
        check("127.0.0.2 cross-host listener bound", stub.redirect_sock != INVALID_SOCKET);
#endif
        const RecompLivePortmapStatus st = run_upnp_case("UPnP cross-host redirect", &stub, 47717u, 500u, 0u, mapped);
        if (stub.redirect_sock != INVALID_SOCKET) closesocket(stub.redirect_sock);
        check("UPnP cross-host controlURL is rejected", st.state == failed);
        check("no HTTP request reached active 127.0.0.2 target",
            stub.add_calls == 0 && stub.redirect_hits == 0);
    }

    /* --- 9. UPnP IGD SOAP 501 Action Failed reported cleanly --- */
    {
        UpnpStub stub = {.reject_501 = true};
        const RecompLivePortmapStatus st = run_upnp_case("UPnP 501", &stub, 47714u, 500u, 0u, mapped);
        check("UPnP 501 reports failure and errorCode", st.state == failed && st.upnp_error == 501);
    }

    /* --- 10. HTTP: malformed status line or non-SOAP 200 body fails Add and cleans up --- */
    {
        UpnpStub stub = {.malformed_add_status = true};
        const RecompLivePortmapStatus st = run_upnp_case("HTTP 200x", &stub, 47723u, 500u, 0u, mapped);
        check("HTTP 200x is not treated as 200", st.state == failed && stub.add_calls == 1 && stub.saw_delete);

        UpnpStub html = {.non_soap_add_body = true};
        const RecompLivePortmapStatus st2 = run_upnp_case("UPnP non-SOAP 200", &html, 47730u, 500u, 0u, mapped);
        check("non-SOAP HTTP 200 body is not treated as AddPortMapping success",
            st2.state == failed && html.add_calls == 1 && html.saw_delete);

        UpnpStub html_reassigned = {.non_soap_add_body = true, .reassign_after_map = true};
        const RecompLivePortmapStatus st3 =
            run_upnp_case("UPnP non-SOAP 200 reassigned", &html_reassigned, 47733u, 500u, 0u, mapped);
        check("ambiguous Add cleanup rechecks ownership and preserves another client's rule",
            st3.state == failed && html_reassigned.add_calls == 1 && !html_reassigned.saw_delete);
    }

    /* --- 11. HTTP: chunked description is joined; a 0x-prefixed chunk size is rejected --- */
    {
        UpnpStub good = {.desc_chunk_prefix = ""}, bad = {.desc_chunk_prefix = "0x"};
        check("chunked description maps",
            run_upnp_case("HTTP chunked", &good, 47724u, 500u, 0u, mapped).state == mapped);
        check("0x chunk size is rejected",
            run_upnp_case("HTTP 0x chunk", &bad, 47725u, 500u, 0u, mapped).state == failed && bad.add_calls == 0);
    }

    recomp_live_portmap_set_test_config(NULL);
#ifdef _WIN32
    WSACleanup();
#endif
    if (failures != 0) return 1;
    puts("PASS live_portmap_test: PCP, NAT-PMP, UPnP IGD and SSRF checks");
    return 0;
}
