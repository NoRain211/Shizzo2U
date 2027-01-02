/* SPDX-License-Identifier: GPL-3.0-or-later */
/* UPnP IGD (1 & 2) for the router port mapper (live_portmap_internal.h): SSDP
   discovery, device description, and AddPortMapping/DeletePortMapping SOAP.
   Every host is pinned to a private LAN IPv4 that answered SSDP itself. */
#include "live_portmap_internal.h"

#include "host_time.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static const char PORTMAP_UPNP_DESCRIPTION[] = "DOA2U Live";

/* SSDP search targets; the first IGD_SERVICE_COUNT are the services we map with. */
enum { IGD_SERVICE_COUNT = 3u };
static const char *const IGD_TARGETS[] = {
    "urn:schemas-upnp-org:service:WANIPConnection:1",
    "urn:schemas-upnp-org:service:WANIPConnection:2",
    "urn:schemas-upnp-org:service:WANPPPConnection:1",
    "urn:schemas-upnp-org:device:InternetGatewayDevice:1",
    "urn:schemas-upnp-org:device:InternetGatewayDevice:2",
};

static bool ci_prefix(const char *s, const char *prefix)
{
    for (; *prefix != '\0'; ++s, ++prefix) {
        if (tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) return false;
    }
    return true;
}

static bool ci_equal(const char *a, const char *b)
{
    return strlen(a) == strlen(b) && ci_prefix(a, b);
}

static const char *ci_find_range(const char *start, const char *end, const char *needle)
{
    const size_t nlen = strlen(needle);
    if ((size_t)(end - start) < nlen) return NULL;
    for (const char *p = start; p <= end - nlen; ++p) {
        if (ci_prefix(p, needle)) return p;
    }
    return NULL;
}

/* Copies [start, end) without surrounding whitespace; false when it does not fit. */
static bool copy_trimmed(const char *start, const char *end, char *out, size_t cap)
{
    while (start < end && isspace((unsigned char)*start)) ++start;
    while (end > start && isspace((unsigned char)end[-1])) --end;
    const size_t len = (size_t)(end - start);
    if (len >= cap) return false;
    memcpy(out, start, len);
    out[len] = '\0';
    return true;
}

static bool parse_strict_uint(const char *s, unsigned max_val, unsigned *out)
{
    const char *p = s;
    unsigned val = 0u;
    for (; isdigit((unsigned char)*p); ++p) {
        val = val * 10u + (unsigned)(*p - '0');
        if (val > max_val) return false;
    }
    *out = val;
    return p != s && *p == '\0';
}

/* SSRF guard: accepts only http://<private LAN IPv4 literal>[:port][/path]. */
bool recomp_live_portmap_url_allowed(const char *url, bool allow_loopback, uint32_t *host_ipv4,
    uint16_t *port, char *path, size_t path_cap)
{
    if (url == NULL || !ci_prefix(url, "http://")) return false;
    for (const char *c = url; *c != '\0'; ++c) {
        if ((unsigned char)*c < 0x20u || *c == '@' || *c == ' ') return false;
    }
    const char *host = url + 7u;
    const char *authority_end = host + strcspn(host, "/");
    const char *colon = memchr(host, ':', (size_t)(authority_end - host));
    char host_buf[16], port_buf[8];
    struct in_addr addr;
    if (!copy_trimmed(host, colon != NULL ? colon : authority_end, host_buf, sizeof host_buf) ||
        inet_pton(AF_INET, host_buf, &addr) != 1 || !portmap_is_allowed_ipv4(addr.s_addr, allow_loopback))
        return false;
    unsigned port_val = 80u;
    if (colon != NULL && (!copy_trimmed(colon + 1, authority_end, port_buf, sizeof port_buf) ||
            !parse_strict_uint(port_buf, 65535u, &port_val) || port_val == 0u))
        return false;

    const char *path_src = *authority_end == '/' ? authority_end : "/";
    const size_t path_len = strlen(path_src);
    if (path != NULL) {
        if (path_len >= path_cap) return false;
        memcpy(path, path_src, path_len + 1u);
    }
    if (host_ipv4 != NULL) *host_ipv4 = addr.s_addr;
    if (port != NULL) *port = (uint16_t)port_val;
    return true;
}

/* Decodes &amp; entities in-place (common in UPnP controlURL query strings). */
static void decode_xml_amp_inplace(char *s)
{
    for (; (s = strchr(s, '&')) != NULL; ++s) {
        if (ci_prefix(s, "&amp;")) memmove(s + 1, s + 5, strlen(s + 5) + 1u);
    }
}

/* Resolves controlURL against URLBase (if present) or desc_url, and pins the
   resulting host IPv4 to desc_ip so an SSDP responder cannot redirect SOAP
   POSTs to a different LAN host. Fails closed if URLBase is present and invalid. */
static bool resolve_control_url(const char *desc_url, uint32_t desc_ip, const char *url_base,
    const char *control_url, bool allow_loopback, uint32_t *host_ipv4, uint16_t *port,
    char *path, size_t path_cap)
{
    if (control_url[0] == '\0') return false;
    if (ci_prefix(control_url, "http://"))
        return recomp_live_portmap_url_allowed(control_url, allow_loopback, host_ipv4, port, path, path_cap) &&
            *host_ipv4 == desc_ip;

    char base_path[PORTMAP_URL_BYTES];
    if (!recomp_live_portmap_url_allowed(url_base[0] != '\0' ? url_base : desc_url, allow_loopback,
            host_ipv4, port, base_path, sizeof base_path) || *host_ipv4 != desc_ip)
        return false;
    for (const char *c = control_url; *c != '\0'; ++c) {
        if ((unsigned char)*c < 0x20u || *c == ' ') return false;
    }
    /* A relative controlURL replaces what follows the base path's last '/'
       (url_allowed always returns a path starting with one). */
    if (control_url[0] == '/') base_path[0] = '\0';
    else strrchr(base_path, '/')[1] = '\0';
    const int len = snprintf(path, path_cap, "%s%s", base_path, control_url);
    return len > 0 && (size_t)len < path_cap;
}

/* --- Device description XML --- */

/* Finds the next start (or end) tag named tag, ignoring its namespace prefix
   and skipping comments. Returns its '<' and sets *gt_out to its '>'. */
static const char *xml_next_tag(const char *p, const char *end, const char *tag, bool closing, const char **gt_out)
{
    while (p < end) {
        if (*p != '<') {
            ++p;
            continue;
        }
        if (end - p >= 4 && memcmp(p, "<!--", 4u) == 0) {
            const char *done = ci_find_range(p + 4, end, "-->");
            if (done == NULL) return NULL;
            p = done + 3;
            continue;
        }
        const char *const open = p++;
        if ((p < end && *p == '/') != closing) continue;
        if (closing) ++p;
        if (p < end && (*p == '!' || *p == '?')) continue;
        const char *name = p;
        while (p < end && strchr("<>/ \t\r\n", *p) == NULL) ++p;
        const char *colon = memchr(name, ':', (size_t)(p - name));
        if (colon != NULL) name = colon + 1;
        /* A name cut off by '<' is malformed: rescan from that '<'. */
        if (p < end && *p != '<' && (size_t)(p - name) == strlen(tag) && ci_prefix(name, tag)) {
            *gt_out = memchr(p, '>', (size_t)(end - p));
            return *gt_out != NULL ? open : NULL;
        }
    }
    return NULL;
}

/* Finds the next non-empty <[ns:]tag>...</[ns:]tag> element in [p, end). */
static bool xml_next_element(const char *p, const char *end, const char *tag,
    const char **inner, const char **inner_end, const char **next)
{
    const char *gt = p;
    do {
        if (xml_next_tag(gt, end, tag, false, &gt) == NULL) return false;
    } while (gt[-1] == '/'); /* self-closing: resume at its '>' */
    *inner = gt + 1;
    *inner_end = xml_next_tag(gt + 1, end, tag, true, &gt);
    if (*inner_end == NULL) return false;
    *next = gt + 1;
    return true;
}

/* True when [start, end) contains a well-formed <[ns:]tag/> or <[ns:]tag>...</[ns:]tag>. */
static bool xml_has_element(const char *start, const char *end, const char *tag)
{
    const char *gt = NULL;
    if (xml_next_tag(start, end, tag, false, &gt) == NULL) return false;
    return gt[-1] == '/' || xml_next_tag(gt + 1, end, tag, true, &gt) != NULL;
}

static bool soap_has_fault(const char *start, const char *end)
{
    const char *gt = NULL;
    return xml_next_tag(start, end, "UPnPError", false, &gt) != NULL ||
        xml_next_tag(start, end, "Fault", false, &gt) != NULL;
}

static bool xml_tag_value(const char *start, const char *end, const char *tag, char *out, size_t cap)
{
    const char *inner = NULL, *inner_end = NULL, *next = NULL;
    return xml_next_element(start, end, tag, &inner, &inner_end, &next) &&
        copy_trimmed(inner, inner_end, out, cap);
}

static bool is_igd_service_type(const char *stype)
{
    for (size_t i = 0u; i < IGD_SERVICE_COUNT; ++i) {
        if (ci_equal(stype, IGD_TARGETS[i])) return true;
    }
    return false;
}

/* Lists the WANIPConnection/WANPPPConnection services, and URLBase ("" if absent). */
unsigned portmap_upnp_find_igd_services(const char *xml, PortmapIgdService *out, unsigned max_out,
    char *url_base, size_t base_cap)
{
    const char *const end = xml + strlen(xml);
    if (!xml_tag_value(xml, end, "URLBase", url_base, base_cap)) url_base[0] = '\0';
    unsigned found = 0u;
    const char *inner = NULL, *inner_end = NULL, *next = xml;
    while (found < max_out && xml_next_element(next, end, "service", &inner, &inner_end, &next)) {
        PortmapIgdService *svc = &out[found];
        if (xml_tag_value(inner, inner_end, "serviceType", svc->service_type, sizeof svc->service_type) &&
            is_igd_service_type(svc->service_type) &&
            xml_tag_value(inner, inner_end, "controlURL", svc->control_url, sizeof svc->control_url) &&
            svc->control_url[0] != '\0') {
            decode_xml_amp_inplace(svc->control_url);
            ++found;
        }
    }
    return found;
}

/* --- HTTP --- */

/* Walks an HTTP/1.1 chunked body; true only when it is well formed and complete
   (including the trailer CRLF). With decode, also joins the chunks in place. */
static bool parse_chunked(char *body, size_t body_len, bool decode)
{
    const char *src = body;
    const char *const end = body + body_len;
    char *dst = body;
    for (;;) {
        const char *crlf = ci_find_range(src, end, "\r\n");
        if (crlf == NULL || !isxdigit((unsigned char)*src)) return false;
        size_t chunk = 0u;
        for (; isxdigit((unsigned char)*src); ++src) {
            const int c = tolower((unsigned char)*src);
            chunk = chunk * 16u + (size_t)(c <= '9' ? c - '0' : c - 'a' + 10);
            if (chunk > PORTMAP_MAX_HTTP_BYTES) return false;
        }
        if (src != crlf && *src != ';' && *src != ' ' && *src != '\t') return false;
        src = crlf + 2;
        if (chunk == 0u) {
            if (decode) *dst = '\0';
            return (end - src >= 2 && memcmp(src, "\r\n", 2u) == 0) ||
                ci_find_range(src, end, "\r\n\r\n") != NULL;
        }
        if ((size_t)(end - src) < chunk + 2u || memcmp(src + chunk, "\r\n", 2u) != 0) return false;
        if (decode) memmove(dst, src, chunk);
        dst += chunk;
        src += chunk + 2u;
    }
}

typedef struct HttpFraming {
    bool has_length;
    bool chunked;
    unsigned length;
} HttpFraming;

/* Reads the body framing headers in [line, end); false when they are malformed,
   oversized, or ambiguous. */
static bool parse_http_framing(const char *line, const char *end, HttpFraming *out)
{
    while (line < end) {
        const char *eol = ci_find_range(line, end, "\r\n");
        if (eol == NULL) eol = end;
        if (ci_prefix(line, "content-length:")) {
            char text[16];
            unsigned val = 0u;
            if (!copy_trimmed(line + 15, eol, text, sizeof text) ||
                !parse_strict_uint(text, PORTMAP_MAX_HTTP_BYTES, &val) || (out->has_length && out->length != val))
                return false;
            out->has_length = true;
            out->length = val;
        } else if (ci_prefix(line, "transfer-encoding:") && ci_find_range(line + 18, eol, "chunked") != NULL) {
            out->chunked = true;
        }
        if (eol == end) break;
        line = eol + 2;
    }
    return !(out->has_length && out->chunked);
}

/* Returns the status code of a well-formed "HTTP/x.y NNN[ reason]" line, else 0. */
static int parse_http_status(const char *buf)
{
    const char *eol = strstr(buf, "\r\n");
    if (eol == NULL || !ci_prefix(buf, "HTTP/")) return 0;
    const char *sp = memchr(buf, ' ', (size_t)(eol - buf));
    char code[4] = "";
    unsigned status = 0u;
    if (sp == NULL || eol - sp < 4 || (sp[4] != ' ' && sp + 4 != eol)) return 0;
    memcpy(code, sp + 1, 3u);
    return parse_strict_uint(code, 999u, &status) ? (int)status : 0;
}

/* Performs a bounded HTTP request to an already-validated LAN IPv4:port.
   Stops reading as soon as Content-Length or the chunked terminator completes so
   keep-alive routers never stall for the timeout, and rejects incomplete
   responses. Returns the HTTP status (> 0) or -1. *unknown_out reports a request
   that was sent and may have succeeded although no valid response arrived. */
static int http_request(uint32_t host_ipv4, uint16_t port_host, const char *req, size_t req_len,
    char *body_out, size_t body_cap, unsigned timeout_ms, bool ignore_stop, bool *unknown_out)
{
    *unknown_out = false;
    body_out[0] = '\0';
    char buf[PORTMAP_MAX_HTTP_BYTES + 1u];
    const uint64_t deadline = recomp_host_monotonic_ms_u64() + timeout_ms;
    const SOCKET sock = portmap_tcp_send(host_ipv4, port_host, req, req_len, deadline, ignore_stop);
    if (sock == INVALID_SOCKET) return -1;

    HttpFraming framing = {false, false, 0u};
    size_t total = 0u, body_offset = 0u;
    bool complete = false;
    buf[0] = '\0';
    while (!complete && total < PORTMAP_MAX_HTTP_BYTES &&
        portmap_wait_socket(sock, false, deadline, ignore_stop) > 0) {
        const int n = (int)recv(sock, buf + total, (int)(PORTMAP_MAX_HTTP_BYTES - total), 0);
        if (n < 0 && portmap_socket_retry(false)) continue;
        if (n <= 0) { /* EOF ends the body only when no other framing was given */
            complete = n == 0 && body_offset != 0u && !framing.has_length && !framing.chunked;
            break;
        }
        total += (size_t)n;
        buf[total] = '\0';
        if (body_offset == 0u) {
            const char *sep = strstr(buf, "\r\n\r\n");
            if (sep == NULL) continue;
            body_offset = (size_t)(sep - buf) + 4u;
            if (!parse_http_framing(buf, sep, &framing)) break;
        }
        complete = (framing.has_length && total - body_offset >= framing.length) ||
            (framing.chunked && parse_chunked(buf + body_offset, total - body_offset, false));
    }
    closesocket(sock);

    const int status = parse_http_status(buf);
    if (!complete || status == 0) {
        /* A received HTTP error status (4xx/5xx) is a definite failure. */
        *unknown_out = status == 0 || (status >= 200 && status < 300);
        return -1;
    }
    if (framing.chunked) (void)parse_chunked(buf + body_offset, total - body_offset, true);
    if (framing.has_length) buf[body_offset + framing.length] = '\0';
    snprintf(body_out, body_cap, "%s", buf + body_offset);
    return status;
}

/* --- SOAP --- */

/* POSTs one WAN*Connection action for UDP external_port, with extra_args after
   that shared key. Returns the HTTP status or -1, and sets *soap_err to the UPnP
   errorCode of an error response, else 0. */
static int upnp_soap_post(const PortmapUpnpService *svc, const char *action, uint16_t external_port,
    const char *extra_args, char *resp, size_t resp_cap, unsigned timeout_ms, bool ignore_stop,
    int *soap_err, bool *unknown_out)
{
    *soap_err = 0;
    *unknown_out = false;
    char body[1024];
    const int blen = snprintf(body, sizeof body,
        "<?xml version=\"1.0\"?>\r\n"
        "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
        "<s:Body><u:%s xmlns:u=\"%s\"><NewRemoteHost></NewRemoteHost><NewExternalPort>%u</NewExternalPort>"
        "<NewProtocol>UDP</NewProtocol>%s</u:%s></s:Body></s:Envelope>",
        action, svc->service_type, (unsigned)external_port, extra_args, action);
    if (blen <= 0 || (size_t)blen >= sizeof body) return -1;

    char host_str[16], req[2048];
    portmap_format_ipv4(svc->host_ipv4, host_str);
    const int rlen = snprintf(req, sizeof req,
        "POST %s HTTP/1.1\r\nHost: %s:%u\r\n"
        "Content-Type: text/xml; charset=\"utf-8\"\r\nContent-Length: %d\r\n"
        "SOAPAction: \"%s#%s\"\r\n"
        "Connection: close\r\n\r\n%s",
        svc->path, host_str, (unsigned)svc->port, blen, svc->service_type, action, body);
    if (rlen <= 0 || (size_t)rlen >= sizeof req) return -1;

    const int status = http_request(svc->host_ipv4, svc->port, req, (size_t)rlen, resp, resp_cap,
        timeout_ms, ignore_stop, unknown_out);
    const char *rend = resp + strlen(resp);
    char code_str[16];
    unsigned code = 0u;
    if (status > 0 && (status != 200 || soap_has_fault(resp, rend)) &&
        xml_tag_value(resp, rend, "errorCode", code_str, sizeof code_str) &&
        parse_strict_uint(code_str, 9999u, &code))
        *soap_err = (int)code;
    return status;
}

/* Looks up our UDP port on the router. Returns PORTMAP_UPNP_OK when an enabled
   rule already maps it to this host, PORTMAP_UPNP_NO_SUCH_ENTRY only when the
   router says so, PORTMAP_UPNP_CONFLICT when the entry is disabled or another
   client's, and otherwise (timeout, bad framing, missing fields) another error
   code or -1. */
int portmap_upnp_check_existing(const PortmapUpnpService *svc, uint32_t local_ipv4, uint16_t udp_port,
    unsigned timeout_ms, bool ignore_stop)
{
    char resp[4096];
    int soap_err = 0;
    bool unknown = false;
    const int status = upnp_soap_post(svc, "GetSpecificPortMappingEntry", udp_port, "", resp, sizeof resp,
        timeout_ms, ignore_stop, &soap_err, &unknown);
    if (status != 200 || soap_err != 0) return soap_err != 0 ? soap_err : -1;

    const char *rend = resp + strlen(resp);
    char local_str[16], client[64], iport_str[16], enabled_str[16];
    unsigned existing_port = 0u;
    if (!xml_tag_value(resp, rend, "NewInternalClient", client, sizeof client) ||
        !xml_tag_value(resp, rend, "NewInternalPort", iport_str, sizeof iport_str) ||
        !parse_strict_uint(iport_str, 65535u, &existing_port) ||
        !xml_tag_value(resp, rend, "NewEnabled", enabled_str, sizeof enabled_str))
        return -1;
    if (strcmp(enabled_str, "0") == 0 || ci_equal(enabled_str, "false") || ci_equal(enabled_str, "no"))
        return PORTMAP_UPNP_CONFLICT;
    if (strcmp(enabled_str, "1") != 0 && !ci_equal(enabled_str, "true") && !ci_equal(enabled_str, "yes"))
        return -1;
    portmap_format_ipv4(local_ipv4, local_str);
    return strcmp(client, local_str) == 0 && existing_port == (unsigned)udp_port
        ? PORTMAP_UPNP_OK
        : PORTMAP_UPNP_CONFLICT;
}

/* *sent_unknown (optional) reports that the router may have added the mapping
   although no valid response arrived. */
bool portmap_upnp_soap_add(const PortmapUpnpService *svc, uint32_t local_ipv4, uint16_t internal_port,
    uint16_t external_port, uint32_t lease_s, unsigned timeout_ms, int *soap_err, bool *sent_unknown)
{
    char local_str[16], args[512], resp[4096];
    bool unknown = false;
    portmap_format_ipv4(local_ipv4, local_str);
    snprintf(args, sizeof args,
        "<NewInternalPort>%u</NewInternalPort><NewInternalClient>%s</NewInternalClient>"
        "<NewEnabled>1</NewEnabled><NewPortMappingDescription>%s</NewPortMappingDescription>"
        "<NewLeaseDuration>%u</NewLeaseDuration>",
        (unsigned)internal_port, local_str, PORTMAP_UPNP_DESCRIPTION, (unsigned)lease_s);
    const int status = upnp_soap_post(svc, "AddPortMapping", external_port, args, resp, sizeof resp,
        timeout_ms, false, soap_err, &unknown);
    const char *rend = resp + strlen(resp);
    const bool fault = soap_has_fault(resp, rend);
    const bool ok = status == 200 && !fault && xml_has_element(resp, rend, "AddPortMappingResponse");
    if (status == 200 && !ok && !fault) unknown = true;
    if (sent_unknown != NULL) *sent_unknown = unknown;
    return ok;
}

void portmap_upnp_soap_delete(const PortmapUpnpService *svc, uint16_t external_port, unsigned timeout_ms)
{
    char resp[256];
    int soap_err = 0;
    bool unknown = false;
    (void)upnp_soap_post(svc, "DeletePortMapping", external_port, "", resp, sizeof resp, timeout_ms, true,
        &soap_err, &unknown);
}

/* --- Discovery --- */

/* Copies the LOCATION header, trimmed: some routers pad it with spaces. */
static bool ssdp_parse_location(const char *pkt, char url[PORTMAP_URL_BYTES])
{
    const char *line = ci_find_range(pkt, pkt + strlen(pkt), "\r\nlocation:");
    return line != NULL && copy_trimmed(line + 11, line + 11 + strcspn(line + 11, "\r\n"), url, PORTMAP_URL_BYTES);
}

/* Collects device description URLs, each on the host that sent it. */
static unsigned ssdp_discover(uint32_t local_ipv4, uint32_t ssdp_ipv4, uint16_t ssdp_port,
    bool allow_loopback, unsigned timeout_ms, char locations[][PORTMAP_URL_BYTES])
{
    /* Bind to local_ipv4 so multicast M-SEARCH leaves the right LAN adapter on
       multi-homed PCs (fail closed if the interface disappeared). */
    const SOCKET sock = portmap_udp_open(allow_loopback ? ssdp_ipv4 : local_ipv4, !allow_loopback);
    if (sock == INVALID_SOCKET) return 0u;
    const struct sockaddr_in to = portmap_sockaddr(ssdp_ipv4, ssdp_port);
    char host_str[16];
    portmap_format_ipv4(ssdp_ipv4, host_str);
    for (size_t i = 0u; i < sizeof IGD_TARGETS / sizeof IGD_TARGETS[0]; ++i) {
        char msg[384];
        const int len = snprintf(msg, sizeof msg,
            "M-SEARCH * HTTP/1.1\r\nHOST: %s:%u\r\nMAN: \"ssdp:discover\"\r\nMX: 1\r\nST: %s\r\n\r\n",
            host_str, (unsigned)ssdp_port, IGD_TARGETS[i]);
        if (len > 0 && (size_t)len < sizeof msg)
            (void)sendto(sock, msg, len, 0, (const struct sockaddr *)&to, sizeof to);
    }

    unsigned count = 0u;
    uint64_t deadline = recomp_host_monotonic_ms_u64() + timeout_ms;
    char pkt[2048];
    while (count < PORTMAP_MAX_LOCATIONS && portmap_wait_socket(sock, false, deadline, false) > 0) {
        struct sockaddr_in from;
        PortmapSockLen flen = sizeof from;
        const int n = (int)recvfrom(sock, pkt, (int)sizeof pkt - 1, 0, (struct sockaddr *)&from, &flen);
        if (n < 0) {
            if (portmap_socket_retry(true)) continue;
            break;
        }
        pkt[n] = '\0';
        char *url = locations[count];
        uint32_t url_ipv4 = 0u;
        /* Pin LOCATION host to the actual UDP responder IP to prevent
           cross-host LAN SSRF from spoofed SSDP replies. */
        if (from.sin_family != AF_INET || !ssdp_parse_location(pkt, url) ||
            !recomp_live_portmap_url_allowed(url, allow_loopback, &url_ipv4, NULL, NULL, 0u) ||
            url_ipv4 != from.sin_addr.s_addr)
            continue;
        unsigned k = 0u;
        while (k < count && strcmp(locations[k], url) != 0) ++k;
        if (k < count) continue; /* duplicate */
        ++count;
        /* Once we have a valid gateway reply, give any other local IGDs a
           short grace window instead of waiting the full 1.2 s. */
        const uint64_t grace = recomp_host_monotonic_ms_u64() + PORTMAP_SSDP_GRACE_MS;
        if (grace < deadline) deadline = grace;
    }
    closesocket(sock);
    return count;
}

/* Maps internal_port on one service. *soap_err keeps the first ownership-check
   error and the latest AddPortMapping error. */
static bool upnp_map_service(const PortmapUpnpService *svc, uint32_t local_ipv4, uint16_t internal_port,
    uint32_t lease_s, unsigned http_timeout_ms, unsigned unmap_timeout_ms, uint32_t *lease_out,
    bool *owned_out, uint64_t *lease_start_ms, int *soap_err)
{
    /* Fail closed on ownership: only Add/Delete when the router explicitly
       confirms no entry exists (SOAP 714). Preserve existing rules for our host+port. */
    const int existing = portmap_upnp_check_existing(svc, local_ipv4, internal_port, http_timeout_ms, false);
    if (portmap_stopping()) return false;
    *lease_out = 0u;
    *owned_out = false; /* a preserved rule is neither renewed nor deleted by us, even if finite */
    if (existing == PORTMAP_UPNP_OK) return true;
    if (existing != PORTMAP_UPNP_NO_SUCH_ENTRY) {
        if (*soap_err == 0 && existing > 0) *soap_err = existing;
        return false;
    }

    int err = 0;
    bool unknown = false;
    *lease_start_ms = recomp_host_monotonic_ms_u64();
    bool ok = portmap_upnp_soap_add(svc, local_ipv4, internal_port, internal_port, lease_s,
        http_timeout_ms, &err, &unknown);
    if (!ok && err == PORTMAP_UPNP_ONLY_PERMANENT_LEASES && lease_s != 0u && !portmap_stopping()) {
        lease_s = 0u;
        *lease_start_ms = recomp_host_monotonic_ms_u64();
        ok = portmap_upnp_soap_add(svc, local_ipv4, internal_port, internal_port, 0u,
            http_timeout_ms, &err, &unknown);
    }
    if (ok) {
        *lease_out = lease_s;
        *owned_out = true;
        return true;
    }
    /* Re-check ownership before deleting after an ambiguous Add so a concurrent
       replacement rule from another host is never removed. */
    if (unknown &&
        portmap_upnp_check_existing(svc, local_ipv4, internal_port, unmap_timeout_ms, true) == PORTMAP_UPNP_OK)
        portmap_upnp_soap_delete(svc, internal_port, unmap_timeout_ms);
    if (err != 0) *soap_err = err;
    return false;
}

bool portmap_upnp_discover_and_map(uint32_t local_ipv4, uint16_t internal_port, uint32_t lease_s,
    uint32_t ssdp_ipv4, uint16_t ssdp_port, bool allow_loopback, unsigned ssdp_timeout_ms,
    unsigned http_timeout_ms, unsigned unmap_timeout_ms, PortmapUpnpService *svc_out, uint32_t *lease_out,
    bool *owned_out, uint64_t *lease_start_ms, int *soap_err)
{
    char locations[PORTMAP_MAX_LOCATIONS][PORTMAP_URL_BYTES];
    const unsigned count = ssdp_discover(local_ipv4, ssdp_ipv4, ssdp_port, allow_loopback, ssdp_timeout_ms, locations);
    char xml[PORTMAP_MAX_HTTP_BYTES + 1u];
    bool mapped = false;
    for (unsigned i = 0u; i < count && !portmap_stopping() && !mapped; ++i) {
        uint32_t desc_ip = 0u;
        uint16_t desc_port = 0u;
        char desc_path[PORTMAP_URL_BYTES], host_str[16], req[768], url_base[PORTMAP_URL_BYTES];
        if (!recomp_live_portmap_url_allowed(locations[i], allow_loopback, &desc_ip, &desc_port,
                desc_path, sizeof desc_path))
            continue;
        portmap_format_ipv4(desc_ip, host_str);
        const int rlen = snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: %s:%u\r\nConnection: close\r\n\r\n",
            desc_path, host_str, (unsigned)desc_port);
        if (rlen <= 0 || (size_t)rlen >= sizeof req) continue;
        bool unknown = false;
        if (http_request(desc_ip, desc_port, req, (size_t)rlen, xml, sizeof xml,
                http_timeout_ms, false, &unknown) != 200)
            continue;

        PortmapIgdService services[PORTMAP_MAX_SERVICES];
        const unsigned found = portmap_upnp_find_igd_services(xml, services, PORTMAP_MAX_SERVICES,
            url_base, sizeof url_base);
        for (unsigned s = 0u; s < found && !portmap_stopping() && !mapped; ++s) {
            if (!resolve_control_url(locations[i], desc_ip, url_base, services[s].control_url, allow_loopback,
                    &svc_out->host_ipv4, &svc_out->port, svc_out->path, sizeof svc_out->path))
                continue;
            strcpy(svc_out->service_type, services[s].service_type);
            mapped = upnp_map_service(svc_out, local_ipv4, internal_port, lease_s, http_timeout_ms,
                unmap_timeout_ms, lease_out, owned_out, lease_start_ms, soap_err);
        }
    }
    return mapped;
}
