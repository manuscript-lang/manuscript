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

/* ---- IP/CIDR codec callbacks registered by @std/internal/net_ip.ms ---- */
typedef int32_t (*MsIpParseCb)(const uint8_t *ptr, int64_t len, void *out18);
typedef int32_t (*MsIpTextCb)(const uint8_t *raw18, void *out64);
int32_t msstd_net_codecs_ready(void);
void msstd_net_set_ip_codecs(MsIpParseCb pi, MsIpParseCb pc, MsIpTextCb ti, MsIpTextCb tc);
MsObj *msstd_net_ip_new(const MsBytes *raw);
MsObj *msstd_net_cidr_new(const MsBytes *raw);
void msstd_net_ip_bytes(const MsObj *obj, MsBytes *out);
void msstd_net_cidr_bytes(const MsObj *obj, MsBytes *out);

/* ---- Shared libuv network loop and operation protocol ---- */
typedef struct MsNetOp MsNetOp;
struct MsNetOp {
  MsNetOp *next;
  void (*start)(MsNetOp *op);
  void (*abandon)(MsNetOp *op);
  void (*release)(MsNetOp *op);
  uint64_t token;
  uv_sem_t *sem;
  atomic_uint references;
  atomic_int state;
  int status;
  bool finished;
};

enum { MS_NET_OP_PENDING = 0, MS_NET_OP_DONE = 1, MS_NET_OP_ABANDONED = 2 };
typedef enum MsNetWait { MS_NET_WAIT_DONE, MS_NET_WAIT_TIMED_OUT, MS_NET_WAIT_CANCELLED } MsNetWait;
enum { MS_NET_CLOSED = -100000 };

MS_NODISCARD void *ms_net_op_new(size_t size, void (*start)(MsNetOp *), void (*abandon)(MsNetOp *), void (*release)(MsNetOp *));
MS_NODISCARD MsNetWait ms_net_run(MsNetOp *op, int64_t timeout_ns);
void ms_net_run_sync(MsNetOp *op);
void ms_net_op_free(MsNetOp *op);
void ms_net_post(MsNetOp *op);
void ms_net_op_done(MsNetOp *op, int status);
uv_loop_t *ms_net_loop(void);
bool ms_net_on_loop_thread(void);
void ms_net_release_all(void);
void ms_net_quiesce(void);
int64_t ms_net_timeout(uint8_t has_timeout, int64_t timeout);

/* ---- Network restrictions (pre-folded hosts + 18-byte packed CIDRs) ---- */
typedef struct MsCidr { uint8_t v6, bits, b[16]; } MsCidr;
typedef struct MsNetFilter MsNetFilter;
MsNetFilter *ms_net_filter_narrow(const MsNetFilter *base, const MsList *folded_hosts, const MsBytes *packed_cidrs);
MsNetFilter *ms_net_filter_retain(MsNetFilter *filter);
void ms_net_filter_release(MsNetFilter *filter);
bool ms_net_filter_host_allowed(const MsNetFilter *f, MsSpan folded_host, bool is_ip, uint8_t v6, const uint8_t ip_b[16]);
bool ms_net_filter_ip_allowed(const MsNetFilter *f, uint8_t v6, const uint8_t b[16]);
bool ms_net_filter_address_allowed(const MsNetFilter *f, const struct sockaddr *address);

/* ---- TLS contexts, sessions, and handshake engine (net_tls.c) ---- */
typedef struct MsNetTlsCtx MsNetTlsCtx;
typedef struct MsNetTls MsNetTls;
typedef enum MsNetTlsStep { MS_NET_TLS_DONE = 1, MS_NET_TLS_WANT_IO = 0, MS_NET_TLS_ERROR = -1, MS_NET_TLS_CLOSED = -2 } MsNetTlsStep;

MsNetTlsCtx *ms_net_tls_ctx_retain(MsNetTlsCtx *ctx);
void ms_net_tls_ctx_release(MsNetTlsCtx *ctx);
void ms_net_tls_ctx_setup(void *ssl_ctx, uint8_t server);
int32_t ms_net_tls_ctx_add_chain(void *ssl_ctx, void *x509);
int32_t ms_net_tls_ctx_system_roots(void *ssl_ctx);
void *ms_net_tls_ctx_wrap(void *ssl_ctx, uint8_t has_alpn, uint8_t server, const uint8_t *alpn, int64_t alpn_len);
uint8_t ms_net_ssl_verified(const void *ssl);
void *ms_net_conn_ssl(const MsObj *handle);
void ms_net_listener_set_tls(const MsObj *listener, void *ctx);

void ms_net_tls_free(MsNetTls *tls);
void ms_net_tls_incoming(MsNetTls *tls, MsSpan data);
size_t ms_net_tls_outgoing(MsNetTls *tls, uint8_t *buffer, size_t capacity);
size_t ms_net_tls_outgoing_pending(const MsNetTls *tls);
MsNetTlsStep ms_net_tls_read(MsNetTls *tls, uint8_t *buffer, size_t capacity, size_t *count);
MsNetTlsStep ms_net_tls_write(MsNetTls *tls, const uint8_t *data, size_t length, size_t *count);
void ms_net_tls_shutdown(MsNetTls *tls);
MsSpan ms_net_tls_alpn(const MsNetTls *tls);

/* ---- Socket core, handles, and operations ---- */
typedef enum MsNetKind { MS_NET_CONNECTION, MS_NET_LISTENER, MS_NET_DATAGRAM } MsNetKind;

typedef struct MsNetCore {
  union { uv_handle_t handle; uv_stream_t stream; uv_tcp_t tcp; uv_pipe_t pipe; uv_udp_t udp; } h;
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

typedef struct MsDatagramWire { MsBytes data; MsString sender; } MsDatagramWire;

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
uint8_t ms_net_finish(MsNetWait wait, int status, const char *operation, MsString *err);

void ms_net_conn_wake_readers(MsNetCore *core);
void ms_net_core_set_stealable(MsNetCore *core, bool stealable);
bool ms_net_core_steal_read(MsNetCore *core, MsBytes *out);
void ms_net_conn_close_ops(MsNetCore *core);
void ms_net_listen_close_ops(MsNetCore *core);
void ms_net_dgram_close_ops(MsNetCore *core);

void ms_net_cipher_collect(MsNetCore *core, uint8_t **data, size_t *length);
int ms_net_cipher_flush(MsNetCore *core, void (*done)(void *argument, int status), void *argument);
uint8_t ms_net_tls_serve(MsNetCore *core, int64_t timeout_ns, MsString *err);
uint8_t msstd_net_tls_upgrade(const MsObj *handle, void *ctx, const MsString *server_name, uint8_t consume_old,
                              uint8_t has_timeout, int64_t timeout, MsObj **out, MsString *err);

uint8_t ms_net_dial(MsSpan target, int64_t port, MsNetFilter *filter, int64_t timeout_ns, MsObj **out, MsString *err);
uint8_t ms_net_bind(MsSpan target, int64_t port, uint8_t flags, MsObj **out, MsString *err);
uint8_t ms_net_connection_append(const MsObj *handle, int64_t timeout_ns, MsBytes *out, MsString *err);

/* ---- Connection, Listener, Datagram, Network natives ---- */
uint8_t msstd_net_connection_read(const MsObj *h, uint8_t has_max, int64_t max, uint8_t has_to, int64_t to, MsBytes *out, MsString *err);
uint8_t msstd_net_connection_write_bytes(const MsObj *h, const MsBytes *data, uint8_t has_to, int64_t to, MsString *err);
uint8_t msstd_net_connection_shutdown_write(const MsObj *h, MsString *err);
/* ms-sig: msstd_net_connection_close(handle c: *const ObjCell<ConnH>) */
void msstd_net_connection_close(const MsObj *h);
uint8_t msstd_net_connection_is_closed(const MsObj *h);
MsObj *msstd_net_connection_share(const MsObj *h);
MsObj *msstd_net_connection_alias(const MsObj *h);
void msstd_net_connection_close_if_last(const MsObj *h);
void msstd_net_connection_local_address(const MsObj *h, MsString *out);
void msstd_net_connection_peer_address(const MsObj *h, MsString *out);
uint8_t msstd_net_connection_adopt(int64_t raw, MsObj **out, MsString *err);
void msstd_net_pending_release(int64_t raw);

uint8_t msstd_net_listen_ip(const MsString *ip, int64_t port, uint8_t is_v6, uint8_t any_host, MsObj **out, MsString *err);
uint8_t msstd_net_listener_accept(const MsObj *h, uint8_t has_to, int64_t to, MsObj **out, MsString *err);
uint8_t msstd_net_listener_accept_raw(const MsObj *h, uint8_t has_to, int64_t to, int64_t *out, MsString *err);
void msstd_net_listener_address(const MsObj *h, MsString *out);
void msstd_net_listener_close(const MsObj *h);
MsObj *msstd_net_listener_share(const MsObj *h);

uint8_t msstd_net_datagram_receive(const MsObj *h, uint8_t has_max, int64_t max, uint8_t has_to, int64_t to, MsDatagramWire *out, MsString *err);
uint8_t msstd_net_datagram_send_ip(const MsObj *h, const MsBytes *d, const MsString *ip, int64_t port, uint8_t v6, uint8_t has_to, int64_t to, MsString *err);
void msstd_net_datagram_address(const MsObj *h, MsString *out);
/* ms-sig: msstd_net_datagram_close(handle sock: *const ObjCell<DgramH>) */
void msstd_net_datagram_close(const MsObj *h);
void msstd_net_datagram_close_if_last(const MsObj *h);
MsObj *msstd_net_datagram_share(const MsObj *h);

MsObj *msstd_net_network(void);
void msstd_net_network_close(const MsObj *net);
uint8_t msstd_net_network_is_open(const MsObj *net);
uint8_t msstd_net_network_is_restricted(const MsObj *net);
uint8_t msstd_net_network_allow_listen(const MsObj *net);
void msstd_net_network_resolver(const MsObj *net, MsString *out);
uint8_t msstd_net_network_allows_host(const MsObj *net, const MsString *fh, uint8_t is_ip, uint8_t v6, const MsBytes *b);
uint8_t msstd_net_network_allows_ip(const MsObj *net, uint8_t v6, const MsBytes *b);
uint8_t msstd_net_network_restrict(const MsObj *net, const MsList *fh, const MsBytes *cidrs, uint8_t allow_listen, MsObj **out, MsString *err);
uint8_t msstd_net_network_with_resolver(const MsObj *net, const MsString *addr, MsObj **out, MsString *err);
uint8_t msstd_net_network_dial(const MsObj *net, const MsString *target, int64_t port, uint8_t has_to, int64_t to, MsObj **out, MsString *err);
uint8_t msstd_net_network_bind_listener(const MsObj *net, const MsString *target, int64_t port, uint8_t flags, MsObj **out, MsString *err);
uint8_t msstd_net_network_bind_dgram(const MsObj *net, const MsString *target, int64_t port, uint8_t flags, MsObj **out, MsString *err);
uint8_t msstd_net_network_lookup_sys(const MsObj *net, const MsString *name, int64_t fam, uint8_t has_max, int64_t max, uint8_t has_to, int64_t to, MsList *out, MsString *err);

/* ---- Network <-> HTTP client hooks and shared mutex ---- */
MsNetFilter *ms_net_network_filter(const MsObj *net);
bool ms_net_network_adopt_client(const MsObj *net, MsObj *client);
void ms_net_network_forget_client(const MsObj *net, MsObj *client);
bool ms_http_client_handle_closed(const MsObj *handle);
/* ms-sig: msstd_http_client_close(handle c: *const ObjCell<ClientH>) */
void msstd_http_client_close(const MsObj *c);
/* ms-sig: msstd_http_client_share(handle c: *const ObjCell<ClientH>) -> *mut ObjCell<ClientH>
 * @end */
MsObj *msstd_http_client_share(const MsObj *c);

uint8_t msstd_curl_client_open(const MsObj *net, uint8_t lim_red, int64_t max_red, uint8_t lim_idle, int64_t max_idle,
                               int64_t max_hdr, uint8_t exp_idle, int64_t idle_ns, uint8_t decomp, uint8_t cookies,
                               const MsString *roots, const MsString *cert, const MsString *key, MsObj **out, MsString *err);
void msstd_curl_client_detach(const MsObj *net, const MsObj *c);
uint8_t msstd_curl_client_is_closed(const MsObj *c);
uint8_t msstd_curl_client_host_allowed(const MsObj *c, const MsString *fh, uint8_t is_ip, uint8_t v6, const MsBytes *b);
int64_t msstd_curl_client_max_redirects(const MsObj *c);
uint8_t msstd_curl_client_decompress(const MsObj *c);
uint8_t msstd_curl_transfer_start(const MsObj *c, const MsString *method, const MsString *url, const MsString *host,
                                  const MsList *hdrs, const MsBytes *body, uint8_t send_body, uint8_t has_dl, int64_t dl,
                                  MsObj **out, MsString *err);
void msstd_curl_transfer_head(const MsObj *t, MsBytes *out);
uint8_t msstd_curl_transfer_read(const MsObj *t, int64_t max, MsBytes *out, MsString *err);
void msstd_curl_transfer_discard(const MsObj *t);
void msstd_curl_transfer_close(const MsObj *t);

typedef struct MsHttpMutex MsHttpMutex;
MsHttpMutex *ms_http_mutex_new(void);
void ms_http_mutex_free(MsHttpMutex *mutex);
void ms_http_mutex_lock(MsHttpMutex *mutex);
void ms_http_mutex_unlock(MsHttpMutex *mutex);

#endif
