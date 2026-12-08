/* runtime/std/http_serve_rt.h: runtime-hook C bridge for @std/internal/http_serve.ms & http_h2.ms. */
#ifndef MS_RUNTIME_STD_HTTP_SERVE_RT_H
#define MS_RUNTIME_STD_HTTP_SERVE_RT_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "abi/status.h"
#include "base/bytes.h"
#include "base/desc.h"
#include "base/list.h"
#include "base/string.h"
#include "runtime/std/net_tls_conn.h"
int64_t ms_serve_realtime_seconds(void);
int64_t ms_serve_deadline_after(int64_t timeout_ns);
int64_t ms_serve_ptr_to_int(const void *p);
void *ms_serve_int_to_ptr(int64_t v);
uint8_t msstd_serve_rt_new(const MsString *address, int64_t max_requests, int64_t max_body, int64_t max_response,
                           int64_t max_header, int64_t timeout_ns, int64_t grace_ns, uint8_t has_tls,
                           const MsTlsOptions *tls, MsObj *handler, void (*conn_entry)(void *),
                           void (*h2_drop)(void *), MsObj **out, MsString *err);
/* ms-sig: msstd_serve_rt_spec(handle s: *const ObjCell<ServeRtServing>) -> *mut ObjCell<ServeRtSpec> @end */
MsObj *msstd_serve_rt_spec(const MsObj *serving);
/* ms-sig: msstd_serve_rt_address(handle s: *const ObjCell<ServeRtServing>, out: *mut StrVal) */
void msstd_serve_rt_address(const MsObj *serving, MsString *out);
uint8_t msstd_serve_rt_accept(const MsObj *serving, MsObj **out, MsString *err);
uint8_t msstd_serve_rt_worker_new(const MsObj *spec, MsObj **out, MsString *err);
/* ms-sig: msstd_serve_rt_worker_adopt(handle w: *const ObjCell<ServeRtWorker>, handle a: *const ObjCell<ServeRtAccepted>) */
void msstd_serve_rt_worker_adopt(const MsObj *worker, const MsObj *accepted);
/* ms-sig: msstd_serve_rt_worker_close(handle w: *const ObjCell<ServeRtWorker>) */
void msstd_serve_rt_worker_close(const MsObj *worker);
/* ms-sig: msstd_serve_rt_release(handle s: *const ObjCell<ServeRtServing>) */
void msstd_serve_rt_release(const MsObj *serving);
int64_t ms_serve_rt_conn_get(const void *c, int64_t which);
void ms_serve_rt_conn_set(void *c, int64_t which, int64_t val);
uint8_t ms_serve_rt_conn_admit(void *c);
void ms_serve_rt_conn_unadmit(void *c);
void ms_serve_rt_conn_idle_list(void *c);
uint8_t ms_serve_rt_conn_idle_unlist(void *c);
uint8_t ms_serve_rt_conn_handshake(void *c, int64_t timeout_ns);
void msstd_serve_rt_conn_unread(const void *c, MsBytes *out);
void ms_serve_rt_conn_consume(void *c, int64_t n);
uint8_t ms_serve_rt_conn_fill(void *c, int64_t deadline_ns);
uint8_t ms_serve_rt_conn_write_ptr(void *c, const uint8_t *ptr, int64_t len, int64_t deadline_ns);
void ms_serve_rt_conn_shutdown_write(void *c);
void ms_serve_rt_conn_drain_peer(void *c);
void ms_serve_rt_conn_close(void *c);
/* ms-sig: msstd_serve_rt_conn_hijack(conn: i64) -> *mut ObjCell<ConnH> @end */
MsObj *msstd_serve_rt_conn_hijack(int64_t conn_addr);
uint8_t msstd_serve_rt_conn_take_hijacked(int64_t conn_addr, MsObj **out, MsString *err);
int32_t ms_serve_rt_call_handler(void *c, int64_t exchange_addr, int64_t deadline_ns, uint8_t watch_peer);
void *ms_serve_slots_new(void);
void ms_serve_slots_free(void *p);
void msstd_serve_slot_swap_bb(void *p, int64_t idx, MsBytes *val);
void msstd_serve_slot_swap_ints(void *p, int64_t idx, MsList *val);
void msstd_serve_slot_swap_str(void *p, int64_t idx, MsString *val);
void msstd_serve_slot_clone_bb(const void *p, int64_t idx, MsBytes *out);
void msstd_serve_slot_clone_ints(const void *p, int64_t idx, MsList *out);
void msstd_serve_slot_clone_str(const void *p, int64_t idx, MsString *out);
void msstd_serve_copy_bb(const void *src, int64_t len, MsBytes *out);
void msstd_serve_copy_ints(const void *src, int64_t len, MsList *out);
void msstd_serve_copy_str(const void *src, int64_t len, MsString *out);
void *ms_serve_rt_conn_take_h2(void *c);
void ms_serve_rt_conn_set_h2_state(void *c, void *session, void *ng_session, uint64_t writer_token);
uint64_t ms_serve_rt_spawn(void (*entry)(void *), void *arg, uint8_t detached);
void ms_serve_rt_task_cancel(uint64_t handle);
void ms_serve_rt_task_join(uint64_t handle);
uint64_t ms_serve_rt_token_new(void);
int32_t ms_serve_rt_token_park_at(uint64_t token, int64_t deadline_ns);
void ms_serve_rt_token_post(uint64_t token);
void ms_serve_rt_token_free(uint64_t token);
void ms_serve_rt_shield_enter(void);
void ms_serve_rt_shield_exit(void);
typedef int32_t (*MsH2OnHeaderFn)(void *user, int32_t stream_id, const uint8_t *name, size_t namelen, const uint8_t *val, size_t valuelen);
typedef int64_t (*MsH2ReadFn)(void *user, int32_t stream_id, uint8_t *buf, size_t length, uint32_t *data_flags, void *source_ptr);
void ms_serve_h2_set_on_header(void *callbacks, MsH2OnHeaderFn fn);
int32_t ms_serve_h2_submit_response(void *ng_session, int32_t stream_id, const void *nva, size_t nvlen, void *source_ptr, MsH2ReadFn read_fn);
#endif
