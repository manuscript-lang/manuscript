/* runtime/std/net_rt.h: internal declarations for consolidated @std/net, TLS, curl, and HTTP server C bridges. */
#ifndef MS_RUNTIME_STD_NET_RT_H
#define MS_RUNTIME_STD_NET_RT_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <uv.h>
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
  void (*abandon)(MsNetOp *);
  void (*release)(MsNetOp *);
  uint64_t token;
  uv_sem_t *sem;
  atomic_uint references;
  atomic_int state;
  int status;
  bool finished;
};
enum { MS_NET_OP_PENDING = 0, MS_NET_OP_DONE = 1, MS_NET_OP_ABANDONED = 2, MS_NET_CLOSED = -100000 };
typedef enum MsNetWait { MS_NET_WAIT_DONE, MS_NET_WAIT_TIMED_OUT, MS_NET_WAIT_CANCELLED } MsNetWait;

MS_NODISCARD void *ms_net_op_new(size_t size, void (*start)(MsNetOp *), void (*abandon)(MsNetOp *),
                                 void (*release)(MsNetOp *));
MS_NODISCARD MsNetWait ms_net_run(MsNetOp *op, int64_t timeout_ns);
uint8_t ms_net_exec(MsNetOp *op, int64_t timeout_ns, const char *op_name, MsString *err);
void ms_net_run_sync(MsNetOp *op);
void ms_net_op_free(MsNetOp *op);
void ms_net_post(MsNetOp *op);
void ms_net_op_done(MsNetOp *op, int status);
uv_loop_t *ms_net_loop(void);
bool ms_net_on_loop_thread(void);
int64_t ms_net_timeout(uint8_t has_timeout, int64_t timeout);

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
typedef enum MsNetTlsStep {
  MS_NET_TLS_DONE = 1,
  MS_NET_TLS_WANT_IO = 0,
  MS_NET_TLS_ERROR = -1,
  MS_NET_TLS_CLOSED = -2
} MsNetTlsStep;
MsNetTlsCtx *ms_net_tls_ctx_retain(MsNetTlsCtx *ctx);
void ms_net_tls_ctx_release(MsNetTlsCtx *ctx);
void ms_net_tls_incoming(MsNetTls *tls, MsSpan data);
MsNetTlsStep ms_net_tls_read(MsNetTls *tls, uint8_t *buffer, size_t capacity, size_t *count);
MsNetTlsStep ms_net_tls_write(MsNetTls *tls, const uint8_t *data, size_t length, size_t *count);
void ms_net_tls_shutdown(MsNetTls *tls);
MsSpan ms_net_tls_alpn(const MsNetTls *tls);

typedef enum MsNetKind { MS_NET_CONNECTION, MS_NET_LISTENER, MS_NET_DATAGRAM } MsNetKind;
typedef struct MsNetCore {
  union {
    uv_handle_t handle;
    uv_stream_t stream;
    uv_tcp_t tcp;
    uv_pipe_t pipe;
    uv_udp_t udp;
  } h;
  MsNetKind kind;
  bool is_pipe, drained, eof;
  atomic_bool closed, stealable, broken;
  atomic_uint references, handles, ends, generation, writing, reads_posted, direct;
  MsSpin steal_lock;
  uint32_t edge_gen, edge_isolate;
  uint64_t edge_task, id;
  int edge_fd;
  void *open_read, *reading, *accepting, *accepting_tail, *ready, *ready_tail;
  MsString local, peer;
  char *path;
  uint8_t *stash;
  size_t stash_length;
  MsNetOp *close_wait;
  MsNetTls *tls;
  MsNetTlsCtx *tls_ctx;
} MsNetCore;

MsNetCore *ms_net_core_new(MsNetKind kind, bool is_pipe);
void ms_net_core_unref(MsNetCore *core);
MsObj *ms_net_handle_new(MsNetCore *core);
MsNetCore *ms_net_handle_core(const MsObj *handle);
MsObj *ms_net_handle_upgraded(const MsObj *handle);
void ms_net_core_close(MsNetCore *core);
void ms_net_core_name(MsNetCore *core);
void ms_net_address_text(const struct sockaddr *address, MsString *out);
bool ms_net_sockaddr_from_ip(MsSpan ip, uint16_t port, bool is_v6, struct sockaddr_storage *out);
void ms_net_core_discard(MsNetCore *core);
/* Discards `core` as part of closing `owner`: a waiting close of `owner` returns only once `core` is freed too. */
void ms_net_core_discard_with(MsNetCore *core, MsNetCore *owner);
uint8_t ms_net_finish(MsNetWait wait, int status, const char *operation, MsString *err);
void ms_net_conn_wake_readers(MsNetCore *core);
void ms_net_core_set_stealable(MsNetCore *core, bool stealable);
bool ms_net_core_steal_read(MsNetCore *core, MsBytes *out);
void ms_net_core_close_ops(MsNetCore *core);
void ms_net_cipher_collect(MsNetCore *core, uint8_t **data, size_t *length);
int ms_net_cipher_flush(MsNetCore *core, void (*done)(void *argument, int status), void *argument);
uint8_t ms_net_tls_serve(MsNetCore *core, int64_t timeout_ns, MsString *err);
uint8_t ms_net_connection_append(const MsObj *handle, int64_t timeout_ns, MsBytes *out, MsString *err);
uint8_t msstd_net_connection_write_bytes(const MsObj *h, const MsBytes *data, uint8_t has_to, int64_t to,
                                         MsString *err);
uint8_t msstd_net_connection_shutdown_write(const MsObj *h, MsString *err);
void msstd_net_connection_close(const MsObj *h);
MsObj *msstd_net_connection_alias(const MsObj *h);
uint8_t msstd_net_connection_adopt(int64_t raw, MsObj **out, MsString *err);
void msstd_net_pending_release(int64_t raw);
uint8_t msstd_net_listener_accept_raw(const MsObj *h, uint8_t has_to, int64_t to, int64_t *out, MsString *err);
void msstd_net_listener_address(const MsObj *h, MsString *out);
void msstd_net_listener_close(const MsObj *h);
MsObj *msstd_net_listener_share(const MsObj *h);
MsNetFilter *ms_net_network_filter(const MsObj *net);
bool ms_net_network_adopt_client(const MsObj *net, MsObj *client);
void ms_net_network_forget_client(const MsObj *net, MsObj *client);
bool ms_http_client_handle_closed(const MsObj *handle);
void msstd_http_client_close(const MsObj *c);

/* Shared by net_conn.c and net_listen.c. */
static inline char *ms_net_cstr(MsSpan s) {
  char *p = ms_alloc(s.len + 1);
  if (s.len > 0) __builtin_memcpy(p, s.ptr, s.len);
  p[s.len] = 0;
  return p;
}
uint8_t ms_net_dial(MsSpan target, int64_t port, MsNetFilter *filter, int64_t timeout_ns, MsObj **out, MsString *err);

#endif
