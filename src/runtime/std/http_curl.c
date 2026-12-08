/* runtime/std/http_curl.c: dedicated libcurl/libuv engine thread and single-hop transfer handle.
 * Everything above one wire hop (URLs, redirects, header validation/canonicalization, gzip decoding)
 * lives in @std/internal/http_url.ms and @std/internal/http_client.ms. */
#define _POSIX_C_SOURCE 200809L

#include "runtime/std/http_curl.h"

#include <curl/curl.h>
#include <errno.h>
#include <stdatomic.h>
#include <uv.h>

#include "base/alloc.h"
#include "base/chars.h"
#include "base/ostext.h"
#include "base/strbuild.h"
#include "runtime/core/isolate.h"
#include "runtime/core/release.h"
#include "runtime/core/task.h"
#include "runtime/core/unwind.h"
#include "runtime/std/fail.h"
#include "runtime/std/net_filter.h"
#include "runtime/std/net_network.h"
#include "runtime/sys/sys.h"

enum {
  DEFAULT_MAX_HEADER_BYTES = 1 << 20,
  STAGE_HIGH = 256 * 1024,
  REDIRECT_SLURP = 2048
};

/* ---- mutex helpers shared with ws.ms ---- */

struct MsHttpMutex {
  uv_mutex_t mutex;
};

MsHttpMutex *ms_http_mutex_new(void) {
  MsHttpMutex *m = ms_alloc_zeroed(sizeof *m);
  (void)uv_mutex_init(&m->mutex);
  return m;
}

void ms_http_mutex_free(MsHttpMutex *m) {
  if (m != NULL) {
    uv_mutex_destroy(&m->mutex);
    ms_free(m);
  }
}

void ms_http_mutex_lock(MsHttpMutex *m) { uv_mutex_lock(&m->mutex); }
void ms_http_mutex_unlock(MsHttpMutex *m) { uv_mutex_unlock(&m->mutex); }

/* ---- client, transfer and engine records ---- */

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
  uv_timer_t *timer; /* engine thread only */
  MsList active;     /* of MsCurlTransfer *; engine thread only */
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

typedef enum CmdKind { CMD_START, CMD_RESUME, CMD_CANCEL, CMD_CLOSE_CLIENT, CMD_FREE_CLIENT, CMD_STOP } CmdKind;

typedef struct Done {
  uv_sem_t sem;
  uint64_t token;
} Done;

typedef struct Cmd {
  CmdKind kind;
  MsCurlTransfer *transfer;
  MsCurlClient *client;
  Done *done;
  struct Cmd *next;
} Cmd;

static struct {
  uv_once_t once;
  uv_mutex_t lock;
  uv_loop_t loop;
  uv_async_t async;
  uv_thread_t thread;
  Cmd *head, *tail;
} engine = {.once = UV_ONCE_INIT};

static bool engine_started;

typedef struct SockWatch {
  uv_poll_t poll;
  MsCurlClient *client;
} SockWatch;

typedef struct Fence {
  uv_timer_t timer;
  Done **waiters;
  size_t count;
} Fence;

static MsSpan trim_blanks(MsSpan s) {
  while (s.len > 0 && (s.ptr[0] == ' ' || s.ptr[0] == '\t')) { s = ms_span_of(s.ptr + 1, s.len - 1); }
  while (s.len > 0 &&
         (s.ptr[s.len - 1] == ' ' || s.ptr[s.len - 1] == '\t' || s.ptr[s.len - 1] == '\r' || s.ptr[s.len - 1] == '\n')) {
    s.len--;
  }
  return s;
}

static void append_head_record(MsBytes *buf, MsSpan line) {
  const uint32_t len = (uint32_t)line.len;
  uint8_t *dst = ms_list_extend(buf, 1, 4 + line.len);
  dst[0] = (uint8_t)(len >> 24);
  dst[1] = (uint8_t)(len >> 16);
  dst[2] = (uint8_t)(len >> 8);
  dst[3] = (uint8_t)len;
  if (line.len > 0) { __builtin_memcpy(dst + 4, line.ptr, line.len); }
}

static void client_release(MsCurlClient *client);

static void transfer_unref_with_client(MsCurlTransfer *t) {
  if (t == NULL || atomic_fetch_sub(&t->refs, 1) != 1) { return; }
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
  if (t->waiter != 0) {
    ms_token_post_remote(t->waiter, 1);
  } else if (t->plain_waiter) {
    uv_cond_signal(&t->cond);
  }
}

static void transfer_finished(MsCurlTransfer *t, CURLcode result) {
  long error_number = 0;
  (void)curl_easy_getinfo(t->easy, CURLINFO_OS_ERRNO, &error_number);
  uv_mutex_lock(&t->lock);
  t->os_errno = error_number;
  t->result = result;
  t->done = true;
  wake(t);
  uv_mutex_unlock(&t->lock);
}

/* ---- curl multi/easy callbacks (engine thread) ---- */

static void retire(MsCurlTransfer *t) {
  MsCurlClient *client = t->client;
  MsCurlTransfer **items = (MsCurlTransfer **)(void *)client->active.ptr;
  for (size_t i = 0; i < client->active.len; i++) {
    if (items[i] == t) {
      items[i] = items[--client->active.len];
      break;
    }
  }
  curl_multi_remove_handle(client->multi, t->easy);
  transfer_unref_with_client(t);
}

static void check_done(MsCurlClient *client) {
  int queued = 0;
  CURLMsg *msg = NULL;
  while ((msg = curl_multi_info_read(client->multi, &queued)) != NULL) {
    if (msg->msg != CURLMSG_DONE) { continue; }
    MsCurlTransfer *t = NULL;
    (void)curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, &t);
    if (t != NULL) {
      transfer_finished(t, msg->data.result);
      retire(t);
    }
  }
}

static void act(MsCurlClient *client, curl_socket_t socket, int flags) {
  int running = 0;
  (void)curl_multi_socket_action(client->multi, socket, flags, &running);
  check_done(client);
}

static void on_poll(uv_poll_t *poll, int status, int events) {
  SockWatch *w = (SockWatch *)poll;
  const int flags = status < 0 ? CURL_CSELECT_ERR
                               : ((events & UV_READABLE) != 0 ? CURL_CSELECT_IN : 0) |
                                     ((events & UV_WRITABLE) != 0 ? CURL_CSELECT_OUT : 0);
  uv_os_fd_t fd = 0;
  (void)uv_fileno((uv_handle_t *)poll, &fd);
  act(w->client, (curl_socket_t)fd, flags);
}

static void on_handle_freed(uv_handle_t *handle) { ms_free(handle); }

static int on_socket(CURL *easy, curl_socket_t socket, int what, void *user, void *socket_data) {
  (void)easy;
  MsCurlClient *client = user;
  SockWatch *w = socket_data;
  if (what == CURL_POLL_REMOVE) {
    if (w != NULL) {
      uv_poll_stop(&w->poll);
      uv_close((uv_handle_t *)&w->poll, on_handle_freed);
      (void)curl_multi_assign(client->multi, socket, NULL);
    }
    return 0;
  }
  if (w == NULL) {
    w = ms_alloc_zeroed(sizeof *w);
    w->client = client;
    if (uv_poll_init_socket(&engine.loop, &w->poll, socket) != 0) { ms_free(w); return -1; }
    (void)curl_multi_assign(client->multi, socket, w);
  }
  const int events = (what == CURL_POLL_IN || what == CURL_POLL_INOUT ? UV_READABLE : 0) |
                     (what == CURL_POLL_OUT || what == CURL_POLL_INOUT ? UV_WRITABLE : 0);
  return uv_poll_start(&w->poll, events, on_poll) == 0 ? 0 : -1;
}

static void on_timer_fired(uv_timer_t *timer) { act(timer->data, CURL_SOCKET_TIMEOUT, 0); }

static int on_timeout(CURLM *multi, long timeout_ms, void *user) {
  (void)multi;
  MsCurlClient *client = user;
  if (timeout_ms < 0) { uv_timer_stop(client->timer); }
  else { uv_timer_start(client->timer, on_timer_fired, (uint64_t)timeout_ms, 0); }
  return 0;
}

static size_t on_header(char *buffer, size_t size, size_t count, void *user) {
  MsCurlTransfer *t = user;
  const size_t whole = size * count;
  uv_mutex_lock(&t->lock);
  size_t taken = whole;
  if (!t->head_done) {
    t->head_bytes += whole;
    const MsSpan line = trim_blanks(ms_span_of((const uint8_t *)buffer, whole));
    if (line.len >= 5 && __builtin_memcmp(line.ptr, "HTTP/", 5) == 0) {
      t->head_raw.len = 0;
      t->head_bytes = 0;
      t->head_1xx = false;
      size_t space = 0;
      while (space < line.len && line.ptr[space] != ' ') { space++; }
      uint16_t code = 0;
      size_t digits = 0;
      while (space + 1 + digits < line.len && line.ptr[space + 1 + digits] >= '0' &&
             line.ptr[space + 1 + digits] <= '9') {
        code = (uint16_t)(code * 10 + (line.ptr[space + 1 + digits] - '0'));
        digits++;
      }
      const size_t after = space + 1 + digits;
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
      if (t->head_1xx) { t->head_raw.len = 0; }
      else { t->head_done = true; wake(t); }
    } else {
      append_head_record(&t->head_raw, line);
    }
  }
  uv_mutex_unlock(&t->lock);
  return taken;
}

static size_t on_body(char *buffer, size_t size, size_t count, void *user) {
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
    __builtin_memcpy(ms_list_extend(&t->staged, 1, whole), buffer, whole);
    wake(t);
  }
  uv_mutex_unlock(&t->lock);
  return taken;
}

static int on_connected(void *data, char *remote, char *local, int remote_port, int local_port) {
  (void)local;
  (void)local_port;
  const MsCurlTransfer *t = data;
  union {
    struct sockaddr_in v4;
    struct sockaddr_in6 v6;
  } addr;
  const bool known =
      uv_ip4_addr(remote, remote_port, &addr.v4) == 0 || uv_ip6_addr(remote, remote_port, &addr.v6) == 0;
  return known && ms_net_filter_address_allowed(t->filter, (const struct sockaddr *)(const void *)&addr)
             ? CURL_PREREQFUNC_OK
             : CURL_PREREQFUNC_ABORT;
}

/* ---- engine command loop & fence ---- */

static bool is_active(const MsCurlTransfer *t) {
  const MsCurlTransfer *const *items = (const MsCurlTransfer *const *)(const void *)t->client->active.ptr;
  for (size_t i = 0; i < t->client->active.len; i++) {
    if (items[i] == t) { return true; }
  }
  return false;
}

static void end_transfer(MsCurlTransfer *t, CURLcode result) {
  transfer_finished(t, result);
  retire(t);
}

static void do_start(MsCurlTransfer *t) {
  MsCurlClient *client = t->client;
  if (atomic_load(&client->closed)) {
    transfer_finished(t, CURLE_ABORTED_BY_CALLBACK);
    transfer_unref_with_client(t);
    return;
  }
  if (client->timer == NULL) {
    uv_timer_t *timer = ms_alloc_zeroed(sizeof *timer);
    uv_timer_init(&engine.loop, timer);
    timer->data = client;
    client->timer = timer;
    curl_multi_setopt(client->multi, CURLMOPT_SOCKETFUNCTION, on_socket);
    curl_multi_setopt(client->multi, CURLMOPT_SOCKETDATA, client);
    curl_multi_setopt(client->multi, CURLMOPT_TIMERFUNCTION, on_timeout);
    curl_multi_setopt(client->multi, CURLMOPT_TIMERDATA, client);
  }
  ms_list_push(&client->active, sizeof t, &t);
  curl_multi_add_handle(client->multi, t->easy);
  act(client, CURL_SOCKET_TIMEOUT, 0);
}

static void do_close_client(MsCurlClient *client) {
  while (client->active.len > 0) {
    end_transfer(((MsCurlTransfer **)(void *)client->active.ptr)[client->active.len - 1], CURLE_ABORTED_BY_CALLBACK);
  }
}

static void do_free_client(MsCurlClient *client) {
  do_close_client(client);
  curl_multi_cleanup(client->multi);
  curl_share_cleanup(client->share);
  for (size_t i = 0; i < CURL_LOCK_DATA_LAST; i++) { uv_mutex_destroy(&client->share_locks[i]); }
  if (client->timer != NULL) { uv_close((uv_handle_t *)client->timer, on_handle_freed); }
  ms_list_free(&client->active);
  ms_string_release(&client->roots);
  ms_string_release(&client->cert);
  ms_string_release(&client->key);
  ms_free(client);
}

static void run_cmd(Cmd *cmd) {
  switch (cmd->kind) {
  case CMD_START: do_start(cmd->transfer); break;
  case CMD_RESUME:
    if (is_active(cmd->transfer)) {
      (void)curl_easy_pause(cmd->transfer->easy, CURLPAUSE_CONT);
      act(cmd->transfer->client, CURL_SOCKET_TIMEOUT, 0);
    }
    transfer_unref_with_client(cmd->transfer);
    break;
  case CMD_CANCEL:
    if (is_active(cmd->transfer)) { end_transfer(cmd->transfer, CURLE_ABORTED_BY_CALLBACK); }
    transfer_unref_with_client(cmd->transfer);
    break;
  case CMD_CLOSE_CLIENT: do_close_client(cmd->client); break;
  case CMD_FREE_CLIENT: do_free_client(cmd->client); break;
  case CMD_STOP: uv_close((uv_handle_t *)&engine.async, NULL); uv_stop(&engine.loop); break;
  }
}

static void on_fence_closed(uv_handle_t *handle) {
  Fence *fence = (Fence *)handle;
  for (size_t i = 0; i < fence->count; i++) {
    const uint64_t token = fence->waiters[i]->token;
    if (token != 0) { ms_token_post_remote(token, 0); } else { uv_sem_post(&fence->waiters[i]->sem); }
  }
  ms_free(fence->waiters);
  ms_free(fence);
}

static void on_async(uv_async_t *async) {
  (void)async;
  Fence *fence = NULL;
  for (;;) {
    uv_mutex_lock(&engine.lock);
    Cmd *cmd = engine.head;
    if (cmd != NULL) {
      engine.head = cmd->next;
      if (engine.head == NULL) { engine.tail = NULL; }
    }
    uv_mutex_unlock(&engine.lock);
    if (cmd == NULL) { return; }
    if (cmd->done != NULL) {
      if (fence == NULL) {
        fence = ms_alloc_zeroed(sizeof *fence);
        uv_timer_init(&engine.loop, &fence->timer);
        uv_close((uv_handle_t *)&fence->timer, on_fence_closed);
      }
      fence->waiters = ms_realloc(fence->waiters, (fence->count + 1) * sizeof *fence->waiters);
      fence->waiters[fence->count++] = cmd->done;
    }
    run_cmd(cmd);
    ms_free(cmd);
  }
}

static void engine_main(void *unused) { (void)unused; (void)uv_run(&engine.loop, UV_RUN_DEFAULT); }

static void engine_init(void) {
  engine_started = true;
  ms_release_at_exit(ms_http_engine_release_all);
  (void)uv_mutex_init(&engine.lock);
  (void)uv_loop_init(&engine.loop);
  (void)uv_async_init(&engine.loop, &engine.async, on_async);
  (void)uv_thread_create(&engine.thread, engine_main, NULL);
}

static void submit(CmdKind kind, MsCurlTransfer *transfer, MsCurlClient *client, Done *done) {
  uv_once(&engine.once, engine_init);
  Cmd *cmd = ms_alloc_zeroed(sizeof *cmd);
  *cmd = (Cmd){.kind = kind, .transfer = transfer, .client = client, .done = done};
  uv_mutex_lock(&engine.lock);
  if (engine.tail != NULL) { engine.tail->next = cmd; } else { engine.head = cmd; }
  engine.tail = cmd;
  uv_mutex_unlock(&engine.lock);
  (void)uv_async_send(&engine.async);
}

static void submit_and_wait(CmdKind kind, MsCurlTransfer *transfer, MsCurlClient *client) {
  Done done = {.token = ms_sched_can_park() ? ms_token_new(MS_TOKEN_REMOTE) : 0};
  if (done.token == 0) { (void)uv_sem_init(&done.sem, 0); }
  submit(kind, transfer, client, &done);
  if (done.token != 0) {
    uint64_t value = 0;
    uint32_t result = 0;
    ms_shield_enter();
    while (ms_token_park(done.token, -1, &value, &result) == MS_TOKEN_OK && result != 0) {}
    ms_shield_exit();
    (void)ms_token_free(done.token);
  } else {
    uv_sem_wait(&done.sem);
    uv_sem_destroy(&done.sem);
  }
}

void ms_http_engine_release_all(void) {
  if (!engine_started) { return; }
  engine_started = false;
  submit(CMD_STOP, NULL, NULL, NULL);
  (void)uv_thread_join(&engine.thread);
  (void)uv_run(&engine.loop, UV_RUN_NOWAIT);
  (void)uv_loop_close(&engine.loop);
  uv_mutex_destroy(&engine.lock);
}

/* ---- client handles and Network integration ---- */

static void share_lock(CURL *h, curl_lock_data d, curl_lock_access a, void *u) {
  (void)h; (void)a;
  uv_mutex_lock(&((MsCurlClient *)u)->share_locks[d]);
}

static void share_unlock(CURL *h, curl_lock_data d, void *u) {
  (void)h;
  uv_mutex_unlock(&((MsCurlClient *)u)->share_locks[d]);
}

static MsCurlClient *client_retain(MsCurlClient *c) { atomic_fetch_add(&c->refs, 1); return c; }

static void client_release(MsCurlClient *client) {
  if (client == NULL || atomic_fetch_sub(&client->refs, 1) != 1) { return; }
  uv_once(&engine.once, engine_init);
  const uv_thread_t self = uv_thread_self();
  if (uv_thread_equal(&self, &engine.thread)) { submit(CMD_FREE_CLIENT, NULL, client, NULL); }
  else { submit_and_wait(CMD_FREE_CLIENT, NULL, client); }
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

bool ms_http_client_handle_closed(const MsObj *handle) {
  MsCurlClient *client = client_cell(handle)->client;
  return atomic_load(&client->closed) || atomic_load(&client->handles) <= 1;
}

void msstd_http_client_close(const MsObj *c) {
  MsCurlClient *client = client_cell(c)->client;
  atomic_store(&client->closed, true);
  submit(CMD_CLOSE_CLIENT, NULL, client, NULL);
}

MsObj *msstd_http_client_share(const MsObj *c) {
  const ClientHandle *cell = client_cell(c);
  return client_handle_new(cell->client, cell->filter);
}

uint8_t msstd_curl_client_open(const MsObj *net, uint8_t limit_redirects, int64_t max_redirects, uint8_t limit_idle,
                               int64_t max_idle, int64_t max_header_bytes, uint8_t expire_idle, int64_t idle_timeout_ns,
                               uint8_t decompress, uint8_t cookies, const MsString *roots_pem,
                               const MsString *cert_pem, const MsString *key_pem, MsObj **out, MsString *err) {
  *out = NULL;
  *err = ms_string_empty();
  MsCurlClient *client = ms_alloc_zeroed(sizeof *client);
  atomic_init(&client->refs, 1);
  client->limit_redirects = limit_redirects != 0;
  client->max_redirects = max_redirects;
  client->max_header_bytes = max_header_bytes != 0 ? (size_t)max_header_bytes : (size_t)DEFAULT_MAX_HEADER_BYTES;
  client->expire_idle = expire_idle != 0;
  client->idle_timeout_ns = idle_timeout_ns;
  client->decompress = decompress != 0;
  client->cookies = cookies != 0;
  client->roots = ms_string_clone(roots_pem);
  client->cert = ms_string_clone(cert_pem);
  client->key = ms_string_clone(key_pem);
  client->multi = curl_multi_init();
  if (limit_idle != 0 && max_idle > 0) { curl_multi_setopt(client->multi, CURLMOPT_MAXCONNECTS, (long)max_idle); }
  for (size_t i = 0; i < CURL_LOCK_DATA_LAST; i++) { (void)uv_mutex_init(&client->share_locks[i]); }
  client->share = curl_share_init();
  curl_share_setopt(client->share, CURLSHOPT_LOCKFUNC, share_lock);
  curl_share_setopt(client->share, CURLSHOPT_UNLOCKFUNC, share_unlock);
  curl_share_setopt(client->share, CURLSHOPT_USERDATA, client);
  curl_share_setopt(client->share, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
  curl_share_setopt(client->share, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
  if (client->cookies) { curl_share_setopt(client->share, CURLSHOPT_SHARE, CURL_LOCK_DATA_COOKIE); }
  MsNetFilter *filter = ms_net_network_filter(net);
  MsObj *handle = client_handle_new(client, filter);
  MsObj *owned = client_handle_new(client, filter);
  ms_net_filter_release(filter);
  client_release(client);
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
    MsObj *adopted = cell->adopted;
    cell->adopted = NULL;
    ms_net_network_forget_client(net, adopted);
  }
}

uint8_t msstd_curl_client_is_closed(const MsObj *c) { return atomic_load(&client_cell(c)->client->closed) ? 1 : 0; }
uint8_t msstd_curl_client_host_allowed(const MsObj *c, const MsString *host) {
  return ms_net_filter_host_allowed(client_cell(c)->filter, ms_string_span(host)) ? 1 : 0;
}
int64_t msstd_curl_client_max_redirects(const MsObj *c) {
  const MsCurlClient *cl = client_cell(c)->client;
  return cl->limit_redirects ? cl->max_redirects : -1;
}
uint8_t msstd_curl_client_decompress(const MsObj *c) { return client_cell(c)->client->decompress ? 1 : 0; }

/* ---- transfer errors, setup and reads ---- */

static MsString static_text(const char *text) { return ms_string_from_span(ms_span_of_text(text)); }

static MsString os_text(long error_number) {
  MsStrBuild text = ms_strbuild_new(), lower = ms_strbuild_new();
  ms_os_error_text((int)error_number, &text);
  MsString raw = ms_strbuild_finish(&text);
  ms_strbuild_free(&text);
  MsSpan span = ms_string_span(&raw);
  ms_strbuild_append_byte(&lower, span.len > 0 ? ms_ascii_to_lower(span.ptr[0]) : 0);
  if (span.len > 1) { ms_strbuild_append(&lower, ms_span_of(span.ptr + 1, span.len - 1)); }
  ms_string_release(&raw);
  MsString out = ms_strbuild_finish(&lower);
  ms_strbuild_free(&lower);
  return out;
}

static uint8_t transfer_outcome(MsCurlTransfer *t, MsString *err) {
  if (t->abort_text != NULL) { *err = static_text(t->abort_text); return t->abort_status; }
  if (atomic_load(&t->client->closed)) { return MS_STATUS_CLOSED; }
  if (t->result == CURLE_OK) { return MS_STATUS_OK; }
  if (t->result == CURLE_OPERATION_TIMEDOUT) { return MS_STATUS_TIMED_OUT; }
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
    const uint64_t token = ms_token_new(MS_TOKEN_REMOTE);
    if (token != 0) {
      t->waiter = token;
      uv_mutex_unlock(&t->lock);
      uint64_t value = 0;
      uint32_t result = 0;
      (void)ms_token_park(token, -1, &value, &result);
      uv_mutex_lock(&t->lock);
      t->waiter = 0;
      (void)ms_token_free(token);
      return (result & MS_WAIT_CANCELLED) != 0;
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
    submit_and_wait(CMD_CANCEL, t, NULL);
  }
}

static void transfer_handle_drop(MsObj *obj) {
  msstd_curl_transfer_close(obj);
  ms_free(obj);
}

static char *cstr_copy(MsSpan span) {
  char *copy = ms_alloc_zeroed(span.len + 1);
  if (span.len > 0) { __builtin_memcpy(copy, span.ptr, span.len); }
  return copy;
}

static void configure_easy(MsCurlTransfer *t, const MsString *method_s, const MsString *url_s,
                           const MsList *header_lines, const MsBytes *body_b, bool send_body, bool has_deadline,
                           int64_t deadline_ns) {
  const MsCurlClient *client = t->client;
  CURL *easy = t->easy;
  char *url = cstr_copy(ms_string_span(url_s));
  char *method = cstr_copy(ms_string_span(method_s));
  curl_easy_setopt(easy, CURLOPT_URL, url);
  curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(easy, CURLOPT_PATH_AS_IS, 1L);
  curl_easy_setopt(easy, CURLOPT_PROXY, "");
  curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, "http,https");
  curl_easy_setopt(easy, CURLOPT_HTTP_CONTENT_DECODING, 0L);
  curl_easy_setopt(easy, CURLOPT_TCP_KEEPALIVE, 1L);
  curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, on_header);
  curl_easy_setopt(easy, CURLOPT_HEADERDATA, t);
  curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, on_body);
  curl_easy_setopt(easy, CURLOPT_WRITEDATA, t);
  curl_easy_setopt(easy, CURLOPT_ERRORBUFFER, t->error);
  curl_easy_setopt(easy, CURLOPT_SHARE, client->share);
  curl_easy_setopt(easy, CURLOPT_PRIVATE, t);
  if (t->filter != NULL) {
    curl_easy_setopt(easy, CURLOPT_PREREQFUNCTION, on_connected);
    curl_easy_setopt(easy, CURLOPT_PREREQDATA, t);
  }
  if (client->expire_idle) {
    curl_easy_setopt(easy, CURLOPT_MAXAGE_CONN, (long)((client->idle_timeout_ns + 999999999) / 1000000000));
  }
  if (client->cookies) { curl_easy_setopt(easy, CURLOPT_COOKIEFILE, ""); }
  if (has_deadline) {
    const int64_t left = (deadline_ns - ms_sys_monotonic_ns()) / 1000000;
    curl_easy_setopt(easy, CURLOPT_TIMEOUT_MS, (long)(left < 1 ? 1 : left));
  }
  const MsSpan roots = ms_string_span(&client->roots);
  if (roots.len > 0) {
    const struct curl_blob blob = {(void *)(uintptr_t)roots.ptr, roots.len, CURL_BLOB_COPY};
    curl_easy_setopt(easy, CURLOPT_CAINFO_BLOB, &blob);
  }
#ifdef _WIN32
  else { curl_easy_setopt(easy, CURLOPT_SSL_OPTIONS, (long)CURLSSLOPT_NATIVE_CA); }
#endif
  const MsSpan cert = ms_string_span(&client->cert);
  if (cert.len > 0) {
    const MsSpan key = ms_string_span(&client->key);
    const struct curl_blob cb = {(void *)(uintptr_t)cert.ptr, cert.len, CURL_BLOB_COPY};
    const struct curl_blob kb = {(void *)(uintptr_t)key.ptr, key.len, CURL_BLOB_COPY};
    curl_easy_setopt(easy, CURLOPT_SSLCERT_BLOB, &cb);
    curl_easy_setopt(easy, CURLOPT_SSLCERTTYPE, "PEM");
    curl_easy_setopt(easy, CURLOPT_SSLKEY_BLOB, &kb);
    curl_easy_setopt(easy, CURLOPT_SSLKEYTYPE, "PEM");
  }
  const MsSpan method_span = ms_string_span(method_s);
  if (ms_span_is_text(method_span, "HEAD")) {
    curl_easy_setopt(easy, CURLOPT_NOBODY, 1L);
  } else if (send_body) {
    t->request_body = ms_bytes_from_span(ms_bytes_span(body_b));
    curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)t->request_body.len);
    curl_easy_setopt(easy, CURLOPT_POSTFIELDS, t->request_body.len > 0 ? (const void *)t->request_body.ptr : "");
    curl_easy_setopt(easy, CURLOPT_CUSTOMREQUEST, method);
  } else if (ms_span_is_text(method_span, "GET")) {
    curl_easy_setopt(easy, CURLOPT_HTTPGET, 1L);
  } else {
    curl_easy_setopt(easy, CURLOPT_CUSTOMREQUEST, method);
  }
  const MsString *lines = (const MsString *)(const void *)header_lines->ptr;
  for (size_t i = 0; i < header_lines->len; i++) {
    char *line = cstr_copy(ms_string_span(&lines[i]));
    t->request_fields = curl_slist_append(t->request_fields, line);
    ms_free(line);
  }
  curl_easy_setopt(easy, CURLOPT_HTTPHEADER, t->request_fields);
  ms_free(url);
  ms_free(method);
}

uint8_t msstd_curl_transfer_start(const MsObj *c, const MsString *method, const MsString *url, const MsString *host,
                                  const MsList *header_lines, const MsBytes *body, uint8_t send_body,
                                  uint8_t has_deadline, int64_t deadline_ns, MsObj **out, MsString *err) {
  *out = NULL;
  *err = ms_string_empty();
  const ClientHandle *cell = client_cell(c);
  if (atomic_load(&cell->client->closed)) { return MS_STATUS_CLOSED; }
  MsCurlTransfer *t = ms_alloc_zeroed(sizeof *t);
  atomic_init(&t->refs, 1);
  t->client = client_retain(cell->client);
  t->filter = ms_net_filter_retain(cell->filter);
  t->easy = curl_easy_init();
  t->host = ms_string_clone(host);
  t->max_head_bytes = cell->client->max_header_bytes;
  (void)uv_mutex_init(&t->lock);
  (void)uv_cond_init(&t->cond);
  configure_easy(t, method, url, header_lines, body, send_body != 0, has_deadline != 0, deadline_ns);
  atomic_fetch_add(&t->refs, 1);
  submit(CMD_START, t, NULL, NULL);
  uv_mutex_lock(&t->lock);
  while (!t->head_done && !t->done) {
    if (wait_change(t)) {
      uv_mutex_unlock(&t->lock);
      transfer_close_sync(t);
      transfer_unref_with_client(t);
      return MS_STATUS_CLOSED;
    }
  }
  const bool ready = t->head_done;
  MsString text = ms_string_empty();
  const uint8_t status = ready ? MS_STATUS_OK : transfer_outcome(t, &text);
  uv_mutex_unlock(&t->lock);
  if (!ready) {
    transfer_close_sync(t);
    transfer_unref_with_client(t);
    return ms_fail_finish_with(status == MS_STATUS_OK ? MS_STATUS_FAILED : status, &text, err);
  }
  TransferHandle *handle = ms_alloc_zeroed(sizeof *handle);
  handle->header.drop = transfer_handle_drop;
  handle->transfer = t;
  *out = &handle->header;
  return MS_STATUS_OK;
}

void msstd_curl_transfer_head(const MsObj *obj, MsBytes *out) {
  const TransferHandle *h = (const TransferHandle *)(const void *)obj;
  if (h->transfer == NULL) { *out = (MsBytes){0}; return; }
  uv_mutex_lock(&h->transfer->lock);
  *out = ms_bytes_from_span(ms_bytes_span(&h->transfer->head_raw));
  uv_mutex_unlock(&h->transfer->lock);
}

uint8_t msstd_curl_transfer_read(const MsObj *obj, int64_t max, MsBytes *out, MsString *err) {
  *out = (MsBytes){0};
  *err = ms_string_empty();
  if (max <= 0) { return MS_STATUS_INVALID_INPUT; }
  MsCurlTransfer *t = ((const TransferHandle *)(const void *)obj)->transfer;
  if (t == NULL) { return MS_STATUS_CLOSED; }
  const size_t limit = (size_t)max;
  uv_mutex_lock(&t->lock);
  for (;;) {
    const size_t avail = t->staged.len - t->staged_pos;
    if (avail > 0) {
      const size_t take = avail < limit ? avail : limit;
      __builtin_memcpy(ms_list_extend(out, 1, take), t->staged.ptr + t->staged_pos, take);
      t->staged_pos += take;
      if (t->staged_pos == t->staged.len) {
        t->staged.len = 0;
        t->staged_pos = 0;
      } else if (t->staged_pos >= 65536 && t->staged_pos * 2 >= t->staged.len) {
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
        submit(CMD_RESUME, t, NULL, NULL);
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
  if (t == NULL) { return; }
  h->transfer = NULL;
  uv_mutex_lock(&t->lock);
  t->discarding = true;
  const bool resume = t->paused;
  t->paused = false;
  t->staged.len = 0;
  t->staged_pos = 0;
  uv_mutex_unlock(&t->lock);
  if (resume) {
    atomic_fetch_add(&t->refs, 1);
    submit(CMD_RESUME, t, NULL, NULL);
  }
  transfer_unref_with_client(t);
}

void msstd_curl_transfer_close(const MsObj *obj) {
  TransferHandle *h = (TransferHandle *)(uintptr_t)obj;
  if (h->transfer != NULL) {
    transfer_close_sync(h->transfer);
    transfer_unref_with_client(h->transfer);
    h->transfer = NULL;
  }
}
