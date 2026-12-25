/* runtime/std/h2_session.c: the HTTP/2 server session, the only code that calls nghttp2. Manuscript holds a `Ptr[H2Session]`
 * and calls the `ms_h2_*` natives below; it receives plain event rows (MsH2Event), takes each stream's request fields and
 * body from queues kept here, and queues response bodies the same way. One lock guards every native, because the reader
 * task, the writer task and the scheduler's steal path (ms_h2_want_write) all reach one session. The lock is held for
 * nghttp2 calls and queue work only, never across a socket write. */
#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif
#include <nghttp2/nghttp2.h>
#include <stdint.h>
#include <string.h>
#include "abi/abi.h"
#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "base/list.h"
#include "runtime/std/h2_session.h"
#include "runtime/sys/spin.h"

uint8_t ms_serve_rt_conn_write_ptr(void *conn, const uint8_t *ptr, int64_t len, int64_t deadline_ns);

enum {
  EV_HEAD = 1,
  EV_DATA = 2,
  EV_END_STREAM = 3,
  EV_RST_STREAM = 4,
  EV_GOAWAY = 5,
  EV_WINDOW = 6,
  FRAME_DATA = 0,
  FRAME_HEADERS = 1,
  FRAME_RST_STREAM = 3,
  FRAME_SETTINGS = 4,
  FRAME_GOAWAY = 7,
  FRAME_WINDOW_UPDATE = 8,
  HEADER_OVERHEAD = 32,
  CALLBACK_FAILURE = NGHTTP2_ERR_CALLBACK_FAILURE,
  CHUNK_MAX = 16384,
  MAX_CONCURRENT_STREAMS = 100,
  INITIAL_WINDOW = 65535,
  SETTING_MAX_CONCURRENT = 3,
  SETTING_INITIAL_WINDOW = 4,
  /* `ms_h2_send_pending` results. */
  SEND_IDLE = 0,
  SEND_WROTE = 1,
  SEND_FAILED = -1,
  SEND_WRITE_FAILED = -2
};

typedef struct Chunk {
  MsBytes data;
  size_t pos;
  struct Chunk *next;
} Chunk;

typedef struct Queue {
  Chunk *head, *tail;
} Queue;

typedef struct Stream {
  int32_t id;
  Queue in, out;
  bool in_eof, out_eof;
  MsList fields; /* MsH2Field, filled while the request head arrives, taken by the stream's task */
  struct Stream *next;
} Stream;

struct H2Session {
  MsSpin lock;
  nghttp2_session *ng;
  int64_t max_header_bytes;
  int32_t head_stream;
  int64_t head_bytes;
  bool head_oversized;
  MsList events; /* MsH2Event */
  Stream *streams;
};

static void chunk_free(Chunk *c) {
  ms_bytes_free(&c->data);
  ms_free(c);
}

static void queue_free(Queue *q) {
  for (Chunk *c = q->head; c != NULL;) {
    Chunk *next = c->next;
    chunk_free(c);
    c = next;
  }
  *q = (Queue){0};
}

static void queue_push(Queue *q, MsBytes data) {
  Chunk *c = ms_alloc_zeroed(sizeof *c);
  c->data = data;
  if (q->tail != NULL)
    q->tail->next = c;
  else
    q->head = c;
  q->tail = c;
}

static void fields_free(MsList *fields) {
  MsH2Field *items = (MsH2Field *)(void *)fields->ptr;
  for (size_t i = 0; i < fields->len; i++) {
    ms_bytes_free(&items[i].name);
    ms_bytes_free(&items[i].value);
  }
  ms_list_free(fields);
}

static Stream *stream_find(H2Session *s, int32_t id) {
  for (Stream *st = s->streams; st != NULL; st = st->next)
    if (st->id == id) return st;
  return NULL;
}

static Stream *stream_open(H2Session *s, int32_t id) {
  Stream *st = stream_find(s, id);
  if (st != NULL) return st;
  st = ms_alloc_zeroed(sizeof *st);
  st->id = id;
  st->next = s->streams;
  s->streams = st;
  return st;
}

static void stream_close(H2Session *s, int32_t id) {
  for (Stream **link = &s->streams; *link != NULL; link = &(*link)->next) {
    Stream *st = *link;
    if (st->id != id) continue;
    *link = st->next;
    queue_free(&st->in);
    queue_free(&st->out);
    fields_free(&st->fields);
    ms_free(st);
    return;
  }
}

static void event_push(H2Session *s, int64_t kind, int32_t stream, bool end_stream, bool oversized, uint32_t error) {
  const MsH2Event ev = {kind, stream, end_stream ? 1 : 0, oversized ? 1 : 0, (int64_t)error};
  ms_list_push(&s->events, sizeof ev, &ev);
}

static void fields_drop_staged(H2Session *s, int32_t id) {
  Stream *st = stream_find(s, id);
  if (st != NULL) fields_free(&st->fields);
}

static int on_begin_headers(nghttp2_session *ng, const nghttp2_frame *frame, void *user) {
  (void)ng;
  H2Session *s = user;
  if (frame->hd.type != FRAME_HEADERS || frame->headers.cat != NGHTTP2_HCAT_REQUEST) return 0;
  fields_drop_staged(s, frame->hd.stream_id);
  stream_open(s, frame->hd.stream_id);
  s->head_stream = frame->hd.stream_id;
  s->head_bytes = 0;
  s->head_oversized = false;
  return 0;
}

static int on_header(nghttp2_session *ng, const nghttp2_frame *frame, const uint8_t *name, size_t name_len,
                     const uint8_t *value, size_t value_len, uint8_t flags, void *user) {
  (void)ng;
  (void)flags;
  H2Session *s = user;
  if (frame->headers.cat != NGHTTP2_HCAT_REQUEST) return 0;
  if (s->head_stream != frame->hd.stream_id || s->head_oversized) return 0;
  s->head_bytes += (int64_t)(name_len + value_len + HEADER_OVERHEAD);
  if (s->max_header_bytes > 0 && s->head_bytes > s->max_header_bytes) {
    s->head_oversized = true;
    return 0;
  }
  Stream *st = stream_find(s, frame->hd.stream_id);
  if (st == NULL) return CALLBACK_FAILURE;
  const MsH2Field field = {ms_bytes_from_span(ms_span_of(name, name_len)),
                           ms_bytes_from_span(ms_span_of(value, value_len))};
  ms_list_push(&st->fields, sizeof field, &field);
  return 0;
}

static int on_data_chunk(nghttp2_session *ng, uint8_t flags, int32_t stream_id, const uint8_t *data, size_t len,
                         void *user) {
  (void)ng;
  (void)flags;
  H2Session *s = user;
  Stream *st = stream_find(s, stream_id);
  if (len == 0 || st == NULL) return 0;
  queue_push(&st->in, ms_bytes_from_span(ms_span_of(data, len)));
  event_push(s, EV_DATA, stream_id, false, false, 0);
  return 0;
}

static void head_arrived(H2Session *s, int32_t stream_id, bool end_stream) {
  const bool oversized = s->head_oversized;
  if (oversized) fields_drop_staged(s, stream_id);
  s->head_stream = 0;
  s->head_bytes = 0;
  s->head_oversized = false;
  event_push(s, EV_HEAD, stream_id, end_stream, oversized, 0);
}

static int on_frame_recv(nghttp2_session *ng, const nghttp2_frame *frame, void *user) {
  (void)ng;
  H2Session *s = user;
  const int32_t id = frame->hd.stream_id;
  const bool end_stream = (frame->hd.flags & NGHTTP2_FLAG_END_STREAM) != 0;
  switch (frame->hd.type) {
    case FRAME_HEADERS:
      if (end_stream) {
        Stream *st = stream_find(s, id);
        if (st != NULL) st->in_eof = true;
      }
      if (s->head_stream == id && frame->headers.cat == NGHTTP2_HCAT_REQUEST)
        head_arrived(s, id, end_stream);
      else if (end_stream)
        event_push(s, EV_END_STREAM, id, true, false, 0);
      return 0;
    case FRAME_DATA:
      if (end_stream) {
        Stream *st = stream_find(s, id);
        if (st != NULL) st->in_eof = true;
        event_push(s, EV_END_STREAM, id, true, false, 0);
      }
      return 0;
    case FRAME_RST_STREAM: event_push(s, EV_RST_STREAM, id, true, false, frame->rst_stream.error_code); return 0;
    case FRAME_SETTINGS:
      if ((frame->hd.flags & NGHTTP2_FLAG_ACK) == 0) {
        for (size_t i = 0; i < frame->settings.niv; i++) {
          if (frame->settings.iv[i].settings_id == SETTING_INITIAL_WINDOW) {
            event_push(s, EV_WINDOW, 0, false, false, 0);
            break;
          }
        }
      }
      return 0;
    case FRAME_GOAWAY:
      event_push(s, EV_GOAWAY, frame->goaway.last_stream_id, true, false, frame->goaway.error_code);
      return 0;
    case FRAME_WINDOW_UPDATE: event_push(s, EV_WINDOW, id, false, false, 0); return 0;
    default: return 0;
  }
}

/* Per RFC 9113 §8.1: once the server sends END_STREAM while the peer is still sending a request body,
 * submit RST_STREAM(NO_ERROR) so unread request DATA does not exhaust the connection receive window. */
static int on_frame_send(nghttp2_session *ng, const nghttp2_frame *frame, void *user) {
  H2Session *s = user;
  if ((frame->hd.type == FRAME_HEADERS || frame->hd.type == FRAME_DATA) &&
      (frame->hd.flags & NGHTTP2_FLAG_END_STREAM) != 0) {
    Stream *st = stream_find(s, frame->hd.stream_id);
    if (st != NULL && !st->in_eof)
      (void)nghttp2_submit_rst_stream(ng, NGHTTP2_FLAG_NONE, frame->hd.stream_id, NGHTTP2_NO_ERROR);
  }
  return 0;
}

static int on_stream_close(nghttp2_session *ng, int32_t stream_id, uint32_t error_code, void *user) {
  H2Session *s = user;
  Stream *st = stream_find(s, stream_id);
  if (st != NULL) {
    /* Request bytes nobody read still count against the connection's window; give them back. */
    size_t unread = 0;
    for (const Chunk *c = st->in.head; c != NULL; c = c->next) unread += c->data.len - c->pos;
    if (unread > 0) (void)nghttp2_session_consume_connection(ng, unread);
    stream_close(s, stream_id);
  }
  event_push(s, EV_RST_STREAM, stream_id, true, false, error_code);
  return 0;
}

/* Fills nghttp2's buffer from the stream's queued response chunks; defers while it is empty and open. */
static nghttp2_ssize read_body(nghttp2_session *ng, int32_t stream_id, uint8_t *buf, size_t length, uint32_t *flags,
                               nghttp2_data_source *source, void *user) {
  (void)ng;
  (void)source;
  H2Session *s = user;
  Stream *st = stream_find(s, stream_id);
  if (st == NULL) {
    *flags |= NGHTTP2_DATA_FLAG_EOF;
    return 0;
  }
  size_t written = 0;
  while (st->out.head != NULL && written < length) {
    Chunk *c = st->out.head;
    const size_t left = c->data.len - c->pos;
    const size_t take = left < length - written ? left : length - written;
    memcpy(buf + written, c->data.ptr + c->pos, take);
    written += take;
    c->pos += take;
    if (c->pos < c->data.len) break;
    st->out.head = c->next;
    if (st->out.head == NULL) st->out.tail = NULL;
    chunk_free(c);
  }
  if (written > 0) {
    if (st->out.head == NULL && st->out_eof) *flags |= NGHTTP2_DATA_FLAG_EOF;
    return (nghttp2_ssize)written;
  }
  if (st->out_eof) {
    *flags |= NGHTTP2_DATA_FLAG_EOF;
    return 0;
  }
  return NGHTTP2_ERR_DEFERRED;
}

H2Session *ms_h2_session_new(int64_t max_header_bytes) {
  H2Session *s = ms_alloc_zeroed(sizeof *s);
  s->max_header_bytes = max_header_bytes;
  nghttp2_session_callbacks *cbs = NULL;
  nghttp2_option *opt = NULL;
  if (nghttp2_session_callbacks_new(&cbs) != 0) goto fail;
  nghttp2_session_callbacks_set_on_begin_headers_callback(cbs, on_begin_headers);
  nghttp2_session_callbacks_set_on_header_callback(cbs, on_header);
  nghttp2_session_callbacks_set_on_data_chunk_recv_callback(cbs, on_data_chunk);
  nghttp2_session_callbacks_set_on_frame_recv_callback(cbs, on_frame_recv);
  nghttp2_session_callbacks_set_on_frame_send_callback(cbs, on_frame_send);
  nghttp2_session_callbacks_set_on_stream_close_callback(cbs, on_stream_close);
  if (nghttp2_option_new(&opt) != 0) goto fail;
  nghttp2_option_set_no_auto_window_update(opt, 1);
  const int rc = nghttp2_session_server_new2(&s->ng, cbs, s, opt);
  nghttp2_session_callbacks_del(cbs);
  nghttp2_option_del(opt);
  if (rc != 0) {
    ms_free(s);
    return NULL;
  }
  const nghttp2_settings_entry settings[] = {{SETTING_MAX_CONCURRENT, MAX_CONCURRENT_STREAMS},
                                             {SETTING_INITIAL_WINDOW, INITIAL_WINDOW}};
  (void)nghttp2_submit_settings(s->ng, NGHTTP2_FLAG_NONE, settings, 2);
  return s;
fail:
  if (cbs != NULL) nghttp2_session_callbacks_del(cbs);
  if (opt != NULL) nghttp2_option_del(opt);
  ms_free(s);
  return NULL;
}

void ms_h2_session_free(H2Session *s) {
  if (s == NULL) return;
  nghttp2_session_del(s->ng);
  while (s->streams != NULL) stream_close(s, s->streams->id);
  ms_list_free(&s->events);
  ms_free(s);
}

/* Feeds the peer's bytes to the session; the bytes consumed, or a negative nghttp2 error. */
int64_t ms_h2_recv(H2Session *s, const MsBytes *data) {
  const MsSpan in = ms_bytes_span(data);
  if (in.len == 0) return 0;
  ms_spin_lock(&s->lock);
  const int64_t rc = (int64_t)nghttp2_session_mem_recv2(s->ng, in.ptr, in.len);
  ms_spin_unlock(&s->lock);
  return rc;
}

/* The events since the last call, in order. */
void ms_h2_events(H2Session *s, MsList *out) {
  ms_spin_lock(&s->lock);
  *out = s->events;
  s->events = (MsList){0};
  ms_spin_unlock(&s->lock);
}

/* The request fields of the stream, once: the stream's task takes them when it starts. */
void ms_h2_take_fields(H2Session *s, int64_t stream, MsList *out) {
  ms_spin_lock(&s->lock);
  Stream *st = stream_find(s, (int32_t)stream);
  *out = (MsList){0};
  if (st != NULL) {
    *out = st->fields;
    st->fields = (MsList){0};
  }
  ms_spin_unlock(&s->lock);
}

/* The bytes ready to read from the stream's request body; 0 when none. */
uint64_t ms_h2_inbox_len(H2Session *s, int64_t stream) {
  ms_spin_lock(&s->lock);
  Stream *st = stream_find(s, (int32_t)stream);
  const uint64_t n = st != NULL && st->in.head != NULL ? st->in.head->data.len - st->in.head->pos : 0;
  ms_spin_unlock(&s->lock);
  return n;
}

/* Up to `max` bytes from the first request chunk of the stream, returning consumed bytes to the peer's window. */
void ms_h2_read(H2Session *s, int64_t stream, uint64_t max, MsBytes *out) {
  *out = (MsBytes){0};
  ms_spin_lock(&s->lock);
  Stream *st = stream_find(s, (int32_t)stream);
  Chunk *c = st != NULL ? st->in.head : NULL;
  if (c != NULL) {
    const size_t left = c->data.len - c->pos;
    if (c->pos == 0 && left <= max) {
      *out = c->data;
      c->data = (MsBytes){0};
      st->in.head = c->next;
      if (st->in.head == NULL) st->in.tail = NULL;
      ms_free(c);
    } else {
      const size_t take = left < max ? left : (size_t)max;
      *out = ms_bytes_from_span(ms_span_of(c->data.ptr + c->pos, take));
      c->pos += take;
      if (c->pos >= c->data.len) {
        st->in.head = c->next;
        if (st->in.head == NULL) st->in.tail = NULL;
        chunk_free(c);
      }
    }
    if (out->len > 0) (void)nghttp2_session_consume(s->ng, (int32_t)stream, out->len);
  }
  ms_spin_unlock(&s->lock);
}

int64_t ms_h2_window_available(H2Session *s, int64_t stream) {
  ms_spin_lock(&s->lock);
  const int64_t stream_window = nghttp2_session_get_stream_remote_window_size(s->ng, (int32_t)stream);
  const int64_t conn_window = nghttp2_session_get_remote_window_size(s->ng);
  ms_spin_unlock(&s->lock);
  return stream_window < conn_window ? stream_window : conn_window;
}

bool ms_h2_want_write(H2Session *s) {
  ms_spin_lock(&s->lock);
  const bool want = nghttp2_session_want_write(s->ng) != 0;
  ms_spin_unlock(&s->lock);
  return want;
}

/* Submits the response head: `fields` in wire order, and a body queue when `has_body`. */
uint8_t ms_h2_submit_head(H2Session *s, int64_t stream, const MsList *fields, uint8_t has_body) {
  const MsH2Field *items = (const MsH2Field *)(const void *)fields->ptr;
  nghttp2_nv stack_nva[32];
  nghttp2_nv *nva = fields->len <= 32 ? stack_nva : ms_alloc(fields->len * sizeof *nva);
  static const uint8_t empty = 0;
  for (size_t i = 0; i < fields->len; i++) {
    const MsSpan name = ms_bytes_span(&items[i].name), value = ms_bytes_span(&items[i].value);
    nva[i] = (nghttp2_nv){(uint8_t *)(uintptr_t)(name.len > 0 ? name.ptr : &empty),
                          (uint8_t *)(uintptr_t)(value.len > 0 ? value.ptr : &empty), name.len, value.len,
                          NGHTTP2_NV_FLAG_NONE};
  }
  ms_spin_lock(&s->lock);
  nghttp2_data_provider2 provider = {.source.ptr = NULL, .read_callback = read_body};
  const bool existed = has_body && stream_find(s, (int32_t)stream) != NULL;
  if (has_body && !existed) stream_open(s, (int32_t)stream);
  const int rc = nghttp2_submit_response2(s->ng, (int32_t)stream, nva, fields->len, has_body ? &provider : NULL);
  if (rc != 0 && has_body && !existed) stream_close(s, (int32_t)stream);
  ms_spin_unlock(&s->lock);
  if (nva != stack_nva) ms_free(nva);
  return rc == 0 ? 1 : 0;
}

/* Queues response bytes on the stream; false when the stream is gone. */
uint8_t ms_h2_write_data(H2Session *s, int64_t stream, const MsBytes *data) {
  ms_spin_lock(&s->lock);
  Stream *st = stream_find(s, (int32_t)stream);
  if (st == NULL) {
    ms_spin_unlock(&s->lock);
    return 0;
  }
  const MsSpan all = ms_bytes_span(data);
  for (size_t off = 0; off < all.len; off += CHUNK_MAX) {
    const size_t take = all.len - off < CHUNK_MAX ? all.len - off : CHUNK_MAX;
    queue_push(&st->out, ms_bytes_from_span(ms_span_of(all.ptr + off, take)));
  }
  (void)nghttp2_session_resume_data(s->ng, (int32_t)stream);
  ms_spin_unlock(&s->lock);
  return 1;
}

/* Ends the stream's response body. */
void ms_h2_finish(H2Session *s, int64_t stream) {
  ms_spin_lock(&s->lock);
  Stream *st = stream_find(s, (int32_t)stream);
  if (st != NULL) {
    st->out_eof = true;
    (void)nghttp2_session_resume_data(s->ng, (int32_t)stream);
  }
  ms_spin_unlock(&s->lock);
}

void ms_h2_submit_rst(H2Session *s, int64_t stream, int64_t error) {
  ms_spin_lock(&s->lock);
  (void)nghttp2_submit_rst_stream(s->ng, NGHTTP2_FLAG_NONE, (int32_t)stream, (uint32_t)error);
  ms_spin_unlock(&s->lock);
}

void ms_h2_submit_goaway(H2Session *s, int64_t last_stream, int64_t error) {
  ms_spin_lock(&s->lock);
  (void)nghttp2_submit_goaway(s->ng, NGHTTP2_FLAG_NONE, (int32_t)last_stream, (uint32_t)error, NULL, 0);
  ms_spin_unlock(&s->lock);
}

/* Writes the session's next output batch to the connection, straight from nghttp2's buffer. The lock covers only the
 * `mem_send2` call: the buffer stays valid until the next one, and only the writer task makes it. */
int64_t ms_h2_send_pending(H2Session *s, void *conn, int64_t deadline_ns) {
  const uint8_t *data = NULL;
  ms_spin_lock(&s->lock);
  const nghttp2_ssize n = nghttp2_session_mem_send2(s->ng, &data);
  ms_spin_unlock(&s->lock);
  if (n < 0) return SEND_FAILED;
  if (n == 0) return SEND_IDLE;
  const uint8_t status = ms_serve_rt_conn_write_ptr(conn, data, n, deadline_ns);
  return status == MS_STATUS_OK ? SEND_WROTE : SEND_WRITE_FAILED;
}
