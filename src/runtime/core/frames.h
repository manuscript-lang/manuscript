/* Compiler symbol tables (ABI) and frame-pointer/native unwind walks. */
#ifndef MS_RUNTIME_CORE_FRAMES_H
#define MS_RUNTIME_CORE_FRAMES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/safe.h"

typedef struct MsFuncEntry {
  uintptr_t address;
  uint32_t size, name_offset, file_offset, line;
} MsFuncEntry;

typedef struct MsLineEntry {
  uintptr_t pc;
  uint32_t line, file_offset;
} MsLineEntry;

typedef struct MsScopeEntry {
  uint32_t name_offset, file_offset, parent, call_line;
} MsScopeEntry;

typedef struct MsTables {
  uint32_t abi_version, reserved;
  const MsFuncEntry *funcs;
  size_t func_count;
  const MsLineEntry *lines;
  size_t line_count;
  const uint8_t *strings;
  size_t strings_len;
  const uint32_t *line_scopes;
  const MsScopeEntry *scopes;
  size_t scope_count;
} MsTables;

_Static_assert(sizeof(MsFuncEntry) == 24 && sizeof(MsLineEntry) == 16 && sizeof(MsScopeEntry) == 16,
               "the compiler emits these entry sizes");
_Static_assert(sizeof(MsTables) == 8 + 9 * sizeof(void *), "the compiler passes this table block");

enum {
  MS_TABLES_WITH_SCOPES = 3,
  MS_TABLES_SET = 4,
  MS_FRAMES_REPORT_MAX = 32,
  MS_FRAMES_WALK_MAX = 1000000,
  MS_FRAMES_NATIVE_MAX = 64,
};

typedef struct MsTableSet {
  uint32_t abi_version, count;
  const MsTables *parts[];
} MsTableSet;

typedef struct MsFrame {
  const char *file, *function;
  uint32_t line, repeated;
} MsFrame;

typedef struct MsFrameList {
  MsFrame frames[MS_FRAMES_REPORT_MAX];
  size_t count;
  bool truncated;
} MsFrameList;

typedef struct MsStackWindow {
  uintptr_t low, high, chain;
} MsStackWindow;

typedef bool (*MsFrameVisit)(uintptr_t return_address, void *context);

void ms_frames_install(const MsTables *tables);
void ms_frames_release(void);
const MsTables *ms_frames_tables(void);
void ms_frames_walk_chain(uintptr_t fp, MsStackWindow window, MsFrameVisit visit, void *context);
void ms_frames_collect(uintptr_t fp, MsStackWindow window, MsFrameList *list) MS_NONNULL;
const MsFuncEntry *ms_frames_find_function(const MsTables *tables, uintptr_t return_address);

#endif
