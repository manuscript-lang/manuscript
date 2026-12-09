/* runtime/std/net_listen.c: the Network handle and its members, and system DNS lookups on the network loop. */
#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif
#include <errno.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <winsock2.h>
#else
#include <sys/socket.h>
#include <unistd.h>
#endif
#include "base/cstr.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "runtime/core/isolate.h"
#include "runtime/core/task.h"
#include "runtime/core/unwind.h"
#include "runtime/io/io.h"
#include "runtime/std/net_rt.h"

MsObj *msstd_net_network(void);
void msstd_net_network_close(const MsObj *net);
uint8_t msstd_net_network_is_open(const MsObj *net);
uint8_t msstd_net_network_is_restricted(const MsObj *net);
uint8_t msstd_net_network_allow_listen(const MsObj *net);
void msstd_net_network_resolver(const MsObj *net, MsString *out);
uint8_t msstd_net_network_allows_host(const MsObj *net, const MsString *fh, uint8_t is_ip, uint8_t v6,
                                      const MsBytes *b);
uint8_t msstd_net_network_allows_ip(const MsObj *net, uint8_t v6, const MsBytes *b);
uint8_t msstd_net_network_restrict(const MsObj *net, const MsList *fh, const MsBytes *cidrs, uint8_t allow_listen,
                                   MsObj **out, MsString *err);
uint8_t msstd_net_network_with_resolver(const MsObj *net, const MsString *addr, MsObj **out, MsString *err);
uint8_t msstd_net_network_dial(const MsObj *net, const MsString *target, int64_t port, uint8_t has_to, int64_t to,
                               MsObj **out, MsString *err);
uint8_t msstd_net_network_bind_listener(const MsObj *net, const MsString *target, int64_t port, uint8_t flags,
                                        MsObj **out, MsString *err);
uint8_t msstd_net_network_bind_dgram(const MsObj *net, const MsString *target, int64_t port, uint8_t flags, MsObj **out,
                                     MsString *err);
uint8_t msstd_net_network_lookup_sys(const MsObj *net, const MsString *name, int64_t fam, uint8_t has_max, int64_t max,
                                     uint8_t has_to, int64_t to, MsList *out, MsString *err);

/* ---- Network handle, membership, and system DNS lookup ---- */
typedef struct Member {
  MsObj *object;
  bool network, client;
} Member;
typedef struct Network {
  atomic_uint handles;
  uv_mutex_t lock;
  bool closed, allow_listen;
  MsNetFilter *filter;
  MsString resolver;
  Member *members;
  size_t count, capacity, swept;
} Network;
typedef struct NetworkHandle {
  MsObj header;
  Network *network;
} NetworkHandle;
static Network *network_of(const MsObj *h) { return ((const NetworkHandle *)h)->network; }
static void drop_object(MsObj *o) { o->drop(o); }
static void network_free(Network *n) {
  for (size_t i = 0; i < n->count; i++) drop_object(n->members[i].object);
  ms_free(n->members);
  ms_net_filter_release(n->filter);
  ms_string_release(&n->resolver);
  uv_mutex_destroy(&n->lock);
  ms_free(n);
}
static void network_handle_drop(MsObj *o) {
  NetworkHandle *h = (NetworkHandle *)o;
  Network *n = h->network;
  ms_free(h);
  if (atomic_fetch_sub(&n->handles, 1) == 1) network_free(n);
}
static MsObj *network_handle_new(Network *n) {
  NetworkHandle *h = ms_alloc_zeroed(sizeof *h);
  atomic_fetch_add(&n->handles, 1);
  h->header.drop = network_handle_drop;
  h->network = n;
  return &h->header;
}
static Network *network_new(MsNetFilter *filter, bool allow_listen, MsString resolver) {
  Network *n = ms_alloc_zeroed(sizeof *n);
  (void)uv_mutex_init(&n->lock);
  n->filter = filter;
  n->allow_listen = allow_listen;
  n->resolver = resolver;
  return n;
}
MsObj *msstd_net_network(void) { return network_handle_new(network_new(NULL, true, ms_string_empty())); }
static bool track(Network *n, MsObj *obj, bool is_network, bool is_client) {
  MsObj **gone = NULL;
  size_t gone_count = 0;
  uv_mutex_lock(&n->lock);
  const bool open = !n->closed;
  if (open) {
    if (n->count >= 8 && n->count >= 2 * n->swept) {
      size_t kept = 0;
      for (size_t i = 0; i < n->count; i++) {
        const Member m = n->members[i];
        const bool closed = m.client ? ms_http_client_handle_closed(m.object)
                                     : !m.network && atomic_load(&ms_net_handle_core(m.object)->closed);
        if (closed) {
          if (gone == NULL) gone = ms_alloc((n->count - i) * sizeof *gone);
          gone[gone_count++] = m.object;
        } else
          n->members[kept++] = m;
      }
      n->count = n->swept = kept;
    }
    if (n->count == n->capacity) {
      n->capacity = n->capacity == 0 ? 8 : n->capacity * 2;
      n->members = ms_realloc(n->members, n->capacity * sizeof *n->members);
    }
    n->members[n->count++] = (Member){.object = obj, .network = is_network, .client = is_client};
  }
  uv_mutex_unlock(&n->lock);
  for (size_t i = 0; i < gone_count; i++) drop_object(gone[i]);
  ms_free(gone);
  return open;
}
static void close_network(Network *n) {
  uv_mutex_lock(&n->lock);
  const bool first = !n->closed;
  n->closed = true;
  Member *members = n->members;
  const size_t count = n->count;
  n->members = NULL;
  n->count = n->capacity = n->swept = 0;
  uv_mutex_unlock(&n->lock);
  if (!first) return;
  for (size_t i = 0; i < count; i++) {
    const Member m = members[i];
    if (m.client)
      msstd_http_client_close(m.object);
    else if (m.network)
      close_network(network_of(m.object));
    else
      msstd_net_connection_close(m.object);
    drop_object(m.object);
  }
  ms_free(members);
}
void msstd_net_network_close(const MsObj *net) { close_network(network_of(net)); }
static bool is_open(Network *n) {
  uv_mutex_lock(&n->lock);
  const bool o = !n->closed;
  uv_mutex_unlock(&n->lock);
  return o;
}
static uint8_t adopt_socket(Network *n, uint8_t status, MsObj *socket, MsObj **out) {
  if (status != MS_STATUS_OK) return status;
  if (!track(n, msstd_net_connection_alias(socket), false, false)) {
    msstd_net_connection_close(socket);
    drop_object(socket);
    return MS_STATUS_CLOSED;
  }
  *out = socket;
  return MS_STATUS_OK;
}
static MsObj *derive_network(Network *parent, MsNetFilter *filter, bool allow_listen, MsString resolver) {
  MsObj *child = network_handle_new(network_new(filter, allow_listen, resolver));
  if (!track(parent, network_handle_new(network_of(child)), true, false)) close_network(network_of(child));
  return child;
}
static void ip_bytes16(const MsBytes *b, uint8_t out[16]) {
  memset(out, 0, 16);
  if (b != NULL && b->len > 0) memcpy(out, b->ptr, b->len < 16 ? b->len : 16);
}
uint8_t msstd_net_network_is_open(const MsObj *net) { return is_open(network_of(net)) ? 1 : 0; }
uint8_t msstd_net_network_is_restricted(const MsObj *net) { return network_of(net)->filter != NULL ? 1 : 0; }
uint8_t msstd_net_network_allow_listen(const MsObj *net) { return network_of(net)->allow_listen ? 1 : 0; }
void msstd_net_network_resolver(const MsObj *net, MsString *out) { *out = ms_string_clone(&network_of(net)->resolver); }
uint8_t msstd_net_network_allows_host(const MsObj *net, const MsString *fh, uint8_t is_ip, uint8_t v6,
                                      const MsBytes *b) {
  uint8_t raw[16];
  ip_bytes16(b, raw);
  return ms_net_filter_host_allowed(network_of(net)->filter, ms_string_span(fh), is_ip != 0, v6, raw) ? 1 : 0;
}
uint8_t msstd_net_network_allows_ip(const MsObj *net, uint8_t v6, const MsBytes *b) {
  uint8_t raw[16];
  ip_bytes16(b, raw);
  return ms_net_filter_ip_allowed(network_of(net)->filter, v6, raw) ? 1 : 0;
}
uint8_t msstd_net_network_restrict(const MsObj *net, const MsList *fh, const MsBytes *cidrs, uint8_t allow_listen,
                                   MsObj **out, MsString *err) {
  Network *n = network_of(net);
  *err = ms_string_empty();
  if (!is_open(n)) return MS_STATUS_CLOSED;
  *out = derive_network(n, ms_net_filter_narrow(n->filter, fh, cidrs), n->allow_listen && allow_listen != 0,
                        ms_string_clone(&n->resolver));
  return MS_STATUS_OK;
}
uint8_t msstd_net_network_with_resolver(const MsObj *net, const MsString *addr, MsObj **out, MsString *err) {
  Network *n = network_of(net);
  *err = ms_string_empty();
  if (!is_open(n)) return MS_STATUS_CLOSED;
  *out = derive_network(n, ms_net_filter_retain(n->filter), n->allow_listen, ms_string_clone(addr));
  return MS_STATUS_OK;
}
uint8_t msstd_net_network_dial(const MsObj *net, const MsString *target, int64_t port, uint8_t has_to, int64_t to,
                               MsObj **out, MsString *err) {
  Network *n = network_of(net);
  *err = ms_string_empty();
  if (!is_open(n)) return MS_STATUS_CLOSED;
  if (port < 0 && n->filter != NULL) return MS_STATUS_PERMISSION_DENIED;
  if (port > 65535) return MS_STATUS_INVALID_INPUT;
  MsObj *socket = NULL;
  const uint8_t st = ms_net_dial(ms_string_span(target), port, n->filter, ms_net_timeout(has_to, to), &socket, err);
  return adopt_socket(n, st, socket, out);
}
static uint8_t net_bind(const MsObj *net, const MsString *target, int64_t port, uint8_t flags, MsObj **out,
                        MsString *err) {
  Network *n = network_of(net);
  *err = ms_string_empty();
  if (!is_open(n)) return MS_STATUS_CLOSED;
  if (port < 0 && n->filter != NULL) return MS_STATUS_PERMISSION_DENIED;
  if (port >= 0 && n->filter != NULL && !n->allow_listen) return MS_STATUS_PERMISSION_DENIED;
  if (port > 65535) return MS_STATUS_INVALID_INPUT;
  MsObj *socket = NULL;
  const uint8_t st = ms_net_bind(ms_string_span(target), port, flags, &socket, err);
  return adopt_socket(n, st, socket, out);
}
uint8_t msstd_net_network_bind_listener(const MsObj *net, const MsString *target, int64_t port, uint8_t flags,
                                        MsObj **out, MsString *err) {
  return net_bind(net, target, port, flags, out, err);
}
uint8_t msstd_net_network_bind_dgram(const MsObj *net, const MsString *target, int64_t port, uint8_t flags, MsObj **out,
                                     MsString *err) {
  return net_bind(net, target, port, flags, out, err);
}

/* A blocking getaddrinfo on the I/O pool; a caller that stops waiting leaves the job to free itself. */
typedef struct Lookup {
  char *name;
  char service[8];
  int family, status;
  MsList found; /* struct sockaddr_storage, without repeats */
} Lookup;
static void lookup_free(void *data) {
  Lookup *l = data;
  ms_list_free(&l->found);
  ms_free(l->name);
  ms_free(l);
}
static void lookup_run(void *data) {
  Lookup *l = data;
  const struct addrinfo hints = {.ai_family = l->family, .ai_socktype = SOCK_STREAM};
  uv_getaddrinfo_t req;
  l->status = uv_getaddrinfo(NULL, &req, NULL, l->name, l->service[0] != 0 ? l->service : NULL, &hints);
  for (const struct addrinfo *e = l->status == 0 ? req.addrinfo : NULL; e != NULL; e = e->ai_next) {
    struct sockaddr_storage addr = {0};
    memcpy(&addr, e->ai_addr, e->ai_addrlen < sizeof addr ? e->ai_addrlen : sizeof addr);
    const MsSpan key = ms_span_of((const uint8_t *)&addr, sizeof addr);
    bool dup = false;
    for (size_t i = 0; i < l->found.len && !dup; i++)
      dup = ms_span_equal(ms_span_of(l->found.ptr + i * sizeof addr, sizeof addr), key);
    if (!dup) ms_list_push(&l->found, sizeof addr, &addr);
  }
  if (l->status == 0) uv_freeaddrinfo(req.addrinfo);
  if (l->status == 0 && l->found.len == 0) l->status = UV_EAI_NONAME;
}
int ms_net_resolve(const char *name, int family, uint16_t port, int64_t deadline, MsList *addresses) {
  Lookup *l = ms_alloc_zeroed(sizeof *l);
  l->name = ms_cstr_from_span(ms_span_of_text(name));
  l->family = family;
  if (port != 0) (void)snprintf(l->service, sizeof l->service, "%u", (unsigned)port);
  const int64_t left = deadline == MS_NO_DEADLINE ? -1 : deadline - ms_sched_now();
  const MsPoolWait waited =
      ms_pool_run(lookup_run, lookup_free, l, deadline == MS_NO_DEADLINE ? -1 : (left > 0 ? left : 0));
  if (waited != MS_POOL_DONE) return waited == MS_POOL_CANCELLED ? MS_NET_CANCELLED : MS_NET_TIMED_OUT;
  const int code = l->status;
  if (code == 0) {
    *addresses = l->found;
    l->found = (MsList){0};
  }
  lookup_free(l);
  return code;
}
uint8_t msstd_net_network_lookup_sys(const MsObj *net, const MsString *name, int64_t fam, uint8_t has_max, int64_t max,
                                     uint8_t has_to, int64_t to, MsList *out, MsString *err) {
  Network *n = network_of(net);
  const MsSpan text = ms_string_span(name);
  *err = ms_string_empty();
  if (!is_open(n)) return MS_STATUS_CLOSED;
  if (text.len == 0 || ms_span_has_byte(text, 0) || (has_max != 0 && max < 0)) return MS_STATUS_INVALID_INPUT;
  char *host = ms_cstr_from_span(text);
  MsList found = {0};
  int code = ms_net_resolve(host, fam == 4 ? AF_INET : (fam == 6 ? AF_INET6 : AF_UNSPEC), 0,
                            ms_sched_deadline_after(ms_net_timeout(has_to, to)), &found);
  ms_free(host);
  *out = (MsList){0};
  const struct sockaddr_storage *addrs = (const struct sockaddr_storage *)(const void *)found.ptr;
  for (size_t i = 0; code == 0 && i < found.len && (has_max == 0 || out->len < (size_t)max); i++) {
    const struct sockaddr *sa = (const struct sockaddr *)(const void *)&addrs[i];
    char text_ip[INET6_ADDRSTRLEN + 1];
    if (!ms_net_filter_address_allowed(n->filter, sa) || uv_ip_name(sa, text_ip, sizeof text_ip) != 0) continue;
    MsString item = ms_string_from_span(ms_span_of_text(text_ip));
    ms_list_push(out, sizeof item, &item);
  }
  if (code == 0 && out->len == 0 && found.len > 0) code = UV_EAI_NONAME;
  ms_list_free(&found);
  return ms_net_finish(code, "lookup", err);
}
MsNetFilter *ms_net_network_filter(const MsObj *net) { return ms_net_filter_retain(network_of(net)->filter); }
bool ms_net_network_adopt_client(const MsObj *net, MsObj *client) {
  return track(network_of(net), client, false, true);
}
void ms_net_network_forget_client(const MsObj *net, MsObj *client) {
  Network *n = network_of(net);
  uv_mutex_lock(&n->lock);
  bool found = false;
  for (size_t i = 0; i < n->count && !found; i++) {
    found = n->members[i].object == client;
    if (found) n->members[i] = n->members[--n->count];
  }
  uv_mutex_unlock(&n->lock);
  if (found) drop_object(client);
}
