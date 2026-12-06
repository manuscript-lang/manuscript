/* compiler/llvm/llvm_shim.h: Manuscript `extern fn` C ABI bridge over `llvm_inproc.h`.
 *
 * Linked into Manuscript compiler binaries via `--link` alongside `libms_base.a` (from the Manuscript runtime).
 * Scalars pass by value; MsString, MsBytes, and MsList pass by const pointer and return through a trailing out pointer. */
#ifndef MS_COMPILER_LLVM_LLVM_SHIM_H
#define MS_COMPILER_LLVM_LLVM_SHIM_H

#include "base/bytes.h"
#include "base/list.h"
#include "base/string.h"

int64_t ms_llvm_shim_load(const MsString *path);

void ms_llvm_shim_compile(const MsString *library, const MsString *triple, const MsString *pipeline,
                          int64_t codegen_level, uint8_t fast_codegen, uint8_t vectorize, uint8_t verify,
                          uint8_t assembly, const MsBytes *ir, MsBytes *out);

void ms_llvm_shim_compile_batch(const MsString *library, const MsString *triple, const MsString *pipeline,
                                int64_t codegen_level, uint8_t fast_codegen, uint8_t vectorize, uint8_t verify,
                                const MsList *irs, MsList *out_objs);

void ms_llvm_shim_error(MsString *out);

#endif
