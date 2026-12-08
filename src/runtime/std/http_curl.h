/* runtime/std/http_curl.h: slim libcurl multi/easy engine thread + transfer bridge for @std/internal/http_client.ms.
 * Only what runs on the non-scheduler engine thread, waits on scheduler tokens, or tracks Network handles stays in C. */
#ifndef MS_RUNTIME_STD_HTTP_CURL_H
#define MS_RUNTIME_STD_HTTP_CURL_H

#include "abi/status.h"
#include "base/bytes.h"
#include "base/desc.h"
#include "base/list.h"
#include "base/string.h"

typedef struct MsHttpMutex MsHttpMutex;
MsHttpMutex *ms_http_mutex_new(void);
void ms_http_mutex_free(MsHttpMutex *mutex);
void ms_http_mutex_lock(MsHttpMutex *mutex);
void ms_http_mutex_unlock(MsHttpMutex *mutex);

/* Network / exit lifecycle hooks called by net_network.c and @std/net/http.ms. */
bool ms_http_client_handle_closed(const MsObj *handle);
/* ms-sig: msstd_http_client_close(handle c: *const ObjCell<ClientH>) */
void msstd_http_client_close(const MsObj *c);
/* ms-sig: msstd_http_client_share(handle c: *const ObjCell<ClientH>) -> *mut ObjCell<ClientH>
 * @end */
MsObj *msstd_http_client_share(const MsObj *c);
void ms_http_engine_release_all(void);

/* Curl client and transfer natives called by @std/internal/http_client.ms. */
uint8_t msstd_curl_client_open(const MsObj *net, uint8_t limit_redirects, int64_t max_redirects, uint8_t limit_idle,
                               int64_t max_idle, int64_t max_header_bytes, uint8_t expire_idle, int64_t idle_timeout_ns,
                               uint8_t decompress, uint8_t cookies, const MsString *roots_pem,
                               const MsString *cert_pem, const MsString *key_pem, MsObj **out, MsString *err);
void msstd_curl_client_detach(const MsObj *net, const MsObj *c);
uint8_t msstd_curl_client_is_closed(const MsObj *c);
uint8_t msstd_curl_client_host_allowed(const MsObj *c, const MsString *host);
int64_t msstd_curl_client_max_redirects(const MsObj *c);
uint8_t msstd_curl_client_decompress(const MsObj *c);

uint8_t msstd_curl_transfer_start(const MsObj *c, const MsString *method, const MsString *url, const MsString *host,
                                  const MsList *header_lines, const MsBytes *body, uint8_t send_body,
                                  uint8_t has_deadline, int64_t deadline_ns, MsObj **out, MsString *err);
void msstd_curl_transfer_head(const MsObj *t, MsBytes *out);
uint8_t msstd_curl_transfer_read(const MsObj *t, int64_t max, MsBytes *out, MsString *err);
void msstd_curl_transfer_discard(const MsObj *t);
void msstd_curl_transfer_close(const MsObj *t);

#endif
