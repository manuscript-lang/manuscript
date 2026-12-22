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

/* ---- dial, bind, and system DNS lookup ---- */
uint8_t msstd_net_dial(const MsString *target, int64_t port, uint8_t has_to, int64_t to, void **out, MsErr *err) {
  *out = NULL;
  ms_err_set(err, ms_string_empty());
  if (port > 65535) return MS_STATUS_INVALID_INPUT;
  return ms_net_dial(ms_string_span(target), port, ms_net_timeout(has_to, to), out, err);
}
uint8_t msstd_net_bind(const MsString *target, int64_t port, uint8_t flags, void **out, MsErr *err) {
  *out = NULL;
  ms_err_set(err, ms_string_empty());
  if (port > 65535) return MS_STATUS_INVALID_INPUT;
  return ms_net_bind(ms_string_span(target), port, flags, out, err);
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
