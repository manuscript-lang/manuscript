/* runtime/std/fail.c: OS/libuv error classification and cancellation delivery helpers. */
#define _POSIX_C_SOURCE 200809L

#include "runtime/std/fail.h"

#include <uv.h>

#include "base/strbuild.h"
#include "runtime/core/unwind.h"
#include "runtime/io/pool.h"
#include "runtime/sys/fs.h"

MsFail ms_fail_new(void) { return (MsFail){.status = MS_STATUS_OK, .message = ms_string_empty()}; }
bool ms_fail_failed(const MsFail *f) { return f->status != MS_STATUS_OK; }

void ms_fail_free(MsFail *f) {
  ms_string_release(&f->message);
  f->message = ms_string_empty();
}

void ms_fail_status(MsFail *f, uint8_t status) {
  ms_fail_free(f);
  f->status = status;
}

void ms_fail_text(MsFail *f, const char *text) {
  ms_fail_free(f);
  f->status = MS_STATUS_FAILED;
  f->message = ms_string_from_span(ms_span_of_text(text));
}

static uint8_t classify(int code) {
  switch (code) {
  case UV_ENOENT: return MS_STATUS_NOT_FOUND;
  case UV_EEXIST: return MS_STATUS_ALREADY_EXISTS;
  case UV_ENOTEMPTY: return MS_STATUS_NOT_EMPTY;
  case UV_ENOTDIR: case UV_EISDIR: case UV_EINVAL: return MS_STATUS_INVALID_INPUT;
  case UV_EACCES: case UV_EPERM: return MS_STATUS_PERMISSION_DENIED;
  case UV_ENOTSUP: case UV_ENOSYS: return MS_STATUS_UNSUPPORTED;
  case UV_EBUSY: case UV_ETXTBSY: return MS_STATUS_BUSY;
  case UV_ENAMETOOLONG: return MS_STATUS_NAME_TOO_LONG;
  case UV_ELOOP: return MS_STATUS_LINK_LOOP;
  case UV_ENOSPC: return MS_STATUS_NO_SPACE;
  case UV_EROFS: return MS_STATUS_READ_ONLY;
  case UV_EXDEV: return MS_STATUS_CROSS_DEVICE;
  case UV_EMFILE: case UV_ENFILE: return MS_STATUS_TOO_MANY_OPEN;
  default: return MS_STATUS_FAILED;
  }
}

void ms_fail_uv_text(MsFail *f, int code, const char *op, MsSpan name) {
  MsStrBuild b = ms_strbuild_new();
  ms_strbuild_append_text(&b, op);
  if (name.len != 0) { ms_strbuild_append_byte(&b, ' '); ms_strbuild_append(&b, name); }
  ms_strbuild_append_text(&b, ": ");
  ms_strbuild_append_text(&b, uv_strerror(code));
  ms_fail_free(f);
  f->status = MS_STATUS_FAILED;
  f->message = ms_strbuild_finish(&b);
  ms_strbuild_free(&b);
}

void ms_fail_uv(MsFail *f, int code, const char *op, MsSpan name) {
  code = ms_sys_fs_refine_error(code, (const char *)name.ptr, name.len);
  const uint8_t st = classify(code);
  if (st != MS_STATUS_FAILED) ms_fail_status(f, st);
  else ms_fail_uv_text(f, code, op, name);
}

uint8_t ms_fail_kill(int code, MsString *err) {
  MsFail f = ms_fail_new();
  if (code == UV_ESRCH) ms_fail_status(&f, MS_STATUS_NOT_FOUND);
  else if (code != 0) ms_fail_uv(&f, code, "kill", ms_span_of(NULL, 0));
  return ms_fail_finish(&f, err);
}

bool ms_fail_cancel_requested(void) { return !ms_pool_on_thread() && ms_cancel_flag() != 0; }

bool ms_fail_poll_cancel(MsFail *f) {
  if (!ms_fail_cancel_requested()) return false;
  ms_fail_text(f, "cancelled");
  return true;
}

uint8_t ms_fail_finish_at(MsFail *f, MsSpan detail, MsString *err) {
  const uint8_t st = f->status;
  *err = ms_string_empty();
  if (st != MS_STATUS_OK && ms_fail_cancel_requested()) {
    ms_fail_free(f);
    return MS_STATUS_CANCELLED;
  }
  if (st == MS_STATUS_FAILED) { *err = f->message; f->message = ms_string_empty(); }
  else if (st != MS_STATUS_OK) *err = ms_string_from_span(detail);
  return st;
}

uint8_t ms_fail_finish(MsFail *f, MsString *err) { return ms_fail_finish_at(f, ms_span_of(NULL, 0), err); }

uint8_t ms_fail_finish_with(uint8_t st, MsString *text, MsString *err) {
  MsFail f = {.status = st, .message = *text};
  *text = ms_string_empty();
  return ms_fail_finish(&f, err);
}
