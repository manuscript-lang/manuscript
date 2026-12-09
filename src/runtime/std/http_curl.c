/* runtime/std/http_curl.c: libcurl multi/easy bridge running on ms_net_loop(). */
#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif
#include <curl/curl.h>
#include <errno.h>
#include <stdatomic.h>
#include <string.h>
#include "base/alloc.h"
#include "base/chars.h"
#include "base/ostext.h"
#include "base/strbuild.h"
#include "runtime/core/task.h"
#include "runtime/std/fail.h"
#include "runtime/std/net_rt.h"
#include "runtime/sys/sys.h"

MsObj *msstd_http_client_share(const MsObj *c);
uint8_t msstd_curl_client_open(const MsObj *net, uint8_t lim_red, int64_t max_red, uint8_t lim_idle, int64_t max_idle,
                               int64_t max_hdr, uint8_t exp_idle, int64_t idle_ns, uint8_t decomp, uint8_t cookies,
                               const MsString *roots, const MsString *cert, const MsString *key, MsObj **out,
                               MsString *err);
void msstd_curl_client_detach(const MsObj *net, const MsObj *c);
uint8_t msstd_curl_client_is_closed(const MsObj *c);
uint8_t msstd_curl_client_host_allowed(const MsObj *c, const MsString *fh, uint8_t is_ip, uint8_t v6,
                                       const MsBytes *ip_b);
int64_t msstd_curl_client_max_redirects(const MsObj *c);
uint8_t msstd_curl_client_decompress(const MsObj *c);
uint8_t msstd_curl_transfer_start(const MsObj *c, const MsString *method, const MsString *url, const MsString *host,
                                  const MsList *hdrs, const MsBytes *body, uint8_t send_body, uint8_t has_dl,
                                  int64_t dl, MsObj **out, MsString *err);
void msstd_curl_transfer_head(const MsObj *obj, MsBytes *out);
uint8_t msstd_curl_transfer_read(const MsObj *obj, int64_t max, MsBytes *out, MsString *err);
void msstd_curl_transfer_discard(const MsObj *obj);
void msstd_curl_transfer_close(const MsObj *obj);

enum { DEFAULT_MAX_HEADER_BYTES = 1 << 20, STAGE_HIGH = 256 * 1024, REDIRECT_SLURP = 2048 };
typedef struct MsCurlClient {
  atomic_int refs, handles;
  atomic_bool closed;
  bool limit_redirects, expire_idle, decompress, cookies;
  int64_t max_redirects, idle_timeout_ns;
  size_t max_header_bytes;
  MsString roots, cert, key;
  CURLM *multi;
  CURLSH *share;
  uv_mutex_t share_locks[CURL_LOCK_DATA_LAST];
  uv_timer_t *timer;
  MsList active;
} MsCurlClient;
typedef struct ClientHandle {
  MsObj header;
  MsCurlClient *client;
  MsNetFilter *filter;
  MsObj *adopted;
} ClientHandle;
typedef struct MsCurlTransfer {
  atomic_int refs;
  MsCurlClient *client;
  MsNetFilter *filter;
  CURL *easy;
  struct curl_slist *request_fields;
  MsBytes request_body, head_raw, staged;
  MsString host;
  size_t max_head_bytes, head_bytes, staged_pos, discarded;
  uv_mutex_t lock;
  uv_cond_t cond;
  uint64_t waiter;
  bool plain_waiter, head_1xx, head_done, paused, done, discarding;
  CURLcode result;
  char error[CURL_ERROR_SIZE];
  const char *abort_text;
  uint8_t abort_status;
  long os_errno;
} MsCurlTransfer;
typedef struct TransferHandle {
  MsObj header;
  MsCurlTransfer *transfer;
} TransferHandle;
typedef struct SockWatch {
  uv_poll_t poll;
  MsCurlClient *client;
} SockWatch;
typedef enum CmdKind { CMD_START, CMD_RESUME, CMD_CANCEL, CMD_CLOSE_CLIENT, CMD_FREE_CLIENT } CmdKind;
typedef struct CurlOp {
  MsNetOp op;
  CmdKind kind;
  MsCurlTransfer *transfer;
  MsCurlClient *client;
  bool sync;
} CurlOp;

static MsSpan trim_blanks(MsSpan s) {
  while (s.len > 0 && (s.ptr[0] == ' ' || s.ptr[0] == '\t')) s = ms_span_of(s.ptr + 1, s.len - 1);
  while (s.len > 0 &&
         (s.ptr[s.len - 1] == ' ' || s.ptr[s.len - 1] == '\t' || s.ptr[s.len - 1] == '\r' || s.ptr[s.len - 1] == '\n'))
    s.len--;
  return s;
}
static void append_head_record(MsBytes *buf, MsSpan line) {
  const uint32_t len = (uint32_t)line.len;
  uint8_t *dst = ms_list_extend(buf, 1, 4 + line.len);
  dst[0] = (uint8_t)(len >> 24);
  dst[1] = (uint8_t)(len >> 16);
  dst[2] = (uint8_t)(len >> 8);
  dst[3] = (uint8_t)len;
  if (line.len > 0) __builtin_memcpy(dst + 4, line.ptr, line.len);
}
static void client_release(MsCurlClient *client);
static void transfer_unref(MsCurlTransfer *t) {
  if (t == NULL || atomic_fetch_sub(&t->refs, 1) != 1) return;
  MsCurlClient *client = t->client;
  curl_easy_cleanup(t->easy);
  curl_slist_free_all(t->request_fields);
  ms_bytes_free(&t->request_body);
  ms_bytes_free(&t->head_raw);
  ms_bytes_free(&t->staged);
  ms_string_release(&t->host);
  uv_cond_destroy(&t->cond);
  uv_mutex_destroy(&t->lock);
  ms_net_filter_release(t->filter);
  ms_free(t);
  client_release(client);
}
static void wake(MsCurlTransfer *t) {
  if (t->waiter != 0)
    ms_token_post_remote(t->waiter, 1);
  else if (t->plain_waiter)
    uv_cond_signal(&t->cond);
}
static void transfer_finished(MsCurlTransfer *t, CURLcode result) {
  long eno = 0;
  (void)curl_easy_getinfo(t->easy, CURLINFO_OS_ERRNO, &eno);
  uv_mutex_lock(&t->lock);
  t->os_errno = eno;
  t->result = result;
  t->done = true;
  wake(t);
  uv_mutex_unlock(&t->lock);
}
static void retire(MsCurlTransfer *t) {
  MsCurlClient *c = t->client;
  MsCurlTransfer **items = (MsCurlTransfer **)(void *)c->active.ptr;
  for (size_t i = 0; i < c->active.len; i++)
    if (items[i] == t) {
      items[i] = items[--c->active.len];
      break;
    }
  curl_multi_remove_handle(c->multi, t->easy);
  transfer_unref(t);
}
static void act(MsCurlClient *c, curl_socket_t s, int flags) {
  int running = 0, queued = 0;
  CURLMsg *msg = NULL;
  (void)curl_multi_socket_action(c->multi, s, flags, &running);
  while ((msg = curl_multi_info_read(c->multi, &queued)) != NULL) {
    if (msg->msg != CURLMSG_DONE) continue;
    MsCurlTransfer *t = NULL;
    (void)curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, &t);
    if (t != NULL) {
      transfer_finished(t, msg->data.result);
      retire(t);
    }
  }
}
static void on_poll(uv_poll_t *p, int st, int ev) {
  const int f =
      st < 0 ? CURL_CSELECT_ERR
             : ((ev & UV_READABLE) != 0 ? CURL_CSELECT_IN : 0) | ((ev & UV_WRITABLE) != 0 ? CURL_CSELECT_OUT : 0);
  uv_os_fd_t fd = 0;
  (void)uv_fileno((uv_handle_t *)p, &fd);
  act(((SockWatch *)p)->client, (curl_socket_t)fd, f);
}
static void on_handle_freed(uv_handle_t *h) { ms_free(h); }
static int on_socket(CURL *e, curl_socket_t s, int what, void *user, void *sd) {
  (void)e;
  MsCurlClient *c = user;
  SockWatch *w = sd;
  if (what == CURL_POLL_REMOVE) {
    if (w != NULL) {
      uv_poll_stop(&w->poll);
      uv_close((uv_handle_t *)&w->poll, on_handle_freed);
      (void)curl_multi_assign(c->multi, s, NULL);
    }
    return 0;
  }
  if (w == NULL) {
    w = ms_alloc_zeroed(sizeof *w);
    w->client = c;
    if (uv_poll_init_socket(ms_net_loop(), &w->poll, s) != 0) {
      ms_free(w);
      return -1;
    }
    (void)curl_multi_assign(c->multi, s, w);
  }
  const int ev = (what == CURL_POLL_IN || what == CURL_POLL_INOUT ? UV_READABLE : 0) |
                 (what == CURL_POLL_OUT || what == CURL_POLL_INOUT ? UV_WRITABLE : 0);
  return uv_poll_start(&w->poll, ev, on_poll) == 0 ? 0 : -1;
}
static void on_timer_fired(uv_timer_t *t) { act(t->data, CURL_SOCKET_TIMEOUT, 0); }
static int on_timeout(CURLM *m, long ms, void *user) {
  (void)m;
  MsCurlClient *c = user;
  if (ms < 0)
    uv_timer_stop(c->timer);
  else
    uv_timer_start(c->timer, on_timer_fired, (uint64_t)ms, 0);
  return 0;
}
static size_t on_header(char *buf, size_t size, size_t count, void *user) {
  MsCurlTransfer *t = user;
  const size_t whole = size * count;
  uv_mutex_lock(&t->lock);
  size_t taken = whole;
  if (!t->head_done) {
    t->head_bytes += whole;
    const MsSpan line = trim_blanks(ms_span_of((const uint8_t *)buf, whole));
    if (line.len >= 5 && __builtin_memcmp(line.ptr, "HTTP/", 5) == 0) {
      t->head_raw.len = 0;
      t->head_bytes = 0;
      t->head_1xx = false;
      size_t sp = 0, digits = 0;
      uint16_t code = 0;
      while (sp < line.len && line.ptr[sp] != ' ') sp++;
      while (sp + 1 + digits < line.len && line.ptr[sp + 1 + digits] >= '0' && line.ptr[sp + 1 + digits] <= '9')
        code = (uint16_t)(code * 10 + (line.ptr[sp + 1 + digits++] - '0'));
      const size_t after = sp + 1 + digits;
      if (digits != 3 || (after < line.len && line.ptr[after] != ' ')) {
        t->abort_text = "http: server sent an invalid status line; aborted";
        t->abort_status = MS_STATUS_FAILED;
        taken = 0;
      } else {
        t->head_1xx = code < 200;
        append_head_record(&t->head_raw, line);
      }
    } else if (t->max_head_bytes != 0 && t->head_bytes > t->max_head_bytes) {
      t->abort_text = "http: server response headers exceeded the limit; aborted";
      t->abort_status = MS_STATUS_FAILED;
      taken = 0;
    } else if (line.len == 0) {
      if (t->head_1xx)
        t->head_raw.len = 0;
      else {
        t->head_done = true;
        wake(t);
      }
    } else
      append_head_record(&t->head_raw, line);
  }
  uv_mutex_unlock(&t->lock);
  return taken;
}
static size_t on_body(char *buf, size_t size, size_t count, void *user) {
  MsCurlTransfer *t = user;
  const size_t whole = size * count;
  uv_mutex_lock(&t->lock);
  size_t taken = whole;
  if (t->discarding) {
    t->discarded += whole;
    taken = t->discarded > REDIRECT_SLURP ? 0 : whole;
  } else if (t->staged.len - t->staged_pos >= STAGE_HIGH) {
    t->paused = true;
    taken = CURL_WRITEFUNC_PAUSE;
  } else if (whole > 0) {
    __builtin_memcpy(ms_list_extend(&t->staged, 1, whole), buf, whole);
    wake(t);
  }
  uv_mutex_unlock(&t->lock);
  return taken;
}
static int on_connected(void *data, char *remote, char *local, int rport, int lport) {
  (void)local;
  (void)lport;
  const MsCurlTransfer *t = data;
  union {
    struct sockaddr_in v4;
    struct sockaddr_in6 v6;
  } addr;
  const bool ok = uv_ip4_addr(remote, rport, &addr.v4) == 0 || uv_ip6_addr(remote, rport, &addr.v6) == 0;
  return ok && ms_net_filter_address_allowed(t->filter, (const struct sockaddr *)(const void *)&addr)
             ? CURL_PREREQFUNC_OK
             : CURL_PREREQFUNC_ABORT;
}
static bool is_active(const MsCurlTransfer *t) {
  const MsCurlTransfer *const *items = (const MsCurlTransfer *const *)(const void *)t->client->active.ptr;
  for (size_t i = 0; i < t->client->active.len; i++)
    if (items[i] == t) return true;
  return false;
}
static void do_close_client(MsCurlClient *c) {
  while (c->active.len > 0) {
    MsCurlTransfer *t = ((MsCurlTransfer **)(void *)c->active.ptr)[c->active.len - 1];
    transfer_finished(t, CURLE_ABORTED_BY_CALLBACK);
    retire(t);
  }
}
static void do_start(MsCurlTransfer *t) {
  MsCurlClient *c = t->client;
  if (atomic_load(&c->closed)) {
    transfer_finished(t, CURLE_ABORTED_BY_CALLBACK);
    transfer_unref(t);
    return;
  }
  if (c->timer == NULL) {
    c->timer = ms_alloc_zeroed(sizeof *c->timer);
    uv_timer_init(ms_net_loop(), c->timer);
    c->timer->data = c;
    curl_multi_setopt(c->multi, CURLMOPT_SOCKETFUNCTION, on_socket);
    curl_multi_setopt(c->multi, CURLMOPT_SOCKETDATA, c);
    curl_multi_setopt(c->multi, CURLMOPT_TIMERFUNCTION, on_timeout);
    curl_multi_setopt(c->multi, CURLMOPT_TIMERDATA, c);
  }
  ms_list_push(&c->active, sizeof t, &t);
  curl_multi_add_handle(c->multi, t->easy);
  act(c, CURL_SOCKET_TIMEOUT, 0);
}
static void do_free_client(MsCurlClient *c) {
  do_close_client(c);
  curl_multi_cleanup(c->multi);
  curl_share_cleanup(c->share);
  for (size_t i = 0; i < CURL_LOCK_DATA_LAST; i++) uv_mutex_destroy(&c->share_locks[i]);
  if (c->timer != NULL) uv_close((uv_handle_t *)c->timer, on_handle_freed);
  ms_list_free(&c->active);
  ms_string_release(&c->roots);
  ms_string_release(&c->cert);
  ms_string_release(&c->key);
  ms_free(c);
}
static void on_fence_closed(uv_handle_t *h) {
  MsNetOp *op = h->data;
  ms_free(h);
  ms_net_op_done(op, 0);
}
static void curl_op_start(MsNetOp *op) {
  CurlOp *c = (CurlOp *)op;
  switch (c->kind) {
    case CMD_START: do_start(c->transfer); break;
    case CMD_RESUME:
      if (is_active(c->transfer)) {
        (void)curl_easy_pause(c->transfer->easy, CURLPAUSE_CONT);
        act(c->transfer->client, CURL_SOCKET_TIMEOUT, 0);
      }
      transfer_unref(c->transfer);
      break;
    case CMD_CANCEL:
      if (is_active(c->transfer)) {
        transfer_finished(c->transfer, CURLE_ABORTED_BY_CALLBACK);
        retire(c->transfer);
      }
      transfer_unref(c->transfer);
      break;
    case CMD_CLOSE_CLIENT:
      do_close_client(c->client);
      client_release(c->client);
      break;
    case CMD_FREE_CLIENT: do_free_client(c->client); break;
  }
  if (c->sync) {
    uv_timer_t *f = ms_alloc_zeroed(sizeof *f);
    uv_timer_init(ms_net_loop(), f);
    f->data = op;
    uv_close((uv_handle_t *)f, on_fence_closed);
    return;
  }
  ms_net_op_done(op, 0);
}
static void submit(CmdKind kind, MsCurlTransfer *t, MsCurlClient *client, bool sync) {
  CurlOp *c = ms_net_op_new(sizeof *c, curl_op_start, NULL, NULL);
  c->kind = kind;
  c->transfer = t;
  c->client = client;
  c->sync = sync;
  if (sync)
    ms_net_run_sync(&c->op);
  else
    ms_net_post(&c->op);
}
static void share_lock(CURL *h, curl_lock_data d, curl_lock_access a, void *u) {
  (void)h;
  (void)a;
  uv_mutex_lock(&((MsCurlClient *)u)->share_locks[d]);
}
static void share_unlock(CURL *h, curl_lock_data d, void *u) {
  (void)h;
  uv_mutex_unlock(&((MsCurlClient *)u)->share_locks[d]);
}
static MsCurlClient *client_retain(MsCurlClient *c) {
  atomic_fetch_add(&c->refs, 1);
  return c;
}
static void client_release(MsCurlClient *c) {
  if (c != NULL && atomic_fetch_sub(&c->refs, 1) == 1) submit(CMD_FREE_CLIENT, NULL, c, !ms_net_on_loop_thread());
}
static ClientHandle *client_cell(const MsObj *obj) { return (ClientHandle *)(void *)(uintptr_t)obj; }
static void client_drop(MsObj *obj) {
  ClientHandle *cell = (ClientHandle *)(void *)obj;
  atomic_fetch_sub(&cell->client->handles, 1);
  client_release(cell->client);
  ms_net_filter_release(cell->filter);
  ms_free(cell);
}
static MsObj *client_handle_new(MsCurlClient *client, MsNetFilter *filter) {
  ClientHandle *cell = ms_alloc_zeroed(sizeof *cell);
  cell->header.drop = client_drop;
  cell->client = client_retain(client);
  cell->filter = ms_net_filter_retain(filter);
  atomic_fetch_add(&client->handles, 1);
  return &cell->header;
}
bool ms_http_client_handle_closed(const MsObj *h) {
  MsCurlClient *c = client_cell(h)->client;
  return atomic_load(&c->closed) || atomic_load(&c->handles) <= 1;
}
void msstd_http_client_close(const MsObj *c) {
  MsCurlClient *cl = client_cell(c)->client;
  atomic_store(&cl->closed, true);
  submit(CMD_CLOSE_CLIENT, NULL, client_retain(cl), false);
}
MsObj *msstd_http_client_share(const MsObj *c) {
  return client_handle_new(client_cell(c)->client, client_cell(c)->filter);
}

uint8_t msstd_curl_client_open(const MsObj *net, uint8_t lim_red, int64_t max_red, uint8_t lim_idle, int64_t max_idle,
                               int64_t max_hdr, uint8_t exp_idle, int64_t idle_ns, uint8_t decomp, uint8_t cookies,
                               const MsString *roots, const MsString *cert, const MsString *key, MsObj **out,
                               MsString *err) {
  *out = NULL;
  *err = ms_string_empty();
  MsCurlClient *c = ms_alloc_zeroed(sizeof *c);
  atomic_init(&c->refs, 1);
  c->limit_redirects = lim_red != 0;
  c->max_redirects = max_red;
  c->max_header_bytes = max_hdr != 0 ? (size_t)max_hdr : (size_t)DEFAULT_MAX_HEADER_BYTES;
  c->expire_idle = exp_idle != 0;
  c->idle_timeout_ns = idle_ns;
  c->decompress = decomp != 0;
  c->cookies = cookies != 0;
  c->roots = ms_string_clone(roots);
  c->cert = ms_string_clone(cert);
  c->key = ms_string_clone(key);
  c->multi = curl_multi_init();
  if (lim_idle != 0 && max_idle > 0) curl_multi_setopt(c->multi, CURLMOPT_MAXCONNECTS, (long)max_idle);
  for (size_t i = 0; i < CURL_LOCK_DATA_LAST; i++) (void)uv_mutex_init(&c->share_locks[i]);
  c->share = curl_share_init();
  curl_share_setopt(c->share, CURLSHOPT_LOCKFUNC, share_lock);
  curl_share_setopt(c->share, CURLSHOPT_UNLOCKFUNC, share_unlock);
  curl_share_setopt(c->share, CURLSHOPT_USERDATA, c);
  curl_share_setopt(c->share, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
  curl_share_setopt(c->share, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
  if (c->cookies) curl_share_setopt(c->share, CURLSHOPT_SHARE, CURL_LOCK_DATA_COOKIE);
  MsNetFilter *f = ms_net_network_filter(net);
  MsObj *handle = client_handle_new(c, f), *owned = client_handle_new(c, f);
  ms_net_filter_release(f);
  client_release(c);
  if (!ms_net_network_adopt_client(net, owned)) {
    msstd_http_client_close(handle);
    owned->drop(owned);
    handle->drop(handle);
    return MS_STATUS_CLOSED;
  }
  client_cell(handle)->adopted = owned;
  *out = handle;
  return MS_STATUS_OK;
}
void msstd_curl_client_detach(const MsObj *net, const MsObj *c) {
  ClientHandle *cell = client_cell(c);
  if (cell->adopted != NULL) {
    MsObj *a = cell->adopted;
    cell->adopted = NULL;
    ms_net_network_forget_client(net, a);
  }
}
uint8_t msstd_curl_client_is_closed(const MsObj *c) { return atomic_load(&client_cell(c)->client->closed) ? 1 : 0; }
uint8_t msstd_curl_client_host_allowed(const MsObj *c, const MsString *fh, uint8_t is_ip, uint8_t v6,
                                       const MsBytes *ip_b) {
  uint8_t b[16] = {0};
  if (ip_b != NULL && ip_b->len > 0) memcpy(b, ip_b->ptr, ip_b->len < 16 ? ip_b->len : 16);
  return ms_net_filter_host_allowed(client_cell(c)->filter, ms_string_span(fh), is_ip != 0, v6, b) ? 1 : 0;
}
int64_t msstd_curl_client_max_redirects(const MsObj *c) {
  const MsCurlClient *cl = client_cell(c)->client;
  return cl->limit_redirects ? cl->max_redirects : -1;
}
uint8_t msstd_curl_client_decompress(const MsObj *c) { return client_cell(c)->client->decompress ? 1 : 0; }

static MsString static_text(const char *t) { return ms_string_from_span(ms_span_of_text(t)); }
static MsString os_text(long eno) {
  MsStrBuild t = ms_strbuild_new(), lo = ms_strbuild_new();
  ms_os_error_text((int)eno, &t);
  MsString raw = ms_strbuild_finish(&t);
  ms_strbuild_free(&t);
  MsSpan s = ms_string_span(&raw);
  ms_strbuild_append_byte(&lo, s.len > 0 ? ms_ascii_to_lower(s.ptr[0]) : 0);
  if (s.len > 1) ms_strbuild_append(&lo, ms_span_of(s.ptr + 1, s.len - 1));
  ms_string_release(&raw);
  MsString out = ms_strbuild_finish(&lo);
  ms_strbuild_free(&lo);
  return out;
}
static uint8_t transfer_outcome(MsCurlTransfer *t, MsString *err) {
  if (t->abort_text != NULL) {
    *err = static_text(t->abort_text);
    return t->abort_status;
  }
  if (atomic_load(&t->client->closed)) return MS_STATUS_CLOSED;
  if (t->result == CURLE_OK) return MS_STATUS_OK;
  if (t->result == CURLE_OPERATION_TIMEDOUT) return MS_STATUS_TIMED_OUT;
  if (t->result == CURLE_COULDNT_RESOLVE_HOST) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "cannot resolve host \"");
    ms_strbuild_append_string(&text, &t->host);
    ms_strbuild_append_byte(&text, '"');
    *err = ms_strbuild_finish(&text);
    ms_strbuild_free(&text);
    return MS_STATUS_FAILED;
  }
  if (t->result == CURLE_COULDNT_CONNECT) {
    *err = (t->os_errno == ECONNREFUSED || t->os_errno == 0) ? static_text("connection refused") : os_text(t->os_errno);
    return MS_STATUS_FAILED;
  }
  if (t->result == CURLE_GOT_NOTHING || t->result == CURLE_PARTIAL_FILE) {
    *err = static_text("connection closed before the exchange completed");
    return MS_STATUS_FAILED;
  }
  if ((t->result == CURLE_SEND_ERROR || t->result == CURLE_RECV_ERROR) && t->os_errno == ECONNRESET) {
    *err = static_text("connection reset by peer");
    return MS_STATUS_FAILED;
  }
  *err = static_text(t->error[0] != '\0' ? t->error : curl_easy_strerror(t->result));
  return MS_STATUS_FAILED;
}
static bool wait_change(MsCurlTransfer *t) {
  if (ms_sched_can_park()) {
    const uint64_t tok = ms_token_new(MS_TOKEN_REMOTE);
    if (tok != 0) {
      t->waiter = tok;
      uv_mutex_unlock(&t->lock);
      uint64_t v = 0;
      uint32_t r = 0;
      (void)ms_token_park(tok, -1, &v, &r);
      uv_mutex_lock(&t->lock);
      t->waiter = 0;
      (void)ms_token_free(tok);
      return (r & MS_WAIT_CANCELLED) != 0;
    }
  }
  t->plain_waiter = true;
  uv_cond_wait(&t->cond, &t->lock);
  t->plain_waiter = false;
  return false;
}
static void transfer_close_sync(MsCurlTransfer *t) {
  uv_mutex_lock(&t->lock);
  const bool running = !t->done;
  uv_mutex_unlock(&t->lock);
  if (running) {
    atomic_fetch_add(&t->refs, 1);
    submit(CMD_CANCEL, t, NULL, true);
  }
}
static void transfer_handle_drop(MsObj *obj) {
  msstd_curl_transfer_close(obj);
  ms_free(obj);
}
static char *cstr_copy(MsSpan s) {
  char *c = ms_alloc_zeroed(s.len + 1);
  if (s.len > 0) __builtin_memcpy(c, s.ptr, s.len);
  return c;
}

static void configure_easy(MsCurlTransfer *t, const MsString *method_s, const MsString *url_s, const MsList *hdrs,
                           const MsBytes *body_b, bool send_body, bool has_dl, int64_t dl) {
  const MsCurlClient *cl = t->client;
  CURL *e = t->easy;
  char *url = cstr_copy(ms_string_span(url_s)), *method = cstr_copy(ms_string_span(method_s));
  curl_easy_setopt(e, CURLOPT_URL, url);
  curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(e, CURLOPT_PATH_AS_IS, 1L);
  curl_easy_setopt(e, CURLOPT_PROXY, "");
  curl_easy_setopt(e, CURLOPT_PROTOCOLS_STR, "http,https");
  curl_easy_setopt(e, CURLOPT_HTTP_CONTENT_DECODING, 0L);
  curl_easy_setopt(e, CURLOPT_TCP_KEEPALIVE, 1L);
  curl_easy_setopt(e, CURLOPT_HEADERFUNCTION, on_header);
  curl_easy_setopt(e, CURLOPT_HEADERDATA, t);
  curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, on_body);
  curl_easy_setopt(e, CURLOPT_WRITEDATA, t);
  curl_easy_setopt(e, CURLOPT_ERRORBUFFER, t->error);
  curl_easy_setopt(e, CURLOPT_SHARE, cl->share);
  curl_easy_setopt(e, CURLOPT_PRIVATE, t);
  if (t->filter != NULL) {
    curl_easy_setopt(e, CURLOPT_PREREQFUNCTION, on_connected);
    curl_easy_setopt(e, CURLOPT_PREREQDATA, t);
  }
  if (cl->expire_idle) curl_easy_setopt(e, CURLOPT_MAXAGE_CONN, (long)((cl->idle_timeout_ns + 999999999) / 1000000000));
  if (cl->cookies) curl_easy_setopt(e, CURLOPT_COOKIEFILE, "");
  if (has_dl) {
    const int64_t left = (dl - ms_sys_monotonic_ns()) / 1000000;
    curl_easy_setopt(e, CURLOPT_TIMEOUT_MS, (long)(left < 1 ? 1 : left));
  }
  const MsSpan roots = ms_string_span(&cl->roots);
  if (roots.len > 0) {
    const struct curl_blob b = {(void *)(uintptr_t)roots.ptr, roots.len, CURL_BLOB_COPY};
    curl_easy_setopt(e, CURLOPT_CAINFO_BLOB, &b);
  }
#ifdef _WIN32
  else
    curl_easy_setopt(e, CURLOPT_SSL_OPTIONS, (long)CURLSSLOPT_NATIVE_CA);
#endif
  const MsSpan cert = ms_string_span(&cl->cert);
  if (cert.len > 0) {
    const MsSpan key = ms_string_span(&cl->key);
    const struct curl_blob cb = {(void *)(uintptr_t)cert.ptr, cert.len, CURL_BLOB_COPY},
                           kb = {(void *)(uintptr_t)key.ptr, key.len, CURL_BLOB_COPY};
    curl_easy_setopt(e, CURLOPT_SSLCERT_BLOB, &cb);
    curl_easy_setopt(e, CURLOPT_SSLCERTTYPE, "PEM");
    curl_easy_setopt(e, CURLOPT_SSLKEY_BLOB, &kb);
    curl_easy_setopt(e, CURLOPT_SSLKEYTYPE, "PEM");
  }
  const MsSpan ms = ms_string_span(method_s);
  if (ms_span_is_text(ms, "HEAD"))
    curl_easy_setopt(e, CURLOPT_NOBODY, 1L);
  else if (send_body) {
    t->request_body = ms_bytes_from_span(ms_bytes_span(body_b));
    curl_easy_setopt(e, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)t->request_body.len);
    curl_easy_setopt(e, CURLOPT_POSTFIELDS, t->request_body.len > 0 ? (const void *)t->request_body.ptr : "");
    curl_easy_setopt(e, CURLOPT_CUSTOMREQUEST, method);
  } else if (ms_span_is_text(ms, "GET"))
    curl_easy_setopt(e, CURLOPT_HTTPGET, 1L);
  else
    curl_easy_setopt(e, CURLOPT_CUSTOMREQUEST, method);
  const MsString *lines = (const MsString *)(const void *)hdrs->ptr;
  for (size_t i = 0; i < hdrs->len; i++) {
    char *line = cstr_copy(ms_string_span(&lines[i]));
    t->request_fields = curl_slist_append(t->request_fields, line);
    ms_free(line);
  }
  curl_easy_setopt(e, CURLOPT_HTTPHEADER, t->request_fields);
  ms_free(url);
  ms_free(method);
}
uint8_t msstd_curl_transfer_start(const MsObj *c, const MsString *method, const MsString *url, const MsString *host,
                                  const MsList *hdrs, const MsBytes *body, uint8_t send_body, uint8_t has_dl,
                                  int64_t dl, MsObj **out, MsString *err) {
  *out = NULL;
  *err = ms_string_empty();
  const ClientHandle *cell = client_cell(c);
  if (atomic_load(&cell->client->closed)) return MS_STATUS_CLOSED;
  MsCurlTransfer *t = ms_alloc_zeroed(sizeof *t);
  atomic_init(&t->refs, 1);
  t->client = client_retain(cell->client);
  t->filter = ms_net_filter_retain(cell->filter);
  t->easy = curl_easy_init();
  t->host = ms_string_clone(host);
  t->max_head_bytes = cell->client->max_header_bytes;
  (void)uv_mutex_init(&t->lock);
  (void)uv_cond_init(&t->cond);
  configure_easy(t, method, url, hdrs, body, send_body != 0, has_dl != 0, dl);
  atomic_fetch_add(&t->refs, 1);
  submit(CMD_START, t, NULL, false);
  uv_mutex_lock(&t->lock);
  while (!t->head_done && !t->done)
    if (wait_change(t)) {
      uv_mutex_unlock(&t->lock);
      transfer_close_sync(t);
      transfer_unref(t);
      return MS_STATUS_CLOSED;
    }
  const bool ready = t->head_done;
  MsString text = ms_string_empty();
  const uint8_t status = ready ? MS_STATUS_OK : transfer_outcome(t, &text);
  uv_mutex_unlock(&t->lock);
  if (!ready) {
    transfer_close_sync(t);
    transfer_unref(t);
    return ms_fail_finish_with(status == MS_STATUS_OK ? MS_STATUS_FAILED : status, &text, err);
  }
  TransferHandle *h = ms_alloc_zeroed(sizeof *h);
  h->header.drop = transfer_handle_drop;
  h->transfer = t;
  *out = &h->header;
  return MS_STATUS_OK;
}
void msstd_curl_transfer_head(const MsObj *obj, MsBytes *out) {
  const TransferHandle *h = (const TransferHandle *)(const void *)obj;
  if (h->transfer == NULL) {
    *out = (MsBytes){0};
    return;
  }
  uv_mutex_lock(&h->transfer->lock);
  *out = ms_bytes_from_span(ms_bytes_span(&h->transfer->head_raw));
  uv_mutex_unlock(&h->transfer->lock);
}
uint8_t msstd_curl_transfer_read(const MsObj *obj, int64_t max, MsBytes *out, MsString *err) {
  *out = (MsBytes){0};
  *err = ms_string_empty();
  if (max <= 0) return MS_STATUS_INVALID_INPUT;
  MsCurlTransfer *t = ((const TransferHandle *)(const void *)obj)->transfer;
  if (t == NULL) return MS_STATUS_CLOSED;
  const size_t limit = (size_t)max;
  uv_mutex_lock(&t->lock);
  for (;;) {
    const size_t avail = t->staged.len - t->staged_pos;
    if (avail > 0) {
      const size_t take = avail < limit ? avail : limit;
      __builtin_memcpy(ms_list_extend(out, 1, take), t->staged.ptr + t->staged_pos, take);
      t->staged_pos += take;
      if (t->staged_pos == t->staged.len)
        t->staged.len = t->staged_pos = 0;
      else if (t->staged_pos >= 65536 && t->staged_pos * 2 >= t->staged.len) {
        const size_t rem = t->staged.len - t->staged_pos;
        __builtin_memmove(t->staged.ptr, t->staged.ptr + t->staged_pos, rem);
        t->staged.len = rem;
        t->staged_pos = 0;
      }
      const bool resume = t->paused && (t->staged.len - t->staged_pos) < STAGE_HIGH / 2;
      t->paused = t->paused && !resume;
      uv_mutex_unlock(&t->lock);
      if (resume) {
        atomic_fetch_add(&t->refs, 1);
        submit(CMD_RESUME, t, NULL, false);
      }
      return MS_STATUS_OK;
    }
    if (t->done) {
      MsString text = ms_string_empty();
      const uint8_t status = transfer_outcome(t, &text);
      uv_mutex_unlock(&t->lock);
      return status == MS_STATUS_OK ? MS_STATUS_NONE : ms_fail_finish_with(status, &text, err);
    }
    if (wait_change(t)) {
      uv_mutex_unlock(&t->lock);
      msstd_curl_transfer_close(obj);
      return MS_STATUS_CLOSED;
    }
  }
}
void msstd_curl_transfer_discard(const MsObj *obj) {
  TransferHandle *h = (TransferHandle *)(uintptr_t)obj;
  MsCurlTransfer *t = h->transfer;
  if (t == NULL) return;
  h->transfer = NULL;
  uv_mutex_lock(&t->lock);
  t->discarding = true;
  const bool resume = t->paused;
  t->paused = false;
  t->staged.len = t->staged_pos = 0;
  uv_mutex_unlock(&t->lock);
  if (resume) {
    atomic_fetch_add(&t->refs, 1);
    submit(CMD_RESUME, t, NULL, false);
  }
  transfer_unref(t);
}
void msstd_curl_transfer_close(const MsObj *obj) {
  TransferHandle *h = (TransferHandle *)(uintptr_t)obj;
  if (h->transfer != NULL) {
    transfer_close_sync(h->transfer);
    transfer_unref(h->transfer);
    h->transfer = NULL;
  }
}
