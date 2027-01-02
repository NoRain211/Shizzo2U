/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Sockets, the LAN address allowlist and the default-gateway lookup for the
   router port mapper (live_portmap_internal.h). */
#include "live_portmap_internal.h"

#ifdef _WIN32
#include <iphlpapi.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <poll.h>
#ifdef __APPLE__
#include <net/if.h>
#include <net/route.h>
#include <sys/sysctl.h>
#endif
#endif

#include "host_time.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* True for private LAN IPv4 (RFC 1918 and RFC 6598 CGNAT), or loopback only
   when explicitly allowed by a unit test. Excludes link-local 169.254/16
   (cloud metadata) and all public addresses. */
bool portmap_is_allowed_ipv4(uint32_t ipv4_net, bool allow_loopback)
{
    uint8_t b[4];
    memcpy(b, &ipv4_net, 4u);
    if (b[0] == 10u) return true;
    if (b[0] == 172u && b[1] >= 16u && b[1] <= 31u) return true;
    if (b[0] == 192u && b[1] == 168u) return true;
    if (b[0] == 100u && b[1] >= 64u && b[1] <= 127u) return true;
    if (allow_loopback && b[0] == 127u) return true;
    return false;
}

void portmap_format_ipv4(uint32_t ipv4_net, char out[16])
{
    uint8_t b[4];
    memcpy(b, &ipv4_net, 4u);
    snprintf(out, 16u, "%u.%u.%u.%u", (unsigned)b[0], (unsigned)b[1], (unsigned)b[2], (unsigned)b[3]);
}

bool portmap_set_nonblocking(SOCKET sock)
{
#ifdef _WIN32
    u_long mode = 1u;
    return ioctlsocket(sock, FIONBIO, &mode) == 0;
#else
    const int flags = fcntl(sock, F_GETFL, 0);
    return flags >= 0 && fcntl(sock, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

/* Waits for socket readability or writability in short slices so stop requests
   wake promptly. On Windows, passes exceptfds when waiting for connect/write
   so refused non-blocking connects wake immediately instead of timing out.
   Returns 1 when ready, 0 on timeout/stop, -1 on error. */
int portmap_wait_socket(SOCKET sock, bool write_dir, uint64_t deadline_ms, bool ignore_stop)
{
    for (;;) {
        if (!ignore_stop && portmap_stopping()) return 0;
        const uint64_t now = recomp_host_monotonic_ms_u64();
        if (now >= deadline_ms) return 0;
        uint64_t slice = deadline_ms - now;
        if (!ignore_stop && slice > PORTMAP_POLL_SLICE_MS) slice = PORTMAP_POLL_SLICE_MS;
#ifdef _WIN32
        fd_set fds, efds;
        FD_ZERO(&fds);
        FD_SET(sock, &fds);
        FD_ZERO(&efds);
        if (write_dir) FD_SET(sock, &efds);
        struct timeval tv;
        tv.tv_sec = (long)(slice / 1000u);
        tv.tv_usec = (long)((slice % 1000u) * 1000u);
        const int rc = select((int)sock + 1, write_dir ? NULL : &fds, write_dir ? &fds : NULL,
            write_dir ? &efds : NULL, &tv);
        if (rc > 0) return 1;
        if (rc < 0) return -1;
#else
        struct pollfd pfd;
        pfd.fd = sock;
        pfd.events = write_dir ? POLLOUT : POLLIN;
        pfd.revents = 0;
        const int ms = slice > (uint64_t)INT_MAX ? INT_MAX : (int)slice;
        const int rc = poll(&pfd, 1, ms);
        if (rc > 0) {
            if ((pfd.revents & POLLNVAL) != 0) return -1;
            return 1;
        }
        if (rc < 0 && errno != EINTR) return -1;
#endif
    }
}

/* --- Default IPv4 gateway lookup --- */

#if defined(__linux__) || defined(__APPLE__)
static bool find_iface_for_ipv4(uint32_t local_ipv4, char out[64])
{
    out[0] = '\0';
    struct ifaddrs *list = NULL;
    if (getifaddrs(&list) != 0 || list == NULL) return false;
    bool found = false;
    for (struct ifaddrs *it = list; it != NULL; it = it->ifa_next) {
        if (it->ifa_name == NULL || it->ifa_addr == NULL || it->ifa_addr->sa_family != AF_INET) continue;
        const struct sockaddr_in *sin = (const struct sockaddr_in *)(const void *)it->ifa_addr;
        if (sin->sin_addr.s_addr == local_ipv4) {
            snprintf(out, 64u, "%s", it->ifa_name);
            found = true;
            break;
        }
    }
    freeifaddrs(list);
    return found;
}
#endif

#ifdef _WIN32
static bool find_win_ifindex_for_ipv4(uint32_t local_ipv4, DWORD *if_out)
{
    *if_out = 0u;
    ULONG bytes = 0u;
    if (GetIpAddrTable(NULL, &bytes, FALSE) != ERROR_INSUFFICIENT_BUFFER || bytes == 0u || bytes > 1048576u)
        return false;
    MIB_IPADDRTABLE *table = (MIB_IPADDRTABLE *)malloc(bytes);
    if (table == NULL) return false;
    bool found = false;
    if (GetIpAddrTable(table, &bytes, FALSE) == NO_ERROR) {
        for (DWORD i = 0u; i < table->dwNumEntries; ++i) {
            if (table->table[i].dwAddr == local_ipv4) {
                *if_out = table->table[i].dwIndex;
                found = true;
                break;
            }
        }
    }
    free(table);
    return found;
}
#endif

bool portmap_find_gateway_ipv4(uint32_t local_ipv4, uint32_t dest_ipv4, uint32_t *gateway_out)
{
    *gateway_out = 0u;
#ifdef _WIN32
    MIB_IPFORWARDROW best;
    memset(&best, 0, sizeof best);
    const DWORD target = dest_ipv4 != 0u ? dest_ipv4 : htonl(0x01010101u);
    if (GetBestRoute(target, local_ipv4, &best) == NO_ERROR &&
        best.dwForwardNextHop != 0u && best.dwForwardNextHop != local_ipv4) {
        *gateway_out = (uint32_t)best.dwForwardNextHop;
        return true;
    }
    DWORD local_if = 0u;
    const bool has_if = find_win_ifindex_for_ipv4(local_ipv4, &local_if);
    ULONG bytes = 0u;
    if (GetIpForwardTable(NULL, &bytes, FALSE) != ERROR_INSUFFICIENT_BUFFER || bytes == 0u || bytes > 1048576u)
        return false;
    MIB_IPFORWARDTABLE *table = (MIB_IPFORWARDTABLE *)malloc(bytes);
    if (table == NULL) return false;
    bool found = false;
    DWORD best_metric = UINT32_MAX;
    if (GetIpForwardTable(table, &bytes, FALSE) == NO_ERROR) {
        for (DWORD i = 0u; i < table->dwNumEntries; ++i) {
            const MIB_IPFORWARDROW *row = &table->table[i];
            if (has_if && row->dwForwardIfIndex != local_if) continue;
            if (row->dwForwardDest == 0u && row->dwForwardMask == 0u &&
                row->dwForwardNextHop != 0u && row->dwForwardNextHop != local_ipv4 &&
                row->dwForwardMetric1 <= best_metric) {
                best_metric = row->dwForwardMetric1;
                *gateway_out = (uint32_t)row->dwForwardNextHop;
                found = true;
            }
        }
    }
    free(table);
    return found;
#elif defined(__linux__)
    (void)dest_ipv4;
    char wanted_iface[64];
    const bool has_iface = find_iface_for_ipv4(local_ipv4, wanted_iface);
    FILE *file = fopen("/proc/net/route", "r");
    if (file == NULL) return false;
    char line[256];
    bool found = false;
    uint32_t best_gw = 0u;
    unsigned long best_metric = ULONG_MAX;
    if (fgets(line, (int)sizeof line, file) != NULL) { /* skip header */
        while (fgets(line, (int)sizeof line, file) != NULL) {
            char iface[64];
            unsigned long dest = 0, gw = 0, flags = 0, ref = 0, use = 0, metric = 0, mask = 0;
            if (sscanf(line, "%63s %lx %lx %lx %lu %lu %lu %lx",
                    iface, &dest, &gw, &flags, &ref, &use, &metric, &mask) >= 8) {
                /* Active default route 0.0.0.0/0 with RTF_UP (0x1) | RTF_GATEWAY (0x2). */
                if (dest != 0ul || mask != 0ul || (flags & 0x3ul) != 0x3ul || gw == 0ul) continue;
                /* If we identified local_ipv4's interface, never pick another interface's gateway (VPN safety). */
                if (has_iface && strcmp(iface, wanted_iface) != 0) continue;
                if (metric <= best_metric) {
                    best_metric = metric;
                    best_gw = (uint32_t)gw;
                    found = true;
                }
            }
        }
    }
    fclose(file);
    if (found) {
        *gateway_out = best_gw;
        return true;
    }
    return false;
#elif defined(__APPLE__)
    (void)dest_ipv4;
    char wanted_iface[64];
    unsigned wanted_index = 0u;
    if (find_iface_for_ipv4(local_ipv4, wanted_iface)) wanted_index = if_nametoindex(wanted_iface);
    int mib[6] = {CTL_NET, PF_ROUTE, 0, AF_INET, NET_RT_FLAGS, RTF_GATEWAY};
    size_t size = 0u;
    if (sysctl(mib, 6, NULL, &size, NULL, 0) != 0 || size == 0u || size > 1048576u) return false;
    uint8_t *buf = (uint8_t *)malloc(size);
    if (buf == NULL) return false;
    bool found = false;
    if (sysctl(mib, 6, buf, &size, NULL, 0) == 0) {
        size_t offset = 0u;
        while (offset + sizeof(struct rt_msghdr) <= size) {
            const struct rt_msghdr *rtm = (const struct rt_msghdr *)(const void *)(buf + offset);
            if (rtm->rtm_msglen < sizeof(struct rt_msghdr) || offset + rtm->rtm_msglen > size) break;
            bool skip = (rtm->rtm_flags & RTF_UP) == 0;
#ifdef RTF_HOST
            if ((rtm->rtm_flags & RTF_HOST) != 0) skip = true;
#endif
#ifdef RTF_IFSCOPE
            if ((rtm->rtm_flags & RTF_IFSCOPE) != 0) skip = true;
#endif
            if (wanted_index != 0u && rtm->rtm_index != wanted_index) skip = true;
            if (!skip) {
                const uint8_t *sa_ptr = (const uint8_t *)(rtm + 1);
                const uint8_t *end = buf + offset + rtm->rtm_msglen;
                bool dst_default = false, mask_default = true;
                uint32_t gw_ip = 0u;
                for (int i = 0; i < RTAX_MAX && sa_ptr + 2u <= end; ++i) {
                    if ((rtm->rtm_addrs & (1 << i)) == 0) continue;
                    const struct sockaddr *sa = (const struct sockaddr *)(const void *)sa_ptr;
                    const size_t slen = sa->sa_len;
                    /* XNU packs PF_ROUTE sockaddrs with 4-byte (uint32_t) alignment. */
                    const size_t step = slen > 0u
                        ? ((slen + sizeof(uint32_t) - 1u) & ~(sizeof(uint32_t) - 1u))
                        : sizeof(uint32_t);
                    if (step > (size_t)(end - sa_ptr)) break;
                    if (i == RTAX_DST) {
                        if (slen == 0u) dst_default = true;
                        else if (sa->sa_family == AF_INET && slen >= 8u &&
                            ((const struct sockaddr_in *)(const void *)sa)->sin_addr.s_addr == 0u)
                            dst_default = true;
                    } else if (i == RTAX_GATEWAY) {
                        if (sa->sa_family == AF_INET && slen >= 8u)
                            gw_ip = ((const struct sockaddr_in *)(const void *)sa)->sin_addr.s_addr;
                    } else if (i == RTAX_NETMASK) {
                        if (slen >= 8u && ((const struct sockaddr_in *)(const void *)sa)->sin_addr.s_addr != 0u)
                            mask_default = false;
                        else if (slen > 4u && slen < 8u)
                            mask_default = false;
                    }
                    sa_ptr += step;
                }
                if (dst_default && mask_default && gw_ip != 0u) {
                    *gateway_out = gw_ip;
                    found = true;
                    break;
                }
            }
            offset += rtm->rtm_msglen;
        }
    }
    free(buf);
    return found;
#else
    (void)local_ipv4;
    (void)dest_ipv4;
    return false;
#endif
}

/* --- Socket helpers shared by PCP, NAT-PMP, SSDP and HTTP --- */

/* True when the failed recv/send may be retried. Windows reports an ICMP
   unreachable or an oversized datagram as an error on the next UDP receive. */
bool portmap_socket_retry(bool udp)
{
#ifdef _WIN32
    const int err = WSAGetLastError();
    return err == WSAEWOULDBLOCK || (udp && (err == WSAECONNRESET || err == WSAEMSGSIZE));
#else
    (void)udp;
    return errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK;
#endif
}

struct sockaddr_in portmap_sockaddr(uint32_t ipv4_net, uint16_t port_host)
{
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ipv4_net;
    addr.sin_port = htons(port_host);
    return addr;
}

/* Opens a non-blocking UDP socket bound to bind_ipv4 (unbound when it is 0),
   which is also the multicast interface when multicast is set. */
SOCKET portmap_udp_open(uint32_t bind_ipv4, bool multicast)
{
    const SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) return INVALID_SOCKET;
    const struct sockaddr_in addr = portmap_sockaddr(bind_ipv4, 0u);
    if (!portmap_set_nonblocking(sock) ||
        (bind_ipv4 != 0u && bind(sock, (const struct sockaddr *)&addr, sizeof addr) != 0) ||
        (multicast && setsockopt(sock, IPPROTO_IP, IP_MULTICAST_IF, (const char *)&addr.sin_addr,
            sizeof addr.sin_addr) != 0)) {
        closesocket(sock);
        return INVALID_SOCKET;
    }
    return sock;
}

static bool tcp_connect(SOCKET sock, uint32_t host_ipv4, uint16_t port_host, uint64_t deadline_ms, bool ignore_stop)
{
    const struct sockaddr_in addr = portmap_sockaddr(host_ipv4, port_host);
    if (connect(sock, (const struct sockaddr *)&addr, sizeof addr) == 0) return true;
#ifdef _WIN32
    const int err = WSAGetLastError();
    if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS) return false;
#else
    if (errno != EINPROGRESS) return false;
#endif
    if (portmap_wait_socket(sock, true, deadline_ms, ignore_stop) <= 0) return false;
    int so_err = 0;
    PortmapSockLen so_len = sizeof so_err;
    return getsockopt(sock, SOL_SOCKET, SO_ERROR, (char *)&so_err, &so_len) == 0 && so_err == 0;
}

/* Connects to an already-validated LAN host and sends all of data. Returns the
   open socket for reading the reply, or INVALID_SOCKET. Never raises SIGPIPE. */
SOCKET portmap_tcp_send(uint32_t host_ipv4, uint16_t port_host, const char *data, size_t len,
    uint64_t deadline_ms, bool ignore_stop)
{
    const SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET) return INVALID_SOCKET;
#ifdef SO_NOSIGPIPE
    const int on = 1;
    (void)setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
#ifdef MSG_NOSIGNAL
    const int send_flags = MSG_NOSIGNAL;
#else
    const int send_flags = 0;
#endif
    bool ok = portmap_set_nonblocking(sock) && tcp_connect(sock, host_ipv4, port_host, deadline_ms, ignore_stop);
    size_t sent = 0u;
    while (ok && sent < len) {
        if (portmap_wait_socket(sock, true, deadline_ms, ignore_stop) <= 0) {
            ok = false;
            break;
        }
        const int n = (int)send(sock, data + sent, (int)(len - sent), send_flags);
        if (n > 0) sent += (size_t)n;
        else if (n == 0 || !portmap_socket_retry(false)) ok = false;
    }
    if (ok) return sock;
    closesocket(sock);
    return INVALID_SOCKET;
}

/* Sends req to the gateway and waits for its reply. Returns the reply length,
   or -1. With timeout_ms 0 it only sends (cleanup after a timed-out create). */
int portmap_udp_exchange(uint32_t local_ipv4, uint32_t gateway_ipv4, uint16_t port_host, bool allow_loopback,
    const uint8_t *req, size_t req_len, uint8_t *resp, size_t resp_cap, unsigned timeout_ms, unsigned max_attempts,
    bool ignore_stop, bool *sent_out)
{
    if (sent_out != NULL) *sent_out = false;
    /* Bind to local_ipv4 so PCP/NAT-PMP traffic uses the same interface/source
       IP as Live traffic (fail closed if the interface disappeared). */
    const SOCKET sock = portmap_udp_open(allow_loopback ? 0u : local_ipv4, false);
    if (sock == INVALID_SOCKET) return -1;
    const struct sockaddr_in to = portmap_sockaddr(gateway_ipv4, port_host);
    const unsigned tries = max_attempts == 0u || timeout_ms == 0u ? 1u : max_attempts;
    const uint64_t deadline = recomp_host_monotonic_ms_u64() + timeout_ms;
    int got = -1;
    for (unsigned attempt = 0u; attempt < tries && got < 0; ++attempt) {
        if (!ignore_stop && portmap_stopping()) break;
        if (sendto(sock, (const char *)req, (int)req_len, 0, (const struct sockaddr *)&to, sizeof to) < 0)
            break;
        if (sent_out != NULL) *sent_out = true;
        if (timeout_ms == 0u) break;
        const uint64_t half = recomp_host_monotonic_ms_u64() + (timeout_ms / 2u > 50u ? timeout_ms / 2u : 50u);
        const uint64_t wait_until = (attempt + 1u < tries && half < deadline) ? half : deadline;
        while (portmap_wait_socket(sock, false, wait_until, ignore_stop) > 0) {
            struct sockaddr_in from;
            PortmapSockLen from_len = sizeof from;
            const int n = (int)recvfrom(sock, (char *)resp, (int)resp_cap, 0,
                (struct sockaddr *)&from, &from_len);
            if (n < 0) {
                if (portmap_socket_retry(true)) continue;
                break;
            }
            if (from.sin_family == AF_INET && from.sin_addr.s_addr == gateway_ipv4 &&
                from.sin_port == to.sin_port) {
                got = n;
                break;
            }
        }
    }
    closesocket(sock);
    return got;
}
