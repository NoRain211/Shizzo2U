/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Automatic UDP port mapping for Xbox Live (live_portmap.h).
   Tries PCP (RFC 6887), then NAT-PMP (RFC 6886), then UPnP IGD (1 & 2) on a
   single background worker thread, renews active leases before expiry, and
   sends a best-effort unmap for mappings we created when stopped. Never logs
   public IP addresses or router-supplied freeform text. */
#include "live_portmap_internal.h"

#ifdef _WIN32
typedef CRITICAL_SECTION PortmapMutex;
#else
#include <errno.h>
#include <pthread.h>
#include <time.h>
typedef pthread_mutex_t PortmapMutex;
#endif

#include "host_time.h"
#include "platform_random.h"

#include <stdio.h>
#include <string.h>

typedef struct PortmapContext {
    uint32_t local_ipv4;    /* network byte order */
    uint32_t dest_ipv4;     /* network byte order */
    uint16_t internal_port; /* host byte order */
    RecompLivePortmapTestConfig test;
    PortmapMutex lifecycle_lock; /* serializes start and stop */
    PortmapMutex status_lock;    /* guards status, pm_test_override and the POSIX stop flag */
#ifdef _WIN32
    HANDLE thread;
    HANDLE stop_event;
    volatile LONG stop_requested;
#else
    pthread_t thread;
    bool thread_running;
    pthread_cond_t stop_cond;
    bool cond_monotonic;
    bool stop_requested;
#endif
    RecompLivePortmapStatus status;
} PortmapContext;

static PortmapContext pm = {
#ifdef _WIN32
    0
#else
    .lifecycle_lock = PTHREAD_MUTEX_INITIALIZER,
    .status_lock = PTHREAD_MUTEX_INITIALIZER,
#endif
};

static RecompLivePortmapTestConfig pm_test_override;

#ifndef _WIN32
static pthread_once_t pm_cond_once = PTHREAD_ONCE_INIT;

static void pm_init_cond_once(void)
{
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
#if defined(__linux__) && defined(CLOCK_MONOTONIC)
    if (pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) == 0) pm.cond_monotonic = true;
#endif
    pthread_cond_init(&pm.stop_cond, &attr);
    pthread_condattr_destroy(&attr);
}
#endif

static void pm_init_sync(void)
{
#ifdef _WIN32
    static volatile LONG init_state = 0;
    if (InterlockedCompareExchange(&init_state, 1, 0) == 0) {
        InitializeCriticalSection(&pm.lifecycle_lock);
        InitializeCriticalSection(&pm.status_lock);
        InterlockedExchange(&init_state, 2);
    } else {
        while (InterlockedCompareExchange(&init_state, 2, 2) != 2) Sleep(0);
    }
#else
    pthread_once(&pm_cond_once, pm_init_cond_once);
#endif
}

static void pm_lock(PortmapMutex *mutex)
{
    pm_init_sync();
#ifdef _WIN32
    EnterCriticalSection(mutex);
#else
    pthread_mutex_lock(mutex);
#endif
}

static void pm_unlock(PortmapMutex *mutex)
{
#ifdef _WIN32
    LeaveCriticalSection(mutex);
#else
    pthread_mutex_unlock(mutex);
#endif
}

bool portmap_stopping(void)
{
#ifdef _WIN32
    return InterlockedCompareExchange(&pm.stop_requested, 0, 0) != 0;
#else
    pm_lock(&pm.status_lock);
    const bool stopping = pm.stop_requested;
    pm_unlock(&pm.status_lock);
    return stopping;
#endif
}

static void pm_set_status(const RecompLivePortmapStatus *status)
{
    pm_lock(&pm.status_lock);
    pm.status = *status;
    pm_unlock(&pm.status_lock);
}

static bool pm_wait_stop(uint64_t wait_ms)
{
#ifdef _WIN32
    if (pm.stop_event == NULL) return true;
    const DWORD ms = wait_ms > (uint64_t)INFINITE - 1u ? (DWORD)INFINITE - 1u : (DWORD)wait_ms;
    return WaitForSingleObject(pm.stop_event, ms) == WAIT_OBJECT_0;
#else
    pm_lock(&pm.status_lock);
    if (!pm.stop_requested && wait_ms > 0u) {
        const clockid_t clk = pm.cond_monotonic ? CLOCK_MONOTONIC : CLOCK_REALTIME;
        struct timespec until;
        clock_gettime(clk, &until);
        until.tv_sec += (time_t)(wait_ms / 1000u);
        until.tv_nsec += (long)((wait_ms % 1000u) * 1000000u);
        if (until.tv_nsec >= 1000000000L) {
            until.tv_sec += 1;
            until.tv_nsec -= 1000000000L;
        }
        while (!pm.stop_requested) {
            const int rc = pthread_cond_timedwait(&pm.stop_cond, &pm.status_lock, &until);
            if (rc != 0 && rc != EINTR) break; /* ETIMEDOUT, or an error */
        }
    }
    const bool stopping = pm.stop_requested;
    pm_unlock(&pm.status_lock);
    return stopping;
#endif
}

static void put16be(uint8_t *out, uint16_t value)
{
    out[0] = (uint8_t)(value >> 8);
    out[1] = (uint8_t)(value & 0xffu);
}

static uint16_t get16be(const uint8_t *in)
{
    return (uint16_t)((uint16_t)in[0] << 8 | (uint16_t)in[1]);
}

static void put32be(uint8_t *out, uint32_t value)
{
    out[0] = (uint8_t)(value >> 24);
    out[1] = (uint8_t)(value >> 16);
    out[2] = (uint8_t)(value >> 8);
    out[3] = (uint8_t)(value & 0xffu);
}

static uint32_t get32be(const uint8_t *in)
{
    return (uint32_t)in[0] << 24 | (uint32_t)in[1] << 16 | (uint32_t)in[2] << 8 | (uint32_t)in[3];
}

/* --- Worker session --- */

typedef struct PortmapSession {
    uint32_t local_ipv4;    /* network byte order */
    uint32_t gateway_ipv4;  /* network byte order, 0 to skip PCP/NAT-PMP */
    uint32_t ssdp_ipv4;     /* network byte order, 0 to skip UPnP */
    uint16_t gateway_port;
    uint16_t ssdp_port;
    uint16_t internal_port;
    bool allow_loopback;
    uint32_t lease_req;
    unsigned pcp_ms, natpmp_ms, ssdp_ms, http_ms, unmap_ms;
    uint8_t pcp_nonce[12];
    bool have_pcp_nonce;
    PortmapUpnpService upnp;
    RecompLivePortmapStatus st;
    bool owned;             /* we created the mapping, so we renew and remove it */
    bool renew_failed_once; /* the last renewal failed: the UPnP entry may not be ours */
    uint64_t lease_start_ms;
    uint64_t expires_ms;
} PortmapSession;

static void portmap_session_init(PortmapSession *s)
{
    const RecompLivePortmapTestConfig test = pm.test;
    memset(s, 0, sizeof *s);
    s->local_ipv4 = pm.local_ipv4;
    s->internal_port = pm.internal_port;
    s->lease_req = PORTMAP_DEFAULT_LEASE_S;
    s->pcp_ms = PORTMAP_PCP_TIMEOUT_MS;
    s->natpmp_ms = PORTMAP_NATPMP_TIMEOUT_MS;
    s->ssdp_ms = PORTMAP_SSDP_TIMEOUT_MS;
    s->http_ms = PORTMAP_HTTP_TIMEOUT_MS;
    s->unmap_ms = PORTMAP_UNMAP_TIMEOUT_MS;
    if (test.enabled) {
        s->allow_loopback = test.allow_loopback;
        s->gateway_ipv4 = test.gateway_ipv4;
        s->gateway_port = test.pcp_port;
        s->ssdp_ipv4 = test.ssdp_ipv4;
        s->ssdp_port = test.ssdp_port;
        if (test.lease_seconds != 0u) s->lease_req = test.lease_seconds;
        if (test.timeout_ms != 0u)
            s->pcp_ms = s->natpmp_ms = s->ssdp_ms = s->http_ms = s->unmap_ms = test.timeout_ms;
    } else {
        s->gateway_port = PORTMAP_PCP_PORT;
        s->ssdp_ipv4 = htonl(0xeffffffau); /* 239.255.255.250 */
        s->ssdp_port = PORTMAP_SSDP_PORT;
        if (!portmap_find_gateway_ipv4(s->local_ipv4, pm.dest_ipv4, &s->gateway_ipv4) ||
            !portmap_is_allowed_ipv4(s->gateway_ipv4, false))
            s->gateway_ipv4 = 0u;
    }
    s->have_pcp_nonce = recomp_platform_random_bytes(s->pcp_nonce, sizeof s->pcp_nonce);
    s->st.state = RECOMP_LIVE_PORTMAP_PROBING;
    s->st.internal_port = s->internal_port;
}

/* --- PCP (RFC 6887) and NAT-PMP (RFC 6886) --- */

typedef struct PortmapGrant {
    uint16_t external_port;
    uint32_t lease_s;
    int result_code; /* -1 when no valid response arrived */
    bool sent;
} PortmapGrant;

/* Creates or renews the mapping, or removes it when lifetime_s is 0. */
static bool pcp_map(const PortmapSession *s, uint32_t lifetime_s, unsigned timeout_ms, unsigned max_attempts,
    bool ignore_stop, PortmapGrant *grant)
{
    uint8_t req[60];
    memset(req, 0, sizeof req);
    req[0] = 2u; /* PCP version 2 */
    req[1] = 1u; /* R=0, Opcode=MAP (1) */
    put32be(req + 4u, lifetime_s);
    req[18] = 0xffu;
    req[19] = 0xffu;
    memcpy(req + 20u, &s->local_ipv4, 4u);
    memcpy(req + 24u, s->pcp_nonce, 12u);
    req[36] = 17u; /* IPPROTO_UDP */
    put16be(req + 40u, s->internal_port);
    put16be(req + 42u, lifetime_s == 0u ? 0u : s->internal_port);
    req[54] = 0xffu;
    req[55] = 0xffu; /* ::ffff:0.0.0.0 */

    uint8_t resp[128];
    memset(grant, 0, sizeof *grant);
    grant->result_code = -1;
    const int n = portmap_udp_exchange(s->local_ipv4, s->gateway_ipv4, s->gateway_port, s->allow_loopback,
        req, sizeof req, resp, sizeof resp, timeout_ms, max_attempts, ignore_stop, &grant->sent);
    if (n >= 8 && resp[0] == 0u && (resp[1] == 0x81u || resp[1] == 0x80u)) {
        /* NAT-PMP-only router answering PCP v2 with Unsupported Version (RFC 6887 §9). */
        grant->result_code = 1;
        return false;
    }
    if (n < 24 || resp[0] != 2u || resp[1] != 0x81u) return false;
    grant->result_code = (int)resp[3];
    if (grant->result_code != 0 || n < 60) return false;
    if (memcmp(resp + 24u, s->pcp_nonce, 12u) != 0 || resp[36] != 17u || get16be(resp + 40u) != s->internal_port)
        return false;
    grant->external_port = get16be(resp + 42u);
    grant->lease_s = get32be(resp + 4u);
    /* RFC 6887 §11.2.1: a returned lifetime of 0 on a create/renew means not mapped. */
    return lifetime_s == 0u || (grant->external_port != 0u && grant->lease_s != 0u);
}

static bool natpmp_map(const PortmapSession *s, uint32_t lifetime_s, unsigned timeout_ms, unsigned max_attempts,
    bool ignore_stop, PortmapGrant *grant)
{
    uint8_t req[12];
    memset(req, 0, sizeof req); /* NAT-PMP version 0 */
    req[1] = 1u; /* Opcode 1: Map UDP */
    put16be(req + 4u, s->internal_port);
    put16be(req + 6u, lifetime_s == 0u ? 0u : s->internal_port);
    put32be(req + 8u, lifetime_s);

    uint8_t resp[32];
    memset(grant, 0, sizeof *grant);
    grant->result_code = -1;
    const int n = portmap_udp_exchange(s->local_ipv4, s->gateway_ipv4, s->gateway_port, s->allow_loopback,
        req, sizeof req, resp, sizeof resp, timeout_ms, max_attempts, ignore_stop, &grant->sent);
    if (n < 16 || resp[0] != 0u || resp[1] != 129u) return false;
    grant->result_code = (int)get16be(resp + 2u);
    if (grant->result_code != 0 || get16be(resp + 8u) != s->internal_port) return false;
    grant->external_port = get16be(resp + 10u);
    grant->lease_s = get32be(resp + 12u);
    return lifetime_s == 0u || (grant->external_port != 0u && grant->lease_s != 0u);
}

static const char *proto_name(RecompLivePortmapProto proto)
{
    switch (proto) {
    case RECOMP_LIVE_PORTMAP_PCP: return "PCP";
    case RECOMP_LIVE_PORTMAP_NATPMP: return "NAT-PMP";
    case RECOMP_LIVE_PORTMAP_UPNP: return "UPnP IGD";
    default: return "none";
    }
}

static void gateway_unmap(const PortmapSession *s, RecompLivePortmapProto proto, unsigned timeout_ms)
{
    PortmapGrant grant;
    if (proto == RECOMP_LIVE_PORTMAP_PCP) (void)pcp_map(s, 0u, timeout_ms, 1u, true, &grant);
    else (void)natpmp_map(s, 0u, timeout_ms, 2u, true, &grant);
}

/* Peers punch the port the matchmaker observed, so a mapping on any other
   external port is useless: remove it instead of leaving it open. */
static void gateway_reject_port(const PortmapSession *s, RecompLivePortmapProto proto, uint16_t external_port)
{
    fprintf(stderr, "recomp live: router assigned external UDP port %u instead of %u via %s; "
        "removing it because peers punch the matchmaker-observed port\n",
        (unsigned)external_port, (unsigned)s->internal_port, proto_name(proto));
    gateway_unmap(s, proto, s->unmap_ms);
}

/* --- Worker --- */

static bool probe_gateway(PortmapSession *s, RecompLivePortmapProto proto, int *result_code)
{
    if (portmap_stopping() || s->gateway_ipv4 == 0u || s->gateway_port == 0u) return false;
    PortmapGrant grant;
    const uint64_t sent_ms = recomp_host_monotonic_ms_u64();
    const bool ok = proto == RECOMP_LIVE_PORTMAP_PCP
        ? pcp_map(s, s->lease_req, s->pcp_ms, 2u, false, &grant)
        : natpmp_map(s, s->lease_req, s->natpmp_ms, 2u, false, &grant);
    *result_code = grant.result_code;
    if (ok && grant.external_port == s->internal_port) {
        s->st.proto = proto;
        s->st.lease_seconds = grant.lease_s;
        s->owned = true;
        s->lease_start_ms = sent_ms;
        return true;
    }
    if (ok) {
        gateway_reject_port(s, proto, grant.external_port);
    } else if (grant.sent && grant.result_code < 0) {
        /* Best-effort unmap when no response arrived (timeout or stop);
           fire-and-forget (0 ms) on timeout so silent gateways add no delay. */
        gateway_unmap(s, proto, portmap_stopping() ? s->unmap_ms : 0u);
    }
    return false;
}

/* Tries each protocol in turn and publishes the outcome. */
static bool portmap_probe(PortmapSession *s)
{
    int pcp_rc = -1, natpmp_rc = -1, upnp_err = 0;
    /* Skip PCP if CSPRNG failed rather than using a fixed nonce. */
    bool mapped = (s->have_pcp_nonce && probe_gateway(s, RECOMP_LIVE_PORTMAP_PCP, &pcp_rc)) ||
        probe_gateway(s, RECOMP_LIVE_PORTMAP_NATPMP, &natpmp_rc);
    if (!mapped && !portmap_stopping() && s->ssdp_ipv4 != 0u && s->ssdp_port != 0u) {
        mapped = portmap_upnp_discover_and_map(s->local_ipv4, s->internal_port, s->lease_req, s->ssdp_ipv4,
            s->ssdp_port, s->allow_loopback, s->ssdp_ms, s->http_ms, s->unmap_ms, &s->upnp,
            &s->st.lease_seconds, &s->owned, &s->lease_start_ms, &upnp_err);
        if (mapped) s->st.proto = RECOMP_LIVE_PORTMAP_UPNP;
    }

    if (mapped) {
        s->st.state = RECOMP_LIVE_PORTMAP_MAPPED;
        s->st.external_port = s->internal_port;
        pm_set_status(&s->st);
        const unsigned port = s->internal_port;
        const char *name = proto_name(s->st.proto);
        if (!s->owned) {
            fprintf(stderr, "recomp live: port map preserved existing %s rule (UDP %u -> %u)\n", name, port, port);
        } else if (s->st.lease_seconds == 0u) {
            fprintf(stderr, "recomp live: port map open via %s (UDP %u -> %u, permanent lease)\n", name, port, port);
        } else {
            fprintf(stderr, "recomp live: port map open via %s (UDP %u -> %u, lease %u s)\n", name, port, port,
                (unsigned)s->st.lease_seconds);
        }
        return true;
    }
    if (portmap_stopping()) return false;

    s->st.state = RECOMP_LIVE_PORTMAP_FAILED;
    s->st.upnp_error = upnp_err;
    pm_set_status(&s->st);
    if (upnp_err != 0) {
        /* Log only the numeric SOAP code, never router-supplied freeform text. */
        fprintf(stderr, "recomp live: port map unavailable (UPnP SOAP error %d)\n", upnp_err);
    } else if (pcp_rc >= 0 || natpmp_rc >= 0) {
        fprintf(stderr, "recomp live: port map unavailable (PCP=%d, NAT-PMP=%d, no UPnP IGD)\n", pcp_rc, natpmp_rc);
    } else {
        fprintf(stderr, "recomp live: port map unavailable (no PCP, NAT-PMP or UPnP IGD gateway)\n");
    }
    return false;
}

static void portmap_fail(PortmapSession *s, int upnp_error, const char *reason)
{
    s->st.state = RECOMP_LIVE_PORTMAP_FAILED;
    s->st.upnp_error = upnp_error;
    pm_set_status(&s->st);
    fprintf(stderr, "recomp live: port map %s\n", reason);
}

/* Renews the lease once. Returns false when the mapping is lost for good. */
static bool portmap_renew(PortmapSession *s)
{
    PortmapGrant grant = {s->internal_port, s->lease_req, 0, false};
    int soap_err = 0;
    uint64_t sent_ms = recomp_host_monotonic_ms_u64();
    bool ok;
    if (s->st.proto == RECOMP_LIVE_PORTMAP_PCP) {
        /* Single packet per PCP renewal to honor RFC 6887 §11.2.1 4 s minimum spacing. */
        ok = pcp_map(s, s->lease_req, s->pcp_ms, 1u, false, &grant);
    } else if (s->st.proto == RECOMP_LIVE_PORTMAP_NATPMP) {
        ok = natpmp_map(s, s->lease_req, s->natpmp_ms, 2u, false, &grant);
    } else {
        /* Revalidate ownership before renewing in case a router reboot reassigned the port. */
        const int existing = portmap_upnp_check_existing(&s->upnp, s->local_ipv4, s->internal_port,
            s->http_ms, false);
        if (portmap_stopping()) return false;
        if (existing == PORTMAP_UPNP_CONFLICT) {
            portmap_fail(s, PORTMAP_UPNP_CONFLICT, "lost ownership (UPnP entry reassigned)");
            return false;
        }
        if (existing != PORTMAP_UPNP_OK && existing != PORTMAP_UPNP_NO_SUCH_ENTRY) {
            s->renew_failed_once = true;
            return true;
        }
        sent_ms = recomp_host_monotonic_ms_u64();
        ok = portmap_upnp_soap_add(&s->upnp, s->local_ipv4, s->internal_port, s->internal_port, s->lease_req,
            s->http_ms, &soap_err, NULL);
    }
    if (ok && grant.external_port != s->internal_port) {
        portmap_fail(s, 0, "lost its external port on renewal");
        gateway_reject_port(s, s->st.proto, grant.external_port);
        return false;
    }
    if (soap_err == PORTMAP_UPNP_CONFLICT) {
        /* ConflictInMappingEntry: port was reassigned (e.g. after router reboot); relinquish ownership. */
        portmap_fail(s, PORTMAP_UPNP_CONFLICT, "lost ownership (UPnP SOAP error 718)");
        return false;
    }
    s->renew_failed_once = !ok;
    if (ok) {
        s->st.lease_seconds = grant.lease_s;
        s->expires_ms = sent_ms + (uint64_t)grant.lease_s * 1000u;
        pm_set_status(&s->st);
    }
    return true;
}

/* Keeps the mapping alive until a stop request or until it is lost. */
static void portmap_renew_loop(PortmapSession *s)
{
    if (!s->owned || s->st.lease_seconds == 0u) {
        while (!pm_wait_stop(3600u * 1000u)) {}
        return;
    }
    uint64_t last_renew_ms = s->lease_start_ms != 0u ? s->lease_start_ms : recomp_host_monotonic_ms_u64();
    s->expires_ms = last_renew_ms + (uint64_t)s->st.lease_seconds * 1000u;
    for (;;) {
        const uint64_t now = recomp_host_monotonic_ms_u64();
        if (now >= s->expires_ms) break;
        const uint64_t remaining_ms = s->expires_ms - now;
        /* RFC 6887 §11.2.1 / RFC 6886 §3.3: renew at 1/2, 3/4, 7/8... of lifetime. */
        uint64_t wait_ms = remaining_ms / 2u;
        if (s->st.proto == RECOMP_LIVE_PORTMAP_PCP) {
            /* RFC 6887 §11.2.1: at least 4 s between any two PCP renewal/create requests. */
            const uint64_t min_next = last_renew_ms + PORTMAP_PCP_RENEW_FLOOR_MS;
            const uint64_t pcp_floor = min_next > now ? min_next - now : 0u;
            if (wait_ms < pcp_floor) wait_ms = pcp_floor;
            if (wait_ms > remaining_ms) wait_ms = remaining_ms;
        }
        if (wait_ms < PORTMAP_RENEW_FLOOR_MS)
            wait_ms = remaining_ms < PORTMAP_RENEW_FLOOR_MS ? remaining_ms : PORTMAP_RENEW_FLOOR_MS;
        if (pm_wait_stop(wait_ms)) return;

        last_renew_ms = recomp_host_monotonic_ms_u64();
        if (last_renew_ms >= s->expires_ms) break;
        if (!portmap_renew(s)) return;
    }
    if (!portmap_stopping()) portmap_fail(s, 0, "lease expired after failed renewal");
}

/* Best-effort teardown only for unexpired, confirmed-owned mappings we created;
   never delete a pre-existing user rule, an expired lease, or a conflicted UPnP entry. */
static void portmap_unmap(const PortmapSession *s)
{
    if (!s->owned || s->st.state != RECOMP_LIVE_PORTMAP_MAPPED) return;
    if (s->st.lease_seconds != 0u && recomp_host_monotonic_ms_u64() >= s->expires_ms) return;
    if (s->st.proto != RECOMP_LIVE_PORTMAP_UPNP) {
        gateway_unmap(s, s->st.proto, s->unmap_ms);
    } else if (!s->renew_failed_once &&
        portmap_upnp_check_existing(&s->upnp, s->local_ipv4, s->internal_port, s->unmap_ms, true) == PORTMAP_UPNP_OK) {
        portmap_upnp_soap_delete(&s->upnp, s->internal_port, s->unmap_ms);
    }
}

#ifdef _WIN32
static DWORD WINAPI portmap_worker(void *arg)
#else
static void *portmap_worker(void *arg)
#endif
{
    (void)arg;
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        const RecompLivePortmapStatus failed = {RECOMP_LIVE_PORTMAP_FAILED, RECOMP_LIVE_PORTMAP_NONE, 0u, 0u, 0, 0};
        pm_set_status(&failed);
        return 0;
    }
#endif
    PortmapSession session;
    portmap_session_init(&session);
    if (portmap_probe(&session)) {
        portmap_renew_loop(&session);
        portmap_unmap(&session);
    }
#ifdef _WIN32
    WSACleanup();
#endif
    return 0;
}

static void stop_locked(void)
{
#ifdef _WIN32
    if (pm.thread != NULL) {
        InterlockedExchange(&pm.stop_requested, 1);
        if (pm.stop_event != NULL) SetEvent(pm.stop_event);
        WaitForSingleObject(pm.thread, INFINITE);
        CloseHandle(pm.thread);
        pm.thread = NULL;
    }
    if (pm.stop_event != NULL) {
        CloseHandle(pm.stop_event);
        pm.stop_event = NULL;
    }
#else
    if (pm.thread_running) {
        pm_lock(&pm.status_lock);
        pm.stop_requested = true;
        pthread_cond_broadcast(&pm.stop_cond);
        pm_unlock(&pm.status_lock);
        pthread_join(pm.thread, NULL);
        pm.thread_running = false;
    }
#endif
    const RecompLivePortmapStatus idle = {0};
    pm_set_status(&idle);
}

void recomp_live_portmap_set_test_config(const RecompLivePortmapTestConfig *config)
{
    pm_lock(&pm.status_lock);
    if (config != NULL) pm_test_override = *config;
    else memset(&pm_test_override, 0, sizeof pm_test_override);
    pm_unlock(&pm.status_lock);
}

/* Creates the worker thread. On failure the caller runs stop_locked to clean up. */
static bool launch_locked(void)
{
#ifdef _WIN32
    InterlockedExchange(&pm.stop_requested, 0);
    pm.stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (pm.stop_event == NULL) return false;
    pm.thread = CreateThread(NULL, 0u, portmap_worker, NULL, 0u, NULL);
    return pm.thread != NULL;
#else
    pm_lock(&pm.status_lock);
    pm.stop_requested = false;
    pm_unlock(&pm.status_lock);
    pm.thread_running = pthread_create(&pm.thread, NULL, portmap_worker, NULL) == 0;
    return pm.thread_running;
#endif
}

void recomp_live_portmap_start(uint32_t local_ipv4, uint16_t internal_port, uint32_t dest_ipv4)
{
    pm_lock(&pm.lifecycle_lock);
    stop_locked();
    pm_lock(&pm.status_lock);
    pm.test = pm_test_override;
    pm_unlock(&pm.status_lock);

    if (local_ipv4 != 0u && internal_port != 0u &&
        portmap_is_allowed_ipv4(local_ipv4, pm.test.enabled && pm.test.allow_loopback)) {
        pm.local_ipv4 = local_ipv4;
        pm.dest_ipv4 = dest_ipv4;
        pm.internal_port = internal_port;
        const RecompLivePortmapStatus initial = {.state = RECOMP_LIVE_PORTMAP_PROBING, .internal_port = internal_port};
        pm_set_status(&initial);
        if (!launch_locked()) stop_locked(); /* back to idle */
    }
    pm_unlock(&pm.lifecycle_lock);
}

void recomp_live_portmap_stop(void)
{
    pm_lock(&pm.lifecycle_lock);
    stop_locked();
    pm_unlock(&pm.lifecycle_lock);
}

void recomp_live_portmap_status(RecompLivePortmapStatus *out)
{
    if (out == NULL) return;
    pm_lock(&pm.status_lock);
    *out = pm.status;
    pm_unlock(&pm.status_lock);
}
