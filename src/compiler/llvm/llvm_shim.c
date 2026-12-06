/* Owns the Manuscript `extern fn` C ABI bridge over `llvm_inproc.c` (see llvm_shim.h). */
#define _POSIX_C_SOURCE 200809L

#include "compiler/llvm/llvm_shim.h"

#include <stdatomic.h>

#include "base/alloc.h"
#include "base/ostext.h"
#include "base/strbuild.h"
#include "compiler/llvm/llvm_inproc.h"

/* Last: on Windows uv.h brings in windows.h. */
#include <uv.h>

enum {
  SHIM_ERROR_CAP = 2048,
  SHIM_MAX_WORKERS = 16,
  SHIM_WORKER_STACK = 8 * 1024 * 1024,
};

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

typedef struct LlvmBatchPool {
  const LlvmSettings *settings;
  const MsBytes *irs;
  LlvmBuffer *buffers;
  MsStrBuild *whys;
  bool *oks;
  size_t count;
  atomic_size_t next;
} LlvmBatchPool;

static void run_llvm_batch_worker(void *arg) {
  LlvmBatchPool *pool = arg;
  for (;;) {
    const size_t idx = atomic_fetch_add_explicit(&pool->next, 1, memory_order_relaxed);
    if (idx >= pool->count) {
      return;
    }
    pool->oks[idx] = llvm_compile(pool->settings, ms_bytes_span(&pool->irs[idx]), &pool->buffers[idx],
                                  &pool->whys[idx]);
  }
}

void ms_llvm_shim_compile_batch(const MsString *library, const MsString *triple, const MsString *pipeline,
                                int64_t codegen_level, uint8_t fast_codegen, uint8_t vectorize, uint8_t verify,
                                const MsList *irs, MsList *out_objs) {
  clear_error();
  *out_objs = (MsList){0};
  if (irs == NULL || irs->len == 0) {
    return;
  }
  const size_t count = irs->len;

  MsStrBuild load_why = ms_strbuild_new();
  if (!llvm_load(ms_string_span(library), &load_why)) {
    save_error(ms_strbuild_span(&load_why));
    ms_strbuild_free(&load_why);
    return;
  }
  ms_strbuild_free(&load_why);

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
      .assembly = false,
  };

  const MsBytes *ir_list = (const MsBytes *)(const void *)irs->ptr;
  LlvmBuffer *buffers = ms_alloc_zeroed(count * sizeof *buffers);
  MsStrBuild *whys = ms_alloc_zeroed(count * sizeof *whys);
  bool *oks = ms_alloc_zeroed(count * sizeof *oks);
  for (size_t i = 0; i < count; i++) {
    whys[i] = ms_strbuild_new();
  }

  LlvmBatchPool pool = {
      .settings = &settings,
      .irs = ir_list,
      .buffers = buffers,
      .whys = whys,
      .oks = oks,
      .count = count,
  };
  atomic_init(&pool.next, 0);

  unsigned int cores = uv_available_parallelism();
  if (cores < 1u) cores = 1u;
  size_t workers = (size_t)cores;
  if (workers > count) workers = count;
  if (workers > SHIM_MAX_WORKERS) workers = SHIM_MAX_WORKERS;

  if (workers <= 1) {
    run_llvm_batch_worker(&pool);
  } else {
    uv_thread_t threads[SHIM_MAX_WORKERS];
    size_t started = 0;
    const uv_thread_options_t topts = {
        .flags = UV_THREAD_HAS_STACK_SIZE,
        .stack_size = SHIM_WORKER_STACK,
    };
    for (size_t w = 0; w < workers; w++) {
      if (uv_thread_create_ex(&threads[started], &topts, run_llvm_batch_worker, &pool) == 0) {
        started++;
      }
    }
    if (started == 0) {
      run_llvm_batch_worker(&pool);
    } else {
      for (size_t w = 0; w < started; w++) {
        uv_thread_join(&threads[w]);
      }
    }
  }

  bool all_ok = true;
  for (size_t i = 0; i < count; i++) {
    if (!oks[i]) {
      if (all_ok) {
        save_error(ms_strbuild_span(&whys[i]));
        all_ok = false;
      }
    }
  }

  if (all_ok) {
    MsBytes *dst = (MsBytes *)ms_list_extend(out_objs, sizeof(MsBytes), count);
    for (size_t i = 0; i < count; i++) {
      dst[i] = ms_bytes_from_span(ms_span_of((const uint8_t *)buffers[i].data, buffers[i].size));
    }
  }

  for (size_t i = 0; i < count; i++) {
    llvm_buffer_free(&buffers[i]);
    ms_strbuild_free(&whys[i]);
  }
  ms_free(buffers);
  ms_free(whys);
  ms_free(oks);
  if (pipe_span.len > 0) {
    ms_os_text_free(&pipe_text);
  }
}

void ms_llvm_shim_error(MsString *out) {
  *out = ms_string_from_span(ms_span_of((const uint8_t *)tls_error, tls_error_len));
  clear_error();
}
