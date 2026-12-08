/* runtime/std/net_network.h: the Network handle of @std/net: the permissions and the sockets opened through it, and
 * the natives that open them. TLS, HTTP and WebSocket natives are separate (tls, http, ws). */
#ifndef MS_RUNTIME_STD_NET_NETWORK_H
#define MS_RUNTIME_STD_NET_NETWORK_H

#include "abi/status.h"
#include "base/desc.h"
#include "base/list.h"
#include "base/string.h"

MsObj *msstd_net_network(void);
void msstd_net_network_close(const MsObj *net);
uint8_t msstd_net_network_connect(const MsObj *net, const MsString *address, uint8_t has_timeout, int64_t timeout,
                                  MsObj **out, MsString *err);
uint8_t msstd_net_network_connect_unix(const MsObj *net, const MsString *path, uint8_t has_timeout, int64_t timeout,
                                       MsObj **out, MsString *err);
uint8_t msstd_net_network_listen(const MsObj *net, const MsString *address, MsObj **out, MsString *err);
uint8_t msstd_net_network_listen_unix(const MsObj *net, const MsString *path, MsObj **out, MsString *err);
uint8_t msstd_net_network_bind_datagram(const MsObj *net, const MsString *address, MsObj **out, MsString *err);
uint8_t msstd_net_network_lookup(const MsObj *net, const MsString *name, uint8_t has_max, int64_t max,
                                 uint8_t has_timeout, int64_t timeout, MsList *out, MsString *err);
uint8_t msstd_net_network_is_open(const MsObj *net);
void msstd_net_network_resolver(const MsObj *net, MsString *out);
uint8_t msstd_net_network_allows_host(const MsObj *net, const MsString *host);
uint8_t msstd_net_network_allows_ip(const MsObj *net, const MsString *ip, uint8_t is_v6);
uint8_t msstd_net_network_lookup_family(const MsObj *net, const MsString *name, int64_t family, uint8_t has_max,
                                        int64_t max, uint8_t has_timeout, int64_t timeout, MsList *out, MsString *err);
uint8_t msstd_net_network_restrict(const MsObj *net, const MsList *hosts, const MsList *cidrs, uint8_t allow_listen,
                                   MsObj **out, MsString *err);
uint8_t msstd_net_network_with_resolver(const MsObj *net, const MsString *address, MsObj **out, MsString *err);

#include "runtime/std/net_filter.h"

/* The network's filter (a new reference; NULL when unrestricted). */
MsNetFilter *ms_net_network_filter(const MsObj *net);
/* Records `client`, an HTTP client handle the network now owns and closes with it; false (the caller closes it)
 * when the network is closed. */
bool ms_net_network_adopt_client(const MsObj *net, MsObj *client);
/* Ends the network's ownership of `client`, a handle it adopted: removes it and drops it (a no-op when the
 * network has closed and already dropped it). A one-shot request calls it so its client does not wait for the
 * next sweep. */
void ms_net_network_forget_client(const MsObj *net, MsObj *client);

#endif
