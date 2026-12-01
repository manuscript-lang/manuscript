/* Owns the Manuscript `extern fn` C ABI bridge over `llvm_inproc.c` (see llvm_shim.h). */
#include "compiler/llvm/llvm_shim.h"

#include "base/ostext.h"
#include "base/strbuild.h"
#include "compiler/llvm/llvm_inproc.h"

enum { SHIM_ERROR_CAP = 2048 };

static _Thread_local char tls_error[SHIM_ERROR_CAP];
static _Thread_local size_t tls_error_len = 0;

static void clear_error(void) {
  tls_error_len = 0;
  tls_error[0] = '\0';
}

static void save_error(MsSpan text) {
  const size_t n = text.len < (SHIM_ERROR_CAP - 1) ? text.len : (SHIM_ERROR_CAP - 1);
  for (size_t i = 0; i < n; i++) {
    tls_error[i] = (char)text.ptr[i];
  }
  tls_error[n] = '\0';
  tls_error_len = n;
}

int64_t ms_llvm_shim_load(const MsString *path) {
  clear_error();
  MsStrBuild why = ms_strbuild_new();
  const bool ok = llvm_load(ms_string_span(path), &why);
  if (!ok) {
    save_error(ms_strbuild_span(&why));
  }
  ms_strbuild_free(&why);
  return ok ? 0 : 1;
}

void ms_llvm_shim_compile(const MsString *library, const MsString *triple, const MsString *pipeline,
                          int64_t codegen_level, uint8_t fast_codegen, uint8_t vectorize, uint8_t verify,
                          uint8_t assembly, const MsBytes *ir, MsBytes *out) {
  clear_error();
  *out = (MsBytes){0};
  const MsSpan pipe_span = ms_string_span(pipeline);
  MsOsText pipe_text = pipe_span.len > 0 ? ms_os_text_new(pipe_span) : (MsOsText){0};
  const LlvmSettings settings = {
      .library = ms_string_span(library),
      .triple = ms_string_span(triple),
      .pipeline = pipe_span.len > 0 ? pipe_text.ptr : NULL,
      .vectorize = vectorize != 0,
      .verify = verify != 0,
      .codegen_level = (int)codegen_level,
      .fast_codegen = fast_codegen != 0,
      .assembly = assembly != 0,
  };
  LlvmBuffer buffer = {0};
  MsStrBuild why = ms_strbuild_new();
  if (llvm_compile(&settings, ms_bytes_span(ir), &buffer, &why)) {
    *out = ms_bytes_from_span(ms_span_of((const uint8_t *)buffer.data, buffer.size));
    llvm_buffer_free(&buffer);
  } else {
    save_error(ms_strbuild_span(&why));
  }
  ms_strbuild_free(&why);
  if (pipe_span.len > 0) {
    ms_os_text_free(&pipe_text);
  }
}

void ms_llvm_shim_error(MsString *out) {
  *out = ms_string_from_span(ms_span_of((const uint8_t *)tls_error, tls_error_len));
  clear_error();
}
