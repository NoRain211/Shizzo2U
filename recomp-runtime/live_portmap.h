/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_LIVE_PORTMAP_H
#define DOA2U_RECOMP_LIVE_PORTMAP_H

/* Automatic UDP port mapping for the Live socket (PCP -> NAT-PMP -> UPnP IGD),
   so a peer behind symmetric NAT can reach this runner directly instead of
   through the matchmaker relay. All network I/O runs on a background worker
   thread. Public IP addresses are never logged. */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Starts asynchronous mapping for internal_port (host order) on local_ipv4
   (network order), using dest_ipv4 (network order) to pick the matching LAN
   gateway. Replaces any active mapping. No-op when local_ipv4 or port is 0. */
void recomp_live_portmap_start(uint32_t local_ipv4, uint16_t internal_port, uint32_t dest_ipv4);

/* Stops the worker, sends a best-effort unmap for any active lease, and waits
   for the thread to exit. Safe to call when idle or multiple times. */
void recomp_live_portmap_stop(void);

#ifdef __cplusplus
}
#endif

#endif
