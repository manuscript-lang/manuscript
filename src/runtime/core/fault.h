/* runtime/core/fault.h: fault reports, posted/raised faults, test fault records, and binary MSFR record v2. */
#ifndef MS_RUNTIME_CORE_FAULT_H
#define MS_RUNTIME_CORE_FAULT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/fault.h"
#include "base/list.h"
#include "base/safe.h"
#include "base/strbuild.h"
#include "runtime/core/frames.h"

typedef enum MsGuardStatus {
  MS_GUARD_OK = 0,
  MS_GUARD_FAULT = 1,
  MS_GUARD_CANCELLED = 2,
} MsGuardStatus;

typedef struct MsFaultNote {
  uint8_t *bytes;
  size_t length;
} MsFaultNote;

MS_LIST_DEFINE(MsFaultNoteList, ms_fault_note_list, MsFaultNote)

typedef struct MsFaultDetail {
  MsFaultKind kind;
  size_t message_length;
  MsFrameList frames;
  MsFrameList started;
  char *started_names;
  MsFaultNoteList notes;
} MsFaultDetail;

typedef struct MsFaultText {
  uint8_t *bytes;
  size_t length;
  MsFaultDetail *detail;
} MsFaultText;

typedef struct MsFaultRecord {
  uint32_t pid;
  MsFaultKind kind;
  MsSpan message;
  const MsFrameList *frames;
  const MsFrameList *started;
  const MsFaultNote *notes;
  size_t note_count;
  bool has_site;
  MsSpan site;
} MsFaultRecord;

void ms_fault_text_release(MsFaultText *text) MS_NONNULL;
MS_NONNULL static inline void ms_fault_text_free(MsFaultText *text) {
  if (text->bytes != NULL || text->detail != NULL) {
    ms_fault_text_release(text);
  }
}
MsFaultText ms_fault_text_clone(const MsFaultText *text) MS_NONNULL;
void ms_fault_text_add_started(MsFaultText *text, MsSpan site) MS_NONNULL_ARGS(1);

MS_NORETURN void ms_fault(MsFaultKind kind, MsSpan message);
MS_NORETURN void ms_fault_text(MsFaultKind kind, const char *message);
void ms_fault_post(MsFaultKind kind, MsSpan message);
void ms_fault_post_built(MsFaultKind kind, MsStrBuild *message) MS_NONNULL;
void ms_fault_post_text(MsFaultKind kind, const char *message);
MS_NORETURN void ms_fault_fatal(MsFaultKind kind, MsSpan message);
MS_NORETURN void ms_fault_exit(MsFaultText *text) MS_NONNULL;
void ms_fault_install_base_hook(void);

size_t ms_fault_record_encode(const MsFaultRecord *record, uint8_t *out, size_t capacity) MS_NONNULL_ARGS(1);
void ms_fault_record_write(MsFaultKind kind, MsSpan message, bool has_site, MsSpan site);

void ms_test_keep_fault(uint64_t capture, const MsFaultText *text);
void ms_test_drop_fault(uint64_t capture);
void ms_test_take_fault(uint64_t capture, uint8_t **bytes, size_t *length);
void ms_test_release_faults(void);

#endif
