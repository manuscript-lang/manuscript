/* runtime/std/net_rt.c: socket handles, address formatting, and system DNS lookups. */
#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif
#include "runtime/std/net_rt.h"
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <winsock2.h>
#include <afunix.h>
#else
#include <sys/socket.h>
#include <sys/un.h>
#endif
#include "base/alloc.h"
#include "base/cstr.h"
#include "base/utf8.h"
#include "runtime/core/task.h"
#include "runtime/io/io.h"
#include "runtime/std/fail.h"

int64_t ms_net_timeout(uint8_t has_to, int64_t to) { return has_to != 0 && to >= 0 ? to : -1; }

typedef struct MsNetHandle {
  MsNetCore *core;
  unsigned generation;
} MsNetHandle;
void ms_net_handle_free(void *o) {
  if (o == NULL) return;
  MsNetHandle *h = (MsNetHandle *)o;
  MsNetCore *core = h->core;
  ms_free(h);
  if (atomic_fetch_sub(&core->handles, 1) == 1) ms_net_core_close(core, false);
  ms_net_core_unref(core);
}
void *ms_net_handle_new(MsNetCore *core) {
  MsNetHandle *h = ms_alloc_zeroed(sizeof *h);
  atomic_fetch_add(&core->references, 1);
  atomic_fetch_add(&core->handles, 1);
  h->core = core;
  h->generation = atomic_load(&core->generation);
  return h;
}
static MsNetCore *consumed_core(void) {
  static MsNetCore dead;
  static atomic_int state;
  int expected = 0;
  if (atomic_compare_exchange_strong(&state, &expected, 1)) {
    dead.kind = MS_NET_CONNECTION;
    dead.sock = (uintptr_t)-1; /* owns no socket: never released */
    atomic_store(&dead.released, true);
    dead.local = dead.peer = ms_string_empty();
    atomic_store(&dead.ends, 1);
    atomic_store(&dead.closed, true);
    atomic_store(&dead.references, 1 << 30);
    atomic_store(&state, 2);
  }
  while (atomic_load(&state) != 2) {
  }
  return &dead;
}
MsNetCore *ms_net_handle_core(const void *h) {
  if (h == NULL) return consumed_core();
  const MsNetHandle *s = (const MsNetHandle *)h;
  return s->generation == atomic_load(&s->core->generation) ? s->core : consumed_core();
}
void *ms_net_handle_upgraded(const void *h) {
  MsNetCore *c = ms_net_handle_core(h);
  atomic_fetch_add(&c->generation, 1);
  atomic_store(&c->ends, 1);
  return ms_net_handle_new(c);
}
/* One native per operation for every socket handle (connection, datagram socket, listener). */
void msstd_net_handle_close(const void *h) { ms_net_core_close(ms_net_handle_core(h), true); }
void msstd_net_handle_close_if_last(const void *h) {
  MsNetCore *c = ms_net_handle_core(h);
  if (atomic_load(&c->closed)) return;
  if (atomic_fetch_sub(&c->ends, 1) == 1) ms_net_core_close(c, true);
}
void *msstd_net_handle_share(const void *h) {
  MsNetCore *c = ms_net_handle_core(h);
  atomic_fetch_add(&c->ends, 1);
  return ms_net_handle_new(c);
}
void *msstd_net_handle_alias(const void *h) { return ms_net_handle_new(ms_net_handle_core(h)); }
void ms_net_listener_set_tls(const void *listener, void *ctx) { ms_net_handle_core(listener)->tls_ctx = ctx; }

void ms_net_address_text(const struct sockaddr *address, MsString *out) {
  if (address->sa_family == AF_UNIX) {
    const char *path = ((const struct sockaddr_un *)(const void *)address)->sun_path;
    const MsSpan raw = ms_span_of((const uint8_t *)path, strnlen(path, sizeof(struct sockaddr_un) - 2));
    if (ms_utf8_is_valid(raw.ptr, raw.len)) {
      *out = ms_string_from_span(raw);
      return;
    }
    uint8_t *buf = ms_alloc(raw.len);
    for (size_t i = 0; i < raw.len; i++) buf[i] = raw.ptr[i] < 128 ? raw.ptr[i] : '?';
    *out = ms_string_from_span(ms_span_of(buf, raw.len));
    ms_free(buf);
    return;
  }
  char host[INET6_ADDRSTRLEN + 1], buf[128];
  const uint16_t port =
      address->sa_family == AF_INET6  ? ntohs(((const struct sockaddr_in6 *)(const void *)address)->sin6_port)
      : address->sa_family == AF_INET ? ntohs(((const struct sockaddr_in *)(const void *)address)->sin_port)
                                      : 0;
  if ((address->sa_family != AF_INET && address->sa_family != AF_INET6) ||
      uv_ip_name(address, host, sizeof host) != 0) {
    *out = ms_string_empty();
    return;
  }
  const int len = snprintf(buf, sizeof buf, address->sa_family == AF_INET6 ? "[%s]:%u" : "%s:%u", host, (unsigned)port);
  *out = len > 0 ? ms_string_from_span(ms_span_of((const uint8_t *)buf, (size_t)len)) : ms_string_empty();
}
bool ms_net_sockaddr_from_ip(MsSpan ip, uint16_t port, bool is_v6, struct sockaddr_storage *out) {
  char text[128];
  if (ip.len == 0 || ip.len >= sizeof text || ms_span_has_byte(ip, 0)) return false;
  memcpy(text, ip.ptr, ip.len);
  text[ip.len] = 0;
  return (is_v6 ? uv_ip6_addr(text, port, (struct sockaddr_in6 *)(void *)out)
                : uv_ip4_addr(text, port, (struct sockaddr_in *)(void *)out)) == 0;
}
uint8_t ms_net_finish(int status, const char *operation, MsErr *err) {
  ms_err_set(err, ms_string_empty());
  switch (status) {
    case 0: return MS_STATUS_OK;
    case MS_NET_CANCELLED: return MS_STATUS_CANCELLED;
    case MS_NET_TIMED_OUT: return MS_STATUS_TIMED_OUT;
    case MS_NET_CLOSED: return MS_STATUS_CLOSED;
    case UV_EACCES: return MS_STATUS_PERMISSION_DENIED;
    default: break;
  }
  return ms_std_uv_text(status, operation, ms_span_of(NULL, 0), err);
}

/* ---- system DNS lookup on the I/O pool ---- */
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
uint8_t msstd_net_lookup_sys(const MsString *name, int64_t fam, uint8_t has_max, int64_t max, uint8_t has_to,
                             int64_t to, MsList *out, MsErr *err) {
  const MsSpan text = ms_string_span(name);
  ms_err_set(err, ms_string_empty());
  if (text.len == 0 || ms_span_has_byte(text, 0) || (has_max != 0 && max < 0)) return MS_STATUS_INVALID_INPUT;
  MsStackCStr host;
  MsList found = {0};
  int code = ms_net_resolve(ms_stack_cstr_init(&host, text), fam == 4 ? AF_INET : (fam == 6 ? AF_INET6 : AF_UNSPEC), 0,
                            ms_sched_deadline_after(ms_net_timeout(has_to, to)), &found);
  ms_stack_cstr_free(&host);
  *out = (MsList){0};
  if (code == 0 && found.len > 0) {
    const size_t want = has_max != 0 && (size_t)max < found.len ? (size_t)max : found.len;
    ms_list_reserve(out, sizeof(MsString), want);
  }
  const struct sockaddr_storage *addrs = (const struct sockaddr_storage *)(const void *)found.ptr;
  for (size_t i = 0; code == 0 && i < found.len && (has_max == 0 || out->len < (size_t)max); i++) {
    const struct sockaddr *sa = (const struct sockaddr *)(const void *)&addrs[i];
    char text_ip[INET6_ADDRSTRLEN + 1];
    if (uv_ip_name(sa, text_ip, sizeof text_ip) != 0) continue;
    MsString item = ms_string_from_span(ms_span_of_text(text_ip));
    ms_list_push(out, sizeof item, &item);
  }
  if (code == 0 && out->len == 0 && found.len > 0 && (has_max == 0 || max > 0)) code = UV_EAI_NONAME;
  ms_list_free(&found);
  return ms_net_finish(code, "lookup", err);
}
