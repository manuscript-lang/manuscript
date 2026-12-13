/* compiler/mir/mir_internal.h: shared internal declarations across compiler/mir/. */
#ifndef MS_COMPILER_MIR_MIR_INTERNAL_H
#define MS_COMPILER_MIR_MIR_INTERNAL_H

#include "base/arena.h"
#include "base/message.h"
#include "base/strbuild.h"
#include "compiler/mir/mir.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_builder.h"
#include "compiler/mir/mir_layout.h"
#include "compiler/mir/mir_pass.h"

static inline void mir_put_le32(uint8_t *dst, uint32_t value) {
  for (uint32_t index = 0; index < 4; index++) dst[index] = (uint8_t)(value >> (8 * index));
}

static inline void mir_put_le64(uint8_t *dst, uint64_t value) {
  for (uint32_t index = 0; index < 8; index++) dst[index] = (uint8_t)(value >> (8 * index));
}

bool mir_func_is_raw(const MirFunc *func, bool *closes);

/* ---- shared sorting key (mir_module.c) ---- */

typedef struct MirIdSpan {
  uint32_t id;
  MsSpan name;
} MirIdSpan;

int64_t mir_cmp_id_span(uint8_t *env, const uint8_t *a, const uint8_t *b);

#endif
