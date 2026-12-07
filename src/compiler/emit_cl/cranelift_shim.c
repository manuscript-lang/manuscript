/* Owns the Manuscript `extern fn` C ABI bridge over `cranelift_inproc.c` and `cranelift.h` (see cranelift_shim.h). */
#include "compiler/emit_cl/cranelift_shim.h"

#include <string.h>

#include "base/alloc.h"
#include "base/ostext.h"
#include "base/strbuild.h"
#include "compiler/emit_cl/cranelift_inproc.h"

_Static_assert(sizeof(cl_val) == sizeof(uint32_t), "cl_val matches uint32_t");
_Static_assert(sizeof(cl_block) == sizeof(uint32_t), "cl_block matches uint32_t");
_Static_assert(sizeof(uintptr_t) <= sizeof(uint64_t), "opaque handles fit in uint64_t");

enum { CL_SHIM_ERROR_CAP = 2048 };

static _Thread_local char cl_tls_error[CL_SHIM_ERROR_CAP];
static _Thread_local size_t cl_tls_error_len = 0;

static cl *as_cl(uint64_t h) { return (cl *)(uintptr_t)h; }
static cl_fn *as_fn(uint64_t h) { return (cl_fn *)(uintptr_t)h; }

static void cl_clear_error(void) {
  cl_tls_error_len = 0;
  cl_tls_error[0] = '\0';
}

static void cl_save_error(MsSpan text) {
  const size_t n = text.len < (CL_SHIM_ERROR_CAP - 1) ? text.len : (CL_SHIM_ERROR_CAP - 1);
  for (size_t i = 0; i < n; i++) {
    cl_tls_error[i] = (char)text.ptr[i];
  }
  cl_tls_error[n] = '\0';
  cl_tls_error_len = n;
}

static void cstr_to_string(const char *s, MsString *out) {
  if (s == NULL) {
    *out = ms_string_empty();
    return;
  }
  *out = ms_string_from_span(ms_span_of_text(s));
}

int64_t ms_cl_load(const MsString *path) {
  cl_clear_error();
  MsStrBuild why = ms_strbuild_new();
  const bool ok = cranelift_load(ms_string_span(path), &why);
  if (!ok) {
    cl_save_error(ms_strbuild_span(&why));
  }
  ms_strbuild_free(&why);
  return ok ? 0 : 1;
}

void ms_cl_last_error(MsString *out) {
  *out = ms_string_from_span(ms_span_of((const uint8_t *)cl_tls_error, cl_tls_error_len));
  cl_clear_error();
}

uint64_t ms_cl_new(const MsString *triple, const MsList *keys, const MsList *vals) {
  const MsSpan triple_span = ms_string_span(triple);
  MsOsText triple_text = triple_span.len > 0 ? ms_os_text_new(triple_span) : (MsOsText){0};
  const size_t n = keys->len < vals->len ? keys->len : vals->len;
  MsOsText *kbuf = n > 0 ? ms_alloc_zeroed(n * sizeof(MsOsText)) : NULL;
  MsOsText *vbuf = n > 0 ? ms_alloc_zeroed(n * sizeof(MsOsText)) : NULL;
  const char **kptrs = n > 0 ? ms_alloc_zeroed(n * sizeof(const char *)) : NULL;
  const char **vptrs = n > 0 ? ms_alloc_zeroed(n * sizeof(const char *)) : NULL;
  const MsString *klist = (const MsString *)(const void *)keys->ptr;
  const MsString *vlist = (const MsString *)(const void *)vals->ptr;
  for (size_t i = 0; i < n; i++) {
    kbuf[i] = ms_os_text_new(ms_string_span(&klist[i]));
    vbuf[i] = ms_os_text_new(ms_string_span(&vlist[i]));
    kptrs[i] = kbuf[i].ptr;
    vptrs[i] = vbuf[i].ptr;
  }
  cl *c = cl_new(triple_span.len > 0 ? triple_text.ptr : NULL, (uint32_t)n, kptrs, vptrs);
  for (size_t i = 0; i < n; i++) {
    ms_os_text_free(&kbuf[i]);
    ms_os_text_free(&vbuf[i]);
  }
  ms_free(kbuf);
  ms_free(vbuf);
  ms_free(kptrs);
  ms_free(vptrs);
  if (triple_span.len > 0) {
    ms_os_text_free(&triple_text);
  }
  return (uint64_t)(uintptr_t)c;
}

void ms_cl_error(uint64_t c, MsString *out) { cstr_to_string(cl_error(as_cl(c)), out); }
void ms_cl_free(uint64_t c) { cl_free(as_cl(c)); }

uint32_t ms_cl_sig_new(uint64_t c) { return cl_sig_new(as_cl(c)).id; }
void ms_cl_sig_variadic(uint64_t c, uint32_t sig) { cl_sig_variadic(as_cl(c), (cl_sig){sig}); }
void ms_cl_sig_param(uint64_t c, uint32_t sig, uint32_t ty, uint32_t ext) {
  cl_sig_param(as_cl(c), (cl_sig){sig}, (cl_type)ty, (cl_ext)ext);
}
void ms_cl_sig_ret(uint64_t c, uint32_t sig, uint32_t ty, uint32_t ext) {
  cl_sig_ret(as_cl(c), (cl_sig){sig}, (cl_type)ty, (cl_ext)ext);
}

uint32_t ms_cl_declare_func(uint64_t c, const MsString *name, uint32_t sig, uint32_t link) {
  MsOsText text = ms_os_text_new(ms_string_span(name));
  const cl_func f = cl_declare_func(as_cl(c), text.ptr, (cl_sig){sig}, (cl_linkage)link);
  ms_os_text_free(&text);
  return f.id;
}

uint32_t ms_cl_declare_data(uint64_t c, const MsString *name, uint32_t link, uint8_t writable, uint8_t tls) {
  MsOsText text = ms_os_text_new(ms_string_span(name));
  const cl_data d = cl_declare_data(as_cl(c), text.ptr, (cl_linkage)link, writable != 0, tls != 0);
  ms_os_text_free(&text);
  return d.id;
}

void ms_cl_define_data(uint64_t c, uint32_t data, const MsBytes *bytes, uint32_t len, uint32_t align,
                       const MsList *reloc_offsets, const MsList *reloc_kinds, const MsList *reloc_targets,
                       const MsList *reloc_addends) {
  size_t n = reloc_offsets->len;
  if (reloc_kinds->len < n) n = reloc_kinds->len;
  if (reloc_targets->len < n) n = reloc_targets->len;
  if (reloc_addends->len < n) n = reloc_addends->len;
  cl_reloc *relocs = n > 0 ? ms_alloc_zeroed(n * sizeof(cl_reloc)) : NULL;
  const uint32_t *offs = (const uint32_t *)(const void *)reloc_offsets->ptr;
  const uint32_t *kinds = (const uint32_t *)(const void *)reloc_kinds->ptr;
  const uint32_t *targets = (const uint32_t *)(const void *)reloc_targets->ptr;
  const int64_t *addends = (const int64_t *)(const void *)reloc_addends->ptr;
  for (size_t i = 0; i < n; i++) {
    relocs[i] = (cl_reloc){.offset = offs[i], .kind = kinds[i], .target = targets[i], .addend = addends[i]};
  }
  const uint8_t *raw = bytes->len > 0 ? bytes->ptr : NULL;
  cl_define_data(as_cl(c), (cl_data){data}, raw, len, align, relocs, (uint32_t)n);
  ms_free(relocs);
}

void ms_cl_dwarf_file(uint64_t c, uint32_t index, const MsString *path) {
  MsOsText text = ms_os_text_new(ms_string_span(path));
  cl_dwarf_file(as_cl(c), index, text.ptr);
  ms_os_text_free(&text);
}

void ms_cl_dwarf_dir(uint64_t c, const MsString *dir) {
  MsOsText text = ms_os_text_new(ms_string_span(dir));
  cl_dwarf_dir(as_cl(c), text.ptr);
  ms_os_text_free(&text);
}

void ms_cl_func_name(uint64_t c, uint32_t func, const MsString *name) {
  MsOsText text = ms_os_text_new(ms_string_span(name));
  cl_func_name(as_cl(c), (cl_func){func}, text.ptr);
  ms_os_text_free(&text);
}

uint64_t ms_cl_fn_new(uint64_t c) { return (uint64_t)(uintptr_t)cl_fn_new(as_cl(c)); }
void ms_cl_fn_free(uint64_t f) { cl_fn_free(as_fn(f)); }
void ms_cl_fn_error(uint64_t f, MsString *out) { cstr_to_string(cl_fn_error(as_fn(f)), out); }
void ms_cl_fn_begin(uint64_t f, uint32_t func) { cl_fn_begin(as_fn(f), (cl_func){func}); }
int64_t ms_cl_fn_end(uint64_t f) { return (int64_t)cl_fn_end(as_fn(f)); }
int64_t ms_cl_wait(uint64_t c) { return (int64_t)cl_wait(as_cl(c)); }
void ms_cl_srcloc(uint64_t f, uint32_t file, uint32_t line, uint32_t column) { cl_srcloc(as_fn(f), file, line, column); }

void ms_cl_var(uint64_t f, uint32_t value, const MsString *name, const MsString *type_name, uint32_t size,
               uint32_t encoding, int32_t param) {
  MsOsText ntext = ms_os_text_new(ms_string_span(name));
  MsOsText ttext = ms_os_text_new(ms_string_span(type_name));
  cl_var(as_fn(f), (cl_val){value}, ntext.ptr, ttext.ptr, size, encoding, param);
  ms_os_text_free(&ntext);
  ms_os_text_free(&ttext);
}

uint32_t ms_cl_func_addr(uint64_t f, uint32_t func) { return cl_func_addr(as_fn(f), (cl_func){func}).id; }
uint32_t ms_cl_data_addr(uint64_t f, uint32_t data) { return cl_data_addr(as_fn(f), (cl_data){data}).id; }

void ms_cl_call(uint64_t f, uint32_t func, const MsList *args, uint32_t nrets, MsList *rets_out) {
  *rets_out = (MsList){0};
  cl_val *rets = nrets > 0 ? (cl_val *)ms_list_extend(rets_out, sizeof(uint32_t), nrets) : NULL;
  if (rets) memset(rets, 0, sizeof(uint32_t) * nrets);
  cl_call(as_fn(f), (cl_func){func}, (const cl_val *)(const void *)args->ptr, (uint32_t)args->len, rets);
}

void ms_cl_call_indirect(uint64_t f, uint32_t sig, uint32_t callee, const MsList *args, uint32_t nrets,
                         MsList *rets_out) {
  *rets_out = (MsList){0};
  cl_val *rets = nrets > 0 ? (cl_val *)ms_list_extend(rets_out, sizeof(uint32_t), nrets) : NULL;
  if (rets) memset(rets, 0, sizeof(uint32_t) * nrets);
  cl_call_indirect(as_fn(f), (cl_sig){sig}, (cl_val){callee}, (const cl_val *)(const void *)args->ptr,
                   (uint32_t)args->len, rets);
}

void ms_cl_dump(uint64_t f, MsString *out) { cstr_to_string(cl_dump(as_fn(f)), out); }

uint32_t ms_cl_block_new(uint64_t f) { return cl_block_new(as_fn(f)).id; }
uint32_t ms_cl_block_param_add(uint64_t f, uint32_t blk, uint32_t ty) {
  return cl_block_param_add(as_fn(f), (cl_block){blk}, (cl_type)ty).id;
}
uint32_t ms_cl_block_param(uint64_t f, uint32_t blk, uint32_t index) {
  return cl_block_param(as_fn(f), (cl_block){blk}, index).id;
}
uint32_t ms_cl_entry(uint64_t f) { return cl_entry(as_fn(f)).id; }
void ms_cl_enter(uint64_t f, uint32_t blk) { cl_enter(as_fn(f), (cl_block){blk}); }
void ms_cl_seal(uint64_t f, uint32_t blk) { cl_seal(as_fn(f), (cl_block){blk}); }
void ms_cl_seal_all(uint64_t f) { cl_seal_all(as_fn(f)); }
void ms_cl_cold(uint64_t f, uint32_t blk) { cl_cold(as_fn(f), (cl_block){blk}); }

uint32_t ms_cl_stack_slot(uint64_t f, uint32_t size, uint8_t align_shift) {
  return cl_stack_slot(as_fn(f), size, align_shift).id;
}
uint32_t ms_cl_stack_addr(uint64_t f, uint32_t slot, int32_t off) {
  return cl_stack_addr(as_fn(f), (cl_slot){slot}, off).id;
}
uint32_t ms_cl_sp(uint64_t f) { return cl_sp(as_fn(f)).id; }
uint32_t ms_cl_iconst(uint64_t f, uint32_t ty, int64_t k) { return cl_iconst(as_fn(f), (cl_type)ty, k).id; }
uint32_t ms_cl_f32const(uint64_t f, float k) { return cl_f32const(as_fn(f), k).id; }
uint32_t ms_cl_f64const(uint64_t f, double k) { return cl_f64const(as_fn(f), k).id; }
uint32_t ms_cl_unary(uint64_t f, uint32_t op, uint32_t x) { return cl_unary(as_fn(f), (cl_unop)op, (cl_val){x}).id; }
uint32_t ms_cl_binary(uint64_t f, uint32_t op, uint32_t x, uint32_t y) {
  return cl_binary(as_fn(f), (cl_binop)op, (cl_val){x}, (cl_val){y}).id;
}
uint64_t ms_cl_ovf(uint64_t f, uint32_t op, uint32_t x, uint32_t y) {
  const cl_ovf_result r = cl_ovf(as_fn(f), (cl_ovfop)op, (cl_val){x}, (cl_val){y});
  return (uint64_t)r.result.id | ((uint64_t)r.flag.id << 32);
}
uint32_t ms_cl_cast(uint64_t f, uint32_t op, uint32_t ty, uint32_t x) {
  return cl_cast(as_fn(f), (cl_castop)op, (cl_type)ty, (cl_val){x}).id;
}
uint32_t ms_cl_icmp(uint64_t f, uint32_t cc, uint32_t x, uint32_t y) {
  return cl_icmp(as_fn(f), (cl_icmp_cc)cc, (cl_val){x}, (cl_val){y}).id;
}
uint32_t ms_cl_fcmp(uint64_t f, uint32_t cc, uint32_t x, uint32_t y) {
  return cl_fcmp(as_fn(f), (cl_fcmp_cc)cc, (cl_val){x}, (cl_val){y}).id;
}
uint32_t ms_cl_select(uint64_t f, uint32_t cond, uint32_t a, uint32_t b) {
  return cl_select(as_fn(f), (cl_val){cond}, (cl_val){a}, (cl_val){b}).id;
}

uint32_t ms_cl_load_mem(uint64_t f, uint32_t ty, uint32_t flags, uint32_t base, int32_t off) {
  return cl_load(as_fn(f), (cl_type)ty, flags, (cl_val){base}, off).id;
}
uint32_t ms_cl_load_ext(uint64_t f, uint32_t bits, uint8_t is_signed, uint32_t ty, uint32_t flags, uint32_t base,
                        int32_t off) {
  return cl_load_ext(as_fn(f), bits, is_signed != 0, (cl_type)ty, flags, (cl_val){base}, off).id;
}
void ms_cl_store(uint64_t f, uint32_t flags, uint32_t v, uint32_t base, int32_t off) {
  cl_store(as_fn(f), flags, (cl_val){v}, (cl_val){base}, off);
}
void ms_cl_copy(uint64_t f, uint32_t dst, uint32_t src, uint32_t bytes) {
  cl_copy(as_fn(f), (cl_val){dst}, (cl_val){src}, bytes);
}
void ms_cl_copy_dyn(uint64_t f, uint32_t dst, uint32_t src, uint32_t n) {
  cl_copy_dyn(as_fn(f), (cl_val){dst}, (cl_val){src}, (cl_val){n});
}
void ms_cl_fill(uint64_t f, uint32_t dst, uint8_t byte, uint32_t bytes) {
  cl_fill(as_fn(f), (cl_val){dst}, byte, bytes);
}
void ms_cl_store_trunc(uint64_t f, uint32_t bits, uint32_t flags, uint32_t v, uint32_t base, int32_t off) {
  cl_store_trunc(as_fn(f), bits, flags, (cl_val){v}, (cl_val){base}, off);
}

uint32_t ms_cl_atomic_load(uint64_t f, uint32_t ty, uint32_t flags, uint32_t addr) {
  return cl_atomic_load(as_fn(f), (cl_type)ty, flags, (cl_val){addr}).id;
}
void ms_cl_atomic_store(uint64_t f, uint32_t flags, uint32_t v, uint32_t addr) {
  cl_atomic_store(as_fn(f), flags, (cl_val){v}, (cl_val){addr});
}
uint32_t ms_cl_atomic_rmw(uint64_t f, uint32_t op, uint32_t ty, uint32_t flags, uint32_t addr, uint32_t x) {
  return cl_atomic_rmw(as_fn(f), (cl_rmwop)op, (cl_type)ty, flags, (cl_val){addr}, (cl_val){x}).id;
}
uint32_t ms_cl_atomic_cas(uint64_t f, uint32_t flags, uint32_t addr, uint32_t expected, uint32_t repl) {
  return cl_atomic_cas(as_fn(f), flags, (cl_val){addr}, (cl_val){expected}, (cl_val){repl}).id;
}
void ms_cl_fence(uint64_t f) { cl_fence(as_fn(f)); }

void ms_cl_jump(uint64_t f, uint32_t blk, const MsList *args) {
  cl_jump(as_fn(f), (cl_block){blk}, (const cl_val *)(const void *)args->ptr, (uint32_t)args->len);
}
void ms_cl_brif(uint64_t f, uint32_t cond, uint32_t t, const MsList *targs, uint32_t e, const MsList *eargs) {
  cl_brif(as_fn(f), (cl_val){cond}, (cl_block){t}, (const cl_val *)(const void *)targs->ptr, (uint32_t)targs->len,
          (cl_block){e}, (const cl_val *)(const void *)eargs->ptr, (uint32_t)eargs->len);
}
void ms_cl_switch(uint64_t f, uint32_t v, uint32_t dflt, const MsList *keys, const MsList *targets) {
  const size_t n = keys->len < targets->len ? keys->len : targets->len;
  cl_switch(as_fn(f), (cl_val){v}, (cl_block){dflt}, (const uint64_t *)(const void *)keys->ptr,
            (const cl_block *)(const void *)targets->ptr, (uint32_t)n);
}
void ms_cl_ret(uint64_t f, const MsList *args) {
  cl_ret(as_fn(f), (const cl_val *)(const void *)args->ptr, (uint32_t)args->len);
}
void ms_cl_trap(uint64_t f, uint8_t code) { cl_trap(as_fn(f), code); }

void ms_cl_finish(uint64_t c, MsBytes *out) {
  size_t len = 0;
  const uint8_t *raw = cl_finish(as_cl(c), &len);
  if (raw == NULL) {
    *out = (MsBytes){0};
    return;
  }
  *out = ms_bytes_from_span(ms_span_of(raw, len));
}

void ms_cl_func_info(uint64_t c, uint32_t func, MsList *out_u64_pair) {
  *out_u64_pair = (MsList){0};
  uint64_t offset = 0;
  uint32_t size = 0;
  cl_func_info(as_cl(c), (cl_func){func}, &offset, &size);
  uint64_t *pair = (uint64_t *)ms_list_extend(out_u64_pair, sizeof(uint64_t), 2);
  pair[0] = offset;
  pair[1] = (uint64_t)size;
}

void ms_cl_func_ranges(uint64_t c, uint32_t func, MsList *out_u32_tuples) {
  *out_u32_tuples = (MsList){0};
  uint32_t n = 0;
  const cl_code_range *ranges = cl_func_ranges(as_cl(c), (cl_func){func}, &n);
  if (ranges == NULL || n == 0) {
    return;
  }
  uint32_t *dst = (uint32_t *)ms_list_extend(out_u32_tuples, sizeof(uint32_t), (size_t)n * 5);
  for (uint32_t i = 0; i < n; i++) {
    dst[i * 5 + 0] = ranges[i].off;
    dst[i * 5 + 1] = ranges[i].end;
    dst[i * 5 + 2] = ranges[i].file;
    dst[i * 5 + 3] = ranges[i].line;
    dst[i * 5 + 4] = ranges[i].column;
  }
}
