/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_LIVE_PORTMAP_INTERNAL_H
#define DOA2U_RECOMP_LIVE_PORTMAP_INTERNAL_H

/* Narrow internal seam between live_portmap.c (lifecycle, worker, PCP and
   NAT-PMP), live_portmap_net.c (sockets, gateway lookup), live_portmap_upnp.c
   (UPnP IGD) and live_portmap_test.c. Include it before any system header: it
   sets _POSIX_C_SOURCE and orders winsock2.h before windows.h. */
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef int PortmapSockLen;
#else
#if !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int SOCKET;
typedef socklen_t PortmapSockLen;
#define INVALID_SOCKET (-1)
#define closesocket close
#endif

#include "live_portmap.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    PORTMAP_PCP_PORT = 5351u,
    PORTMAP_SSDP_PORT = 1900u,
    PORTMAP_DEFAULT_LEASE_S = 3600u,
    PORTMAP_PCP_RENEW_FLOOR_MS = 4000u,
    PORTMAP_RENEW_FLOOR_MS = 250u,
    PORTMAP_PCP_TIMEOUT_MS = 500u,
    PORTMAP_NATPMP_TIMEOUT_MS = 500u,
    PORTMAP_SSDP_TIMEOUT_MS = 1200u,
    PORTMAP_SSDP_GRACE_MS = 200u,
    PORTMAP_HTTP_TIMEOUT_MS = 2000u,
    PORTMAP_UNMAP_TIMEOUT_MS = 400u,
    PORTMAP_POLL_SLICE_MS = 100u,
    PORTMAP_MAX_LOCATIONS = 8u,
    PORTMAP_MAX_SERVICES = 8u,
    PORTMAP_MAX_HTTP_BYTES = 65536u,
    PORTMAP_URL_BYTES = 512u,
    PORTMAP_SERVICE_BYTES = 128u,
};

typedef enum RecompLivePortmapProto {
    RECOMP_LIVE_PORTMAP_NONE = 0,
    RECOMP_LIVE_PORTMAP_PCP = 1,
    RECOMP_LIVE_PORTMAP_NATPMP = 2,
    RECOMP_LIVE_PORTMAP_UPNP = 3,
} RecompLivePortmapProto;

typedef enum RecompLivePortmapState {
    RECOMP_LIVE_PORTMAP_IDLE = 0,
    RECOMP_LIVE_PORTMAP_PROBING = 1,
    RECOMP_LIVE_PORTMAP_MAPPED = 2,
    RECOMP_LIVE_PORTMAP_FAILED = 3,
} RecompLivePortmapState;

typedef struct RecompLivePortmapStatus {
    RecompLivePortmapState state;
    RecompLivePortmapProto proto;
    uint16_t internal_port; /* host byte order */
    uint16_t external_port; /* host byte order */
    uint32_t lease_seconds; /* 0 for permanent UPnP lease */
    int upnp_error;         /* UPnP SOAP errorCode when failed, else 0 */
} RecompLivePortmapStatus;

/* Overrides gateway/SSDP destinations with loopback servers so unit tests
   exercise PCP, NAT-PMP, and UPnP IGD without touching the LAN. */
typedef struct RecompLivePortmapTestConfig {
    bool enabled;
    bool allow_loopback;       /* allow 127.0.0.1 in gateway & UPnP LOCATION SSRF checks */
    uint32_t gateway_ipv4;     /* network order, 0 to skip PCP/NAT-PMP */
    uint16_t pcp_port;         /* host order, 0 to skip PCP/NAT-PMP */
    uint32_t ssdp_ipv4;        /* network order, 0 to skip UPnP */
    uint16_t ssdp_port;        /* host order, 0 to skip UPnP */
    unsigned timeout_ms;       /* per-protocol timeout; 0 uses default */
    uint32_t lease_seconds;    /* requested lease; 0 uses default */
} RecompLivePortmapTestConfig;

/* One IGD service as the device description lists it (controlURL unresolved). */
typedef struct PortmapIgdService {
    char service_type[PORTMAP_SERVICE_BYTES];
    char control_url[PORTMAP_URL_BYTES];
} PortmapIgdService;

/* A SOAP endpoint whose host passed the SSRF and responder-IP checks. */
typedef struct PortmapUpnpService {
    uint32_t host_ipv4; /* network byte order */
    uint16_t port;      /* host byte order */
    char path[PORTMAP_URL_BYTES];
    char service_type[PORTMAP_SERVICE_BYTES];
} PortmapUpnpService;

/* live_portmap.c */
void recomp_live_portmap_status(RecompLivePortmapStatus *out); /* thread-safe snapshot */
void recomp_live_portmap_set_test_config(const RecompLivePortmapTestConfig *config); /* NULL restores production */
bool portmap_stopping(void);

/* live_portmap_net.c */
bool portmap_is_allowed_ipv4(uint32_t ipv4_net, bool allow_loopback);
void portmap_format_ipv4(uint32_t ipv4_net, char out[16]);
bool portmap_set_nonblocking(SOCKET sock);
int portmap_wait_socket(SOCKET sock, bool write_dir, uint64_t deadline_ms, bool ignore_stop);
bool portmap_socket_retry(bool udp);
struct sockaddr_in portmap_sockaddr(uint32_t ipv4_net, uint16_t port_host);
SOCKET portmap_udp_open(uint32_t bind_ipv4, bool multicast);
SOCKET portmap_tcp_send(uint32_t host_ipv4, uint16_t port_host, const char *data, size_t len,
    uint64_t deadline_ms, bool ignore_stop);
bool portmap_find_gateway_ipv4(uint32_t local_ipv4, uint32_t dest_ipv4, uint32_t *gateway_out);
int portmap_udp_exchange(uint32_t local_ipv4, uint32_t gateway_ipv4, uint16_t port_host, bool allow_loopback,
    const uint8_t *req, size_t req_len, uint8_t *resp, size_t resp_cap, unsigned timeout_ms, unsigned max_attempts,
    bool ignore_stop, bool *sent_out);

/* live_portmap_upnp.c */
enum {
    PORTMAP_UPNP_OK = 0,
    PORTMAP_UPNP_NO_SUCH_ENTRY = 714,
    PORTMAP_UPNP_CONFLICT = 718,
    PORTMAP_UPNP_ONLY_PERMANENT_LEASES = 725,
};

bool recomp_live_portmap_url_allowed(const char *url, bool allow_loopback, uint32_t *host_ipv4,
    uint16_t *port, char *path, size_t path_cap);
unsigned portmap_upnp_find_igd_services(const char *xml, PortmapIgdService *out, unsigned max_out,
    char *url_base, size_t base_cap);
bool portmap_upnp_discover_and_map(uint32_t local_ipv4, uint16_t internal_port, uint32_t lease_s,
    uint32_t ssdp_ipv4, uint16_t ssdp_port, bool allow_loopback, unsigned ssdp_timeout_ms,
    unsigned http_timeout_ms, unsigned unmap_timeout_ms, PortmapUpnpService *svc_out, uint32_t *lease_out,
    bool *owned_out, uint64_t *lease_start_ms, int *soap_err);
int portmap_upnp_check_existing(const PortmapUpnpService *svc, uint32_t local_ipv4, uint16_t udp_port,
    unsigned timeout_ms, bool ignore_stop);
bool portmap_upnp_soap_add(const PortmapUpnpService *svc, uint32_t local_ipv4, uint16_t internal_port,
    uint16_t external_port, uint32_t lease_s, unsigned timeout_ms, int *soap_err, bool *sent_unknown);
void portmap_upnp_soap_delete(const PortmapUpnpService *svc, uint16_t external_port, unsigned timeout_ms);

#endif
