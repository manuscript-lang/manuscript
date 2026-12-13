/* compiler/emit/emit.h: MIR to LLVM IR text and LLVM object generation. */
#ifndef MS_COMPILER_EMIT_EMIT_H
#define MS_COMPILER_EMIT_EMIT_H

#include "base/strbuild.h"
#include "compiler/llvm/llvm_inproc.h"
#include "compiler/mir/mir.h"
#include "compiler/mirdata/mir_cgu.h"
#include "compiler/mirdata/mir_data.h"

typedef struct EmitOptions { bool places; uint32_t wide_leaves, units; size_t unit_bytes; } EmitOptions;

MsSpan emit_host_triple(void);
bool emit_host_windows(void);
bool emit_module(const MirModule *module, const MirData *data, const EmitOptions *options, MsStrBuild *out, MsStrBuild *why);
bool emit_should_split_llvm(const MirModule *module, const EmitOptions *options);
bool emit_cgu(const MirModule *module, const MirData *data, const MirCgu *cgu, bool multi, const EmitOptions *options, MsStrBuild *out, MsStrBuild *why);
void emit_entry_main(const MirModule *module, bool tables, MsStrBuild *out);
void emit_compute_purity(const MirModule *module, uint32_t wide_leaves, uint8_t *out_pure);
MsSpan emit_module_source_name(const MirModule *module);

typedef struct ObjectOptions {
  MsSpan llvm; bool speed, vectorize, verify; MsSpan cpu, features;
  const MirModule *module; const MirCgu *cgu; const MirTableInfo *tables;
} ObjectOptions;

typedef struct ObjectCode { const char *data; size_t size; void *handle; LlvmInlinedScope *scopes; uint32_t nscopes; } ObjectCode;

void link_discard(ObjectCode *code);
MS_NODISCARD MS_NONNULL bool link_generate(const ObjectOptions *options, MsSpan ir, MsSpan object, ObjectCode *code, MsStrBuild *why);
MS_NODISCARD MS_NONNULL bool link_finish(const ObjectOptions *options, MsSpan object, ObjectCode *code, MsStrBuild *why);
MS_NODISCARD MS_NONNULL bool link_emit_tables_set(MsSpan llvm, const MsSpan *table_symbols, uint32_t count, MsSpan object, MsStrBuild *why);

#endif
