/* compiler/emit_cl/cranelift_shim.h: Manuscript `extern fn` C ABI bridge over `cranelift_inproc.h` and `cranelift.h`.
 *
 * Opaque pointers (`cl *`, `cl_fn *`) cross as `uint64_t` handles (avoiding `extern type` `msrt_obj_release`); value
 * handles (`cl_val`, `cl_block`, `cl_slot`, `cl_sig`, `cl_func`, `cl_data`) cross as `uint32_t`; `cl_ovf_result` packs
 * `result` (low 32) and `flag` (high 32) into `uint64_t`; variable-length arrays cross as flat `MsList`s. */
#ifndef MS_COMPILER_EMIT_CL_CRANELIFT_SHIM_H
#define MS_COMPILER_EMIT_CL_CRANELIFT_SHIM_H

#include "base/bytes.h"
#include "base/list.h"
#include "base/string.h"

int64_t ms_cl_load(const MsString *path);
void ms_cl_last_error(MsString *out);

uint64_t ms_cl_new(const MsString *triple, const MsList *keys, const MsList *vals);
void ms_cl_error(uint64_t c, MsString *out);
void ms_cl_free(uint64_t c);

uint32_t ms_cl_sig_new(uint64_t c);
void ms_cl_sig_variadic(uint64_t c, uint32_t sig);
void ms_cl_sig_param(uint64_t c, uint32_t sig, uint32_t ty, uint32_t ext);
void ms_cl_sig_ret(uint64_t c, uint32_t sig, uint32_t ty, uint32_t ext);
uint32_t ms_cl_declare_func(uint64_t c, const MsString *name, uint32_t sig, uint32_t link);
uint32_t ms_cl_declare_data(uint64_t c, const MsString *name, uint32_t link, uint8_t writable, uint8_t tls);
void ms_cl_define_data(uint64_t c, uint32_t data, const MsBytes *bytes, uint32_t len, uint32_t align,
                       const MsList *reloc_offsets, const MsList *reloc_kinds, const MsList *reloc_targets,
                       const MsList *reloc_addends);
void ms_cl_dwarf_file(uint64_t c, uint32_t index, const MsString *path);
void ms_cl_dwarf_dir(uint64_t c, const MsString *dir);
void ms_cl_func_name(uint64_t c, uint32_t func, const MsString *name);

uint64_t ms_cl_fn_new(uint64_t c);
void ms_cl_fn_free(uint64_t f);
void ms_cl_fn_error(uint64_t f, MsString *out);
void ms_cl_fn_begin(uint64_t f, uint32_t func);
int64_t ms_cl_fn_end(uint64_t f);
int64_t ms_cl_wait(uint64_t c);
void ms_cl_srcloc(uint64_t f, uint32_t file, uint32_t line, uint32_t column);
void ms_cl_var(uint64_t f, uint32_t value, const MsString *name, const MsString *type_name, uint32_t size,
               uint32_t encoding, int32_t param);
uint32_t ms_cl_func_addr(uint64_t f, uint32_t func);
uint32_t ms_cl_data_addr(uint64_t f, uint32_t data);
void ms_cl_call(uint64_t f, uint32_t func, const MsList *args, uint32_t nrets, MsList *rets_out);
void ms_cl_call_indirect(uint64_t f, uint32_t sig, uint32_t callee, const MsList *args, uint32_t nrets,
                         MsList *rets_out);
void ms_cl_dump(uint64_t f, MsString *out);

uint32_t ms_cl_block_new(uint64_t f);
uint32_t ms_cl_block_param_add(uint64_t f, uint32_t blk, uint32_t ty);
uint32_t ms_cl_block_param(uint64_t f, uint32_t blk, uint32_t index);
uint32_t ms_cl_entry(uint64_t f);
void ms_cl_enter(uint64_t f, uint32_t blk);
void ms_cl_seal(uint64_t f, uint32_t blk);
void ms_cl_seal_all(uint64_t f);
void ms_cl_cold(uint64_t f, uint32_t blk);

uint32_t ms_cl_stack_slot(uint64_t f, uint32_t size, uint8_t align_shift);
uint32_t ms_cl_stack_addr(uint64_t f, uint32_t slot, int32_t off);
uint32_t ms_cl_sp(uint64_t f);
uint32_t ms_cl_iconst(uint64_t f, uint32_t ty, int64_t k);
uint32_t ms_cl_f32const(uint64_t f, float k);
uint32_t ms_cl_f64const(uint64_t f, double k);
uint32_t ms_cl_unary(uint64_t f, uint32_t op, uint32_t x);
uint32_t ms_cl_binary(uint64_t f, uint32_t op, uint32_t x, uint32_t y);
uint64_t ms_cl_ovf(uint64_t f, uint32_t op, uint32_t x, uint32_t y);
uint32_t ms_cl_cast(uint64_t f, uint32_t op, uint32_t ty, uint32_t x);
uint32_t ms_cl_icmp(uint64_t f, uint32_t cc, uint32_t x, uint32_t y);
uint32_t ms_cl_fcmp(uint64_t f, uint32_t cc, uint32_t x, uint32_t y);
uint32_t ms_cl_select(uint64_t f, uint32_t cond, uint32_t a, uint32_t b);

uint32_t ms_cl_load_mem(uint64_t f, uint32_t ty, uint32_t flags, uint32_t base, int32_t off);
uint32_t ms_cl_load_ext(uint64_t f, uint32_t bits, uint8_t is_signed, uint32_t ty, uint32_t flags, uint32_t base,
                        int32_t off);
void ms_cl_store(uint64_t f, uint32_t flags, uint32_t v, uint32_t base, int32_t off);
void ms_cl_copy(uint64_t f, uint32_t dst, uint32_t src, uint32_t bytes);
void ms_cl_copy_dyn(uint64_t f, uint32_t dst, uint32_t src, uint32_t n);
void ms_cl_fill(uint64_t f, uint32_t dst, uint8_t byte, uint32_t bytes);
void ms_cl_store_trunc(uint64_t f, uint32_t bits, uint32_t flags, uint32_t v, uint32_t base, int32_t off);

uint32_t ms_cl_atomic_load(uint64_t f, uint32_t ty, uint32_t flags, uint32_t addr);
void ms_cl_atomic_store(uint64_t f, uint32_t flags, uint32_t v, uint32_t addr);
uint32_t ms_cl_atomic_rmw(uint64_t f, uint32_t op, uint32_t ty, uint32_t flags, uint32_t addr, uint32_t x);
uint32_t ms_cl_atomic_cas(uint64_t f, uint32_t flags, uint32_t addr, uint32_t expected, uint32_t repl);
void ms_cl_fence(uint64_t f);

void ms_cl_jump(uint64_t f, uint32_t blk, const MsList *args);
void ms_cl_brif(uint64_t f, uint32_t cond, uint32_t t, const MsList *targs, uint32_t e, const MsList *eargs);
void ms_cl_switch(uint64_t f, uint32_t v, uint32_t dflt, const MsList *keys, const MsList *targets);
void ms_cl_ret(uint64_t f, const MsList *args);
void ms_cl_trap(uint64_t f, uint8_t code);

void ms_cl_finish(uint64_t c, MsBytes *out);
void ms_cl_func_info(uint64_t c, uint32_t func, MsList *out_u64_pair);
void ms_cl_func_ranges(uint64_t c, uint32_t func, MsList *out_u32_tuples);

#endif
