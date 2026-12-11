/* runtime/std/zlib.c: the deflate and inflate streams of @std/io/archive, HTTP bodies, zip and WebSocket
 * compression, and the CRC-32 and Adler-32 checksums. The only code that calls zlib. The standard library holds an
 * encoder or decoder as an `extern type` handle (MsZlibEncoder, MsZlibDecoder in abi/abi.h) and passes formats and
 * flush modes as the plain integers of MsZlibFormat and MsZlibFlush, so it never names a zlib function, type or
 * constant. Input is read in place and output is inflated or deflated straight into the caller's Bytes. */
#include <limits.h>
#include <string.h>
#include <zlib.h>
#include "abi/abi.h"
#include "abi/status.h"
#include "base/alloc.h"
#include "base/bytes.h"
#include "runtime/std/fail.h"

enum {
  MAX_STEP = 1u << 30, /* the most input or output one zlib call takes */
  OUT_CHUNK = 16384,
  WS_LEVEL = 1,
  GZIP_OS_UNKNOWN = 255
};

typedef struct Encoder {
  MsObj header;
  z_stream strm;
  gz_header head;
  bool active, finished;
} Encoder;

typedef struct Decoder {
  MsObj header;
  z_stream strm;
  bool active, has_max, gzip, ended, done;
  uint64_t max_bytes, total;
  uint8_t failure; /* 0, or the status every later call returns */
} Decoder;

static int window_bits(int64_t format) {
  switch (format) {
    case MS_ZLIB_GZIP: return 31;
    case MS_ZLIB_ZLIB: return 15;
    case MS_ZLIB_DEFLATE: return -15;
    default: return 0;
  }
}

static unsigned step_of(uint64_t n) { return n > MAX_STEP ? MAX_STEP : (unsigned)n; }

/* ---- checksums ---- */

uint32_t ms_zlib_crc32(uint32_t crc, const MsBytes *data) {
  const MsSpan s = ms_bytes_span(data);
  return (uint32_t)crc32_z(crc, s.ptr, s.len);
}

uint32_t ms_zlib_adler32(uint32_t adler, const MsBytes *data) {
  const MsSpan s = ms_bytes_span(data);
  return (uint32_t)adler32_z(adler, s.ptr, s.len);
}

/* ---- encoder ---- */

static void encoder_end(Encoder *e) {
  if (e->active) deflateEnd(&e->strm);
  e->active = false;
}

static void encoder_drop(MsObj *o) {
  encoder_end((Encoder *)o);
  ms_free(o);
}

/* An encoder with no stream: every push and end returns nothing. */
static Encoder *encoder_alloc(void) {
  Encoder *e = ms_alloc_zeroed(sizeof *e);
  e->header.drop = encoder_drop;
  e->finished = true;
  return e;
}

MsObj *ms_zlib_encoder_inactive(void) { return &encoder_alloc()->header; }

uint8_t ms_zlib_encoder_new(int64_t format, int64_t level, MsObj **out, MsErr *err) {
  const int bits = window_bits(format);
  if (bits == 0) return ms_fail_status_finish(MS_STATUS_UNSUPPORTED, err);
  if (level < 0 || level > 9) return ms_fail_status_finish(MS_STATUS_INVALID_INPUT, err);
  Encoder *e = encoder_alloc();
  if (deflateInit2(&e->strm, (int)level, Z_DEFLATED, bits, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
    ms_free(e);
    return ms_fail_status_finish(MS_STATUS_FAILED, err);
  }
  e->active = true;
  e->finished = false;
  if (format == MS_ZLIB_GZIP) {
    e->head.os = GZIP_OS_UNKNOWN;
    deflateSetHeader(&e->strm, &e->head);
  }
  *out = &e->header;
  return MS_STATUS_OK;
}

/* Compresses `data` and appends the output to `out`; a flush of FINISH ends the stream. More than `max_bytes` of
 * output (when not negative) is LIMIT_EXCEEDED. An inactive or finished encoder adds nothing. */
uint8_t ms_zlib_encode(MsObj *h, const MsBytes *data, int64_t flush, int64_t max_bytes, MsBytes *out, MsErr *err) {
  Encoder *e = (Encoder *)h;
  if (!e->active || e->finished) return MS_STATUS_OK;
  const int mode = flush == MS_ZLIB_FINISH ? Z_FINISH : flush == MS_ZLIB_SYNC ? Z_SYNC_FLUSH : Z_NO_FLUSH;
  const MsSpan in = ms_bytes_span(data);
  size_t off = 0;
  uint64_t total = 0;
  for (;;) {
    const unsigned take = step_of(in.len - off);
    const bool last = off + take == in.len;
    e->strm.next_in = (Bytef *)(uintptr_t)(in.ptr + off);
    e->strm.avail_in = take;
    for (;;) {
      uint8_t *room = ms_list_extend(out, 1, OUT_CHUNK);
      e->strm.next_out = room;
      e->strm.avail_out = OUT_CHUNK;
      deflate(&e->strm, last ? mode : Z_NO_FLUSH);
      out->len -= e->strm.avail_out;
      total += OUT_CHUNK - e->strm.avail_out;
      if (e->strm.avail_out != 0) break;
    }
    if (max_bytes >= 0 && total > (uint64_t)max_bytes) return ms_fail_status_finish(MS_STATUS_LIMIT_EXCEEDED, err);
    off += take;
    if (last) break;
  }
  if (mode == Z_FINISH) e->finished = true;
  return MS_STATUS_OK;
}

void ms_zlib_encoder_close(MsObj *h) {
  Encoder *e = (Encoder *)h;
  encoder_end(e);
  e->finished = true;
}

/* ---- decoder ---- */

static void decoder_end(Decoder *d) {
  if (d->active) inflateEnd(&d->strm);
  d->active = false;
}

static void decoder_drop(MsObj *o) {
  decoder_end((Decoder *)o);
  ms_free(o);
}

static Decoder *decoder_alloc(void) {
  Decoder *d = ms_alloc_zeroed(sizeof *d);
  d->header.drop = decoder_drop;
  d->ended = d->done = true;
  return d;
}

MsObj *ms_zlib_decoder_inactive(void) { return &decoder_alloc()->header; }

/* `max_bytes` below zero means no limit. */
uint8_t ms_zlib_decoder_new(int64_t format, int64_t max_bytes, MsObj **out, MsErr *err) {
  const int bits = window_bits(format);
  if (bits == 0) return ms_fail_status_finish(MS_STATUS_UNSUPPORTED, err);
  Decoder *d = decoder_alloc();
  if (inflateInit2(&d->strm, bits) != Z_OK) {
    ms_free(d);
    return ms_fail_status_finish(MS_STATUS_FAILED, err);
  }
  d->active = true;
  d->ended = d->done = false;
  d->gzip = format == MS_ZLIB_GZIP;
  d->has_max = max_bytes >= 0;
  d->max_bytes = d->has_max ? (uint64_t)max_bytes : 0;
  *out = &d->header;
  return MS_STATUS_OK;
}

static uint8_t decoder_fail(Decoder *d, uint8_t status, MsErr *err) {
  d->failure = status;
  return ms_fail_status_finish(status, err);
}

/* Inflates until the output room is no longer filled, appending to `out`. `stop` is zlib's code. */
static uint8_t inflate_pending(Decoder *d, MsBytes *out, int *stop, MsErr *err) {
  for (;;) {
    uint64_t want = OUT_CHUNK;
    if (d->has_max) {
      const uint64_t left = d->max_bytes >= d->total ? d->max_bytes - d->total : 0;
      if (left < want) want = left + 1; /* one byte past the limit is enough to see it exceeded */
    }
    uint8_t *room = ms_list_extend(out, 1, want);
    d->strm.next_out = room;
    d->strm.avail_out = (unsigned)want;
    const int code = inflate(&d->strm, Z_NO_FLUSH);
    const uint64_t produced = want - d->strm.avail_out;
    out->len -= d->strm.avail_out;
    d->total = d->total > UINT64_MAX - produced ? UINT64_MAX : d->total + produced;
    if (d->has_max && d->total > d->max_bytes) return decoder_fail(d, MS_STATUS_LIMIT_EXCEEDED, err);
    if (code != Z_OK && code != Z_STREAM_END && code != Z_BUF_ERROR)
      return decoder_fail(d, MS_STATUS_INVALID_DATA, err);
    *stop = code;
    if (!(code == Z_OK && d->strm.avail_out == 0)) return MS_STATUS_OK;
  }
}

/* Appends what `data` inflates to. `eof` says no more input follows; a stream that ends short is corrupt. A gzip
 * stream with input left after a member starts the next member. */
uint8_t ms_zlib_decode(MsObj *h, const MsBytes *data, uint8_t eof, MsBytes *out, MsErr *err) {
  Decoder *d = (Decoder *)h;
  if (d->failure != 0) return ms_fail_status_finish(d->failure, err);
  if (!d->active) return MS_STATUS_OK;
  const MsSpan in = ms_bytes_span(data);
  size_t off = 0;
  for (;;) {
    const bool consumed = off == in.len;
    if (d->done || (d->ended && !d->gzip)) {
      d->done = true;
      return consumed ? MS_STATUS_OK : decoder_fail(d, MS_STATUS_INVALID_DATA, err);
    }
    if (d->ended) {
      if (consumed) return MS_STATUS_OK;
      inflateReset(&d->strm);
      d->ended = false;
    }
    const unsigned take = step_of(in.len - off);
    d->strm.next_in = (Bytef *)(uintptr_t)(in.ptr + off);
    d->strm.avail_in = take;
    int code = Z_OK;
    const uint8_t st = inflate_pending(d, out, &code, err);
    if (st != MS_STATUS_OK) return st;
    off += take - d->strm.avail_in;
    if (code == Z_STREAM_END) {
      d->ended = true;
      continue;
    }
    if (off == in.len) return eof ? decoder_fail(d, MS_STATUS_INVALID_DATA, err) : MS_STATUS_OK;
  }
}

void ms_zlib_decoder_close(MsObj *h) { decoder_end((Decoder *)h); }
