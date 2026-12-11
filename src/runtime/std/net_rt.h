/* runtime/std/net_rt.h: internal declarations for consolidated @std/net, TLS, curl, and HTTP server C bridges. */
#ifndef MS_RUNTIME_STD_NET_RT_H
#define MS_RUNTIME_STD_NET_RT_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <uv.h>
#include "abi/err_text.h"
#include "abi/status.h"
#include "base/bytes.h"
#include "base/desc.h"
#include "base/list.h"
#include "base/safe.h"
#include "base/string.h"
#include "runtime/sys/spin.h"

typedef struct MsNetOp MsNetOp;
struct MsNetOp {
  MsNetOp *next;
  void (*start)(MsNetOp *);
  uint64_t token;
  uv_sem_t *sem;
  atomic_uint references;
  int status;
};
/* Socket results beside libuv's negative error codes. */
enum { MS_NET_CLOSED = -100000, MS_NET_TIMED_OUT = -100001, MS_NET_CANCELLED = -100002, MS_NET_ROUSED = -100003 };

MS_NODISCARD void *ms_net_op_new(size_t size, void (*start)(MsNetOp *));
void ms_net_run_sync(MsNetOp *op);
void ms_net_post(MsNetOp *op);
void ms_net_op_done(MsNetOp *op, int status);
uv_loop_t *ms_net_loop(void);
bool ms_net_on_loop_thread(void);
int64_t ms_net_timeout(uint8_t has_timeout, int64_t timeout);
int ms_net_resolve(const char *name, int family, uint16_t port, int64_t deadline, MsList *addresses);

typedef struct MsCidr {
  uint8_t v6, bits, b[16];
} MsCidr;
typedef struct MsNetFilter MsNetFilter;
MsNetFilter *ms_net_filter_narrow(MsNetFilter *base, const MsList *folded_hosts, const MsBytes *packed_cidrs);
MsNetFilter *ms_net_filter_retain(MsNetFilter *filter);
void ms_net_filter_release(MsNetFilter *filter);
bool ms_net_filter_host_allowed(const MsNetFilter *f, MsSpan folded_host, bool is_ip, uint8_t v6,
                                const uint8_t ip_b[16]);
bool ms_net_filter_ip_allowed(const MsNetFilter *f, uint8_t v6, const uint8_t b[16]);
bool ms_net_filter_address_allowed(const MsNetFilter *f, const struct sockaddr *address);

typedef struct MsNetTlsCtx MsNetTlsCtx;
typedef struct MsNetTls MsNetTls;
/* One TLS step: data moved, or the socket must become readable or writable first, or the session ended. */
typedef enum MsNetTlsStep {
  MS_NET_TLS_DONE = 1,
  MS_NET_TLS_WANT_READ = 0,
  MS_NET_TLS_WANT_WRITE = 2,
  MS_NET_TLS_ERROR = -1,
  MS_NET_TLS_CLOSED = -2
} MsNetTlsStep;
/* Context set-up used by tls.c: the options every context gets, the system roots, and the shared wrapper (which
 * releases `ssl_ctx` when it fails). */
void ms_net_tls_ctx_setup(void *ssl_ctx, uint8_t server);
int32_t ms_net_tls_ctx_system_roots(void *ssl_ctx);
MsNetTlsCtx *ms_net_tls_ctx_wrap(void *ssl_ctx, uint8_t has_alpn, uint8_t server, const uint8_t *alpn,
                                 int64_t alpn_len);
uint8_t ms_net_ssl_verified(const void *ssl);
void *ms_net_conn_ssl(const MsObj *h);
MsNetTlsCtx *ms_net_tls_ctx_retain(MsNetTlsCtx *ctx);
void ms_net_tls_ctx_release(MsNetTlsCtx *ctx);
void ms_net_tls_free(MsNetTls *tls);
MsNetTlsStep ms_net_tls_read(MsNetTls *tls, uint8_t *buffer, size_t capacity, size_t *count);
MsNetTlsStep ms_net_tls_write(MsNetTls *tls, const uint8_t *data, size_t length, size_t *count);
MsNetTlsStep ms_net_tls_shutdown(MsNetTls *tls);
MsSpan ms_net_tls_alpn(const MsNetTls *tls);

typedef enum MsNetKind { MS_NET_CONNECTION, MS_NET_LISTENER, MS_NET_DATAGRAM } MsNetKind;
/* A socket: a non-blocking OS socket that any task on any thread may use. An operation tries the call and, when the
 * socket would block, parks its task on that task's own reactor. `users` counts operations in progress; the socket
 * is closed by whichever of close and the last operation comes second, so no reactor still watches it. */
typedef struct MsNetCore {
  uintptr_t sock;
  MsNetKind kind;
  bool is_pipe, writing;
  atomic_bool closed, broken, released, roused;
  atomic_uint references, handles, ends, generation, users;
  MsSpin lock; /* waiters, writers, close_token */
  struct MsNetWaiter *waiters; /* parked tasks, each on its own stack */
  struct MsNetTurn *writers; /* tasks waiting for their turn to write, oldest first */
  uint64_t id, close_token;
  MsString local, peer;
  char *path;
  MsNetTls *tls;
  MsNetTlsCtx *tls_ctx;
} MsNetCore;

MsNetCore *ms_net_core_new(MsNetKind kind, bool is_pipe, uintptr_t sock);
void ms_net_core_unref(MsNetCore *core);
MsObj *ms_net_handle_new(MsNetCore *core);
MsNetCore *ms_net_handle_core(const MsObj *handle);
/* Plain C ABI: copies the local (0) or peer (1) address text into `buf` and returns its length. */
uint64_t ms_net_handle_text(const MsObj *h, int which, uint8_t *buf, uint64_t cap);
MsObj *ms_net_handle_upgraded(const MsObj *handle);
void ms_net_core_close(MsNetCore *core, bool wait);
void ms_net_address_text(const struct sockaddr *address, MsString *out);
bool ms_net_sockaddr_from_ip(MsSpan ip, uint16_t port, bool is_v6, struct sockaddr_storage *out);
uint8_t ms_net_finish(int status, const char *operation, MsErr *err);
/* What a wait is for. Only a DATA wait (a stream read) can be ended by a steal or a rouse. */
typedef enum { MS_NET_FOR_READ, MS_NET_FOR_WRITE, MS_NET_FOR_DATA } MsNetWaitFor;
int ms_net_wait(MsNetCore *core, MsNetWaitFor want, bool edge, int64_t deadline);
bool ms_net_core_enter(MsNetCore *core);
int ms_net_core_leave(MsNetCore *core, int status);
bool ms_net_core_steal_read(MsNetCore *core, MsBytes *out);
void ms_net_core_rouse_reader(MsNetCore *core);
uint8_t ms_net_tls_serve(MsNetCore *core, int64_t timeout_ns, MsErr *err);
uint8_t ms_net_read_into(const MsObj *handle, uint8_t has_timeout, int64_t timeout_ns, uint8_t *dst, uint64_t cap,
                         uint64_t *got, MsErr *err);
uint8_t ms_net_connection_append(const MsObj *handle, int64_t timeout_ns, MsBytes *out, MsErr *err);
uint8_t msstd_net_connection_write_bytes(const MsObj *h, const MsBytes *data, uint8_t has_to, int64_t to, MsErr *err);
uint8_t msstd_net_connection_shutdown_write(const MsObj *h, MsErr *err);
void msstd_net_connection_close(const MsObj *h);
MsObj *msstd_net_connection_alias(const MsObj *h);
uint8_t msstd_net_connection_adopt(int64_t raw, MsObj **out, MsErr *err);
void msstd_net_pending_release(int64_t raw);
uint8_t msstd_net_listener_accept_raw(const MsObj *h, uint8_t has_to, int64_t to, int64_t *out, MsErr *err);
void msstd_net_listener_address(const MsObj *h, MsString *out);
void msstd_net_listener_close(const MsObj *h);
MsObj *msstd_net_listener_share(const MsObj *h);
MsNetFilter *ms_net_network_filter(const MsObj *net);
bool ms_net_network_adopt_client(const MsObj *net, MsObj *client);
void ms_net_network_forget_client(const MsObj *net, MsObj *client);
bool ms_http_client_handle_closed(const MsObj *handle);
void msstd_http_client_close(const MsObj *c);

uint8_t ms_net_dial(MsSpan target, int64_t port, MsNetFilter *filter, int64_t timeout_ns, MsObj **out, MsErr *err);
uint8_t ms_net_bind(MsSpan target, int64_t port, uint8_t flags, MsObj **out, MsErr *err);

#endif
