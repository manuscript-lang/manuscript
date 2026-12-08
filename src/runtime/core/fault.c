/* fault.c: fault raising/posting, report rendering, MSFR binary encoding, kept test faults, and fault ABI. */
#include "runtime/core/fault.h"
#include "runtime/core/fault_abi.h"

#include "abi/status.h"
#include "base/alloc.h"
#include "base/fatal.h"
#include "base/strbuild.h"
#include "runtime/core/scheduler.h"
#include "runtime/sys/spin.h"
#include "runtime/sys/sys.h"

#define MS_NOINLINE __attribute__((noinline))

enum {
  RECORD_VERSION = 2,
  FLAG_TRUNCATED = 1,
  FLAG_HAS_SITE = 2,
  SMALL_RECORD_BYTES = 1024,
  FATAL_RECORD_MESSAGE_BYTES = 512,
};

/* ---- MSFR v2 record encoder & writer ---- */

typedef struct {
  uint8_t *out;
  size_t capacity, length;
} Cursor;

static void put_bytes(Cursor *c, const uint8_t *bytes, size_t count) {
  if (c->length <= c->capacity && count <= c->capacity - c->length) {
    __builtin_memcpy(c->out + c->length, bytes, count);
  }
  c->length += count;
}

static void put_u8(Cursor *c, uint8_t v) { put_bytes(c, &v, 1); }

static void put_u32(Cursor *c, uint32_t v) {
  const uint8_t bytes[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
  put_bytes(c, bytes, sizeof bytes);
}

static uint32_t wire_len(size_t n) { return n > UINT32_MAX ? UINT32_MAX : (uint32_t)n; }

static void put_span(Cursor *c, MsSpan s) {
  put_u32(c, wire_len(s.len));
  put_bytes(c, s.ptr, s.len);
}

static void put_frames(Cursor *c, const MsFrameList *list) {
  put_u32(c, wire_len(list == NULL ? 0 : list->count));
  if (list == NULL) {
    return;
  }
  for (size_t i = 0; i < list->count; i++) {
    put_span(c, ms_span_of_text(list->frames[i].file));
    put_u32(c, list->frames[i].line);
    put_span(c, ms_span_of_text(list->frames[i].function));
    put_u32(c, list->frames[i].repeated);
  }
}

size_t ms_fault_record_encode(const MsFaultRecord *record, uint8_t *out, size_t capacity) {
  Cursor c = {.out = out, .capacity = capacity};
  static const uint8_t magic[4] = {'M', 'S', 'F', 'R'};
  put_bytes(&c, magic, sizeof magic);
  put_u8(&c, RECORD_VERSION);
  put_u32(&c, record->pid);
  put_u8(&c, (uint8_t)record->kind);
  const bool truncated = record->frames != NULL && record->frames->truncated;
  put_u8(&c, (uint8_t)((truncated ? FLAG_TRUNCATED : 0) | (record->has_site ? FLAG_HAS_SITE : 0)));
  put_span(&c, record->message);
  put_frames(&c, record->frames);
  put_frames(&c, record->started);
  put_u32(&c, wire_len(record->note_count));
  for (size_t i = 0; i < record->note_count; i++) {
    put_span(&c, ms_span_of(record->notes[i].bytes, record->notes[i].length));
  }
  if (record->has_site) {
    put_span(&c, record->site);
  }
  return c.length;
}

static uint8_t *encode_alloc(const MsFaultRecord *record, size_t *out_len) {
  const size_t needed = ms_fault_record_encode(record, NULL, 0);
  uint8_t *const buf = ms_alloc(needed);
  (void)ms_fault_record_encode(record, buf, needed);
  *out_len = needed;
  return buf;
}

static MsFaultRecord record_of(const MsFaultText *text) {
  const MsFaultDetail *const d = text->detail;
  return (MsFaultRecord){
    .pid = ms_sys_process_id(),
    .kind = d != NULL ? d->kind : MS_FAULT_KIND_FAULT,
    .message = ms_span_of(text->bytes, d != NULL ? d->message_length : text->length),
    .frames = d != NULL ? &d->frames : NULL,
    .started = d != NULL ? &d->started : NULL,
    .notes = d != NULL ? d->notes.ptr : NULL,
    .note_count = d != NULL ? d->notes.len : 0,
  };
}

void ms_fault_record_write(MsFaultKind kind, MsSpan message, bool has_site, MsSpan site) {
  const MsFaultRecord record = {
    .pid = ms_sys_process_id(), .kind = kind, .message = message, .has_site = has_site, .site = site};
  uint8_t small[SMALL_RECORD_BYTES];
  const size_t needed = ms_fault_record_encode(&record, small, sizeof small);
  if (needed <= sizeof small) {
    ms_sys_fault_record_write(ms_span_of(small, needed));
    return;
  }
  size_t len = 0;
  uint8_t *const large = encode_alloc(&record, &len);
  ms_sys_fault_record_write(ms_span_of(large, len));
  ms_free(large);
}

/* ---- kept faults for test captures ---- */

typedef struct {
  uint64_t capture;
  uint8_t *bytes;
  size_t length;
} KeptFault;

MS_LIST_DEFINE(KeptList, kept_list, KeptFault)

static struct {
  MsSpin lock;
  KeptList list;
} kept = {.lock = MS_SPIN_INIT};

void ms_test_keep_fault(uint64_t capture, const MsFaultText *text) {
  const MsFaultRecord record = record_of(text);
  size_t needed = 0;
  uint8_t *const bytes = encode_alloc(&record, &needed);
  ms_spin_lock(&kept.lock);
  size_t at = 0;
  while (at < kept.list.len && kept.list.ptr[at].capture != capture) {
    at++;
  }
  const KeptFault entry = {.capture = capture, .bytes = bytes, .length = needed};
  if (at < kept.list.len) {
    ms_free(kept.list.ptr[at].bytes);
    kept.list.ptr[at] = entry;
  } else {
    kept_list_push(&kept.list, entry);
  }
  ms_spin_unlock(&kept.lock);
}

void ms_test_take_fault(uint64_t capture, uint8_t **bytes, size_t *length) {
  *bytes = NULL;
  *length = 0;
  ms_spin_lock(&kept.lock);
  for (size_t at = 0; at < kept.list.len; at++) {
    if (kept.list.ptr[at].capture == capture) {
      *bytes = kept.list.ptr[at].bytes;
      *length = kept.list.ptr[at].length;
      kept.list.ptr[at] = kept.list.ptr[--kept.list.len];
      break;
    }
  }
  ms_spin_unlock(&kept.lock);
}

void ms_test_drop_fault(uint64_t capture) {
  uint8_t *bytes = NULL;
  size_t length = 0;
  ms_test_take_fault(capture, &bytes, &length);
  ms_free(bytes);
}

void ms_test_release_faults(void) {
  ms_spin_lock(&kept.lock);
  for (size_t at = 0; at < kept.list.len; at++) {
    ms_free(kept.list.ptr[at].bytes);
  }
  kept_list_free(&kept.list);
  ms_spin_unlock(&kept.lock);
}

/* ---- fault text & reporting ---- */

static void render_frames(MsStrBuild *out, const MsFrameList *list) {
  for (size_t i = 0; i < list->count; i++) {
    const MsFrame *const frame = &list->frames[i];
    ms_strbuild_append_text(out, "\n  at ");
    ms_strbuild_append_text(out, frame->file);
    ms_strbuild_append_text(out, ":");
    ms_strbuild_append_u64(out, frame->line);
    ms_strbuild_append_text(out, " in ");
    ms_strbuild_append_text(out, frame->function);
    if (frame->repeated > 0) {
      ms_strbuild_append_text(out, "\n  ... previous frame repeated ");
      ms_strbuild_append_u64(out, frame->repeated);
      ms_strbuild_append_text(out, " more times");
    }
  }
  if (list->truncated) {
    ms_strbuild_append_text(out, "\n  ... outer frames omitted");
  }
}

static void add_note(MsFaultDetail *detail, MsSpan message) {
  uint8_t *const copy = ms_alloc(message.len == 0 ? 1 : message.len);
  if (message.len > 0) {
    __builtin_memcpy(copy, message.ptr, message.len);
  }
  ms_fault_note_list_push(&detail->notes, (MsFaultNote){.bytes = copy, .length = message.len});
}

static void set_started(MsFaultDetail *detail, MsSpan file, uint32_t line, MsSpan function) {
  char *const names = ms_alloc(file.len + function.len + 2);
  __builtin_memcpy(names, file.ptr, file.len);
  names[file.len] = 0;
  __builtin_memcpy(names + file.len + 1, function.ptr, function.len);
  names[file.len + 1 + function.len] = 0;
  ms_free(detail->started_names);
  detail->started_names = names;
  detail->started = (MsFrameList){.frames = {{.file = names, .function = names + file.len + 1, .line = line}}, .count = 1};
}

void ms_fault_text_release(MsFaultText *text) {
  ms_free(text->bytes);
  MsFaultDetail *const d = text->detail;
  if (d != NULL) {
    for (size_t i = 0; i < d->notes.len; i++) {
      ms_free(d->notes.ptr[i].bytes);
    }
    ms_fault_note_list_free(&d->notes);
    ms_free(d->started_names);
    ms_free(d);
  }
  *text = (MsFaultText){0};
}

MsFaultText ms_fault_text_clone(const MsFaultText *text) {
  MsFaultText copy = {.length = text->length};
  if (text->bytes != NULL) {
    copy.bytes = ms_alloc(text->length == 0 ? 1 : text->length);
    __builtin_memcpy(copy.bytes, text->bytes, text->length);
  }
  if (text->detail != NULL) {
    copy.detail = ms_alloc_zeroed(sizeof *copy.detail);
    *copy.detail = *text->detail;
    copy.detail->notes = (MsFaultNoteList){0};
    copy.detail->started_names = NULL;
    if (text->detail->started.count != 0 && text->detail->started_names != NULL) {
      const MsFrame *const frame = &text->detail->started.frames[0];
      set_started(copy.detail, ms_span_of_text(frame->file), frame->line, ms_span_of_text(frame->function));
    }
    for (size_t i = 0; i < text->detail->notes.len; i++) {
      add_note(copy.detail, ms_span_of(text->detail->notes.ptr[i].bytes, text->detail->notes.ptr[i].length));
    }
  }
  return copy;
}

static void flush_output(void) {
  const MsSched *const sched = ms_sched_if_any();
  if (sched != NULL && sched->hooks.flush_output != NULL) {
    sched->hooks.flush_output();
  }
}

void ms_fault_exit(MsFaultText *text) {
  MsSched *const sched = ms_sched();
  ms_task_running()->unwind.reporting = true;
  const MsFaultKind kind = text->detail == NULL ? MS_FAULT_KIND_FAULT : text->detail->kind;
  MsStrBuild line = ms_strbuild_new();
  ms_strbuild_append(&line, ms_span_of(text->bytes, text->length));
  ms_strbuild_append_text(&line, "\n");
  flush_output();
  ms_sys_stderr_write(ms_strbuild_span(&line));
  const MsFaultRecord record = record_of(text);
  size_t needed = 0;
  uint8_t *const encoded = encode_alloc(&record, &needed);
  ms_sys_fault_record_write(ms_span_of(encoded, needed));
  ms_free(encoded);
  sched->hooks.exit_process(ms_fault_exit_status(kind));
  for (;;) {
  }
}

void ms_fault_fatal(MsFaultKind kind, MsSpan message) {
  flush_output();
  ms_sys_stderr_write(message);
  ms_sys_stderr_write(ms_span_of_text("\n"));
  const size_t kept_len = message.len < FATAL_RECORD_MESSAGE_BYTES ? message.len : FATAL_RECORD_MESSAGE_BYTES;
  ms_fault_record_write(kind, ms_span_of(message.ptr, kept_len), false, ms_span_of(NULL, 0));
  ms_sys_exit_now(ms_fault_exit_status(kind));
}

static void trim_library_frames(MsFrameList *list) {
  size_t first = 0;
  while (first < list->count && ms_span_starts_with_text(ms_span_of_text(list->frames[first].file), "@std/internal/")) {
    first++;
  }
  if (first > 0 && first < list->count) {
    __builtin_memmove(list->frames, list->frames + first, (list->count - first) * sizeof list->frames[0]);
    list->count -= first;
  }
  if (list->truncated) {
    return;
  }
  size_t last = list->count;
  while (last > 0 && ms_span_starts_with_text(ms_span_of_text(list->frames[last - 1].file), "@std/")) {
    last--;
  }
  if (last > 0) {
    list->count = last;
  }
}

static MsFaultText build_report(const MsUnwind *unwind, MsFaultKind kind, MsSpan message, void *owned, uintptr_t fp) {
  MsStrBuild text = ms_strbuild_new();
  MsFaultDetail *const detail = ms_alloc_zeroed(sizeof *detail);
  detail->kind = kind;
  detail->message_length = message.len;
  ms_strbuild_append(&text, message);
  ms_free(owned);
  const MsStackWindow window = {.low = unwind->stack_low, .high = unwind->stack_high, .chain = unwind->stack_chain};
  ms_frames_collect(fp, window, &detail->frames);
  trim_library_frames(&detail->frames);
  render_frames(&text, &detail->frames);
  return (MsFaultText){.bytes = text.bytes.ptr, .length = text.bytes.len, .detail = detail};
}

MS_NORETURN MS_NOINLINE static void raise_fault(MsFaultKind kind, MsSpan message, bool out_of_memory, void *owned) {
  MsUnwind *const unwind = &ms_task_running()->unwind;
  (void)out_of_memory;
  if (unwind->reporting) {
    ms_fault_fatal(kind, message);
  }
  unwind->reporting = true;
  MsFaultText text = build_report(unwind, kind, message, owned, (uintptr_t)__builtin_frame_address(0));
  unwind->reporting = false;
  ms_fault_exit(&text);
}

MS_NOINLINE static void post_fault(MsFaultKind kind, MsSpan message, void *owned) {
  MsUnwind *const unwind = &ms_task_running()->unwind;
  if (unwind->pending.detail != NULL) {
    add_note(unwind->pending.detail, message);
    ms_free(owned);
    ms_cancel_deliver();
    return;
  }
  unwind->pending = build_report(unwind, kind, message, owned, (uintptr_t)__builtin_frame_address(0));
  ms_cancel_deliver();
}

void ms_fault_post(MsFaultKind kind, MsSpan message) { post_fault(kind, message, NULL); }
void ms_fault_post_built(MsFaultKind kind, MsStrBuild *message) {
  post_fault(kind, ms_strbuild_span(message), message->bytes.ptr);
}
void ms_fault_post_text(MsFaultKind kind, const char *message) { post_fault(kind, ms_span_of_text(message), NULL); }
void ms_fault(MsFaultKind kind, MsSpan message) { raise_fault(kind, message, false, NULL); }
void ms_fault_text(MsFaultKind kind, const char *message) { ms_fault(kind, ms_span_of_text(message)); }

static void raise_base_fatal(MsFatalKind kind, MsSpan message) {
  raise_fault(ms_fault_kind_of_fatal(kind), message, kind == MS_FATAL_OUT_OF_MEMORY, NULL);
}
void ms_fault_install_base_hook(void) { ms_fatal_install(raise_base_fatal); }

static bool site_parts(MsSpan site, MsSpan *file, uint32_t *line, MsSpan *function) {
  size_t colon = 0;
  while (colon < site.len && site.ptr[colon] != ':') {
    colon++;
  }
  size_t at = colon + 1;
  uint64_t number = 0;
  while (at < site.len && site.ptr[at] >= '0' && site.ptr[at] <= '9' && number <= UINT32_MAX) {
    number = number * 10 + (uint64_t)(site.ptr[at++] - '0');
  }
  if (colon == 0 || at <= colon + 1 || number > UINT32_MAX) {
    return false;
  }
  static const char in[] = " in ";
  const size_t in_len = sizeof in - 1;
  const bool named = site.len - at > in_len && __builtin_memcmp(site.ptr + at, in, in_len) == 0;
  *file = ms_span_of(site.ptr, colon);
  *line = (uint32_t)number;
  *function = named ? ms_span_of(site.ptr + at + in_len, site.len - at - in_len) : ms_span_of_text("?");
  return true;
}

void ms_fault_text_add_started(MsFaultText *text, MsSpan site) {
  MsSpan file, function;
  uint32_t line = 0;
  if (!site_parts(site, &file, &line, &function) || ms_span_starts_with_text(file, "@std/")) {
    return;
  }
  if (text->detail == NULL) {
    text->detail = ms_alloc_zeroed(sizeof *text->detail);
    text->detail->kind = MS_FAULT_KIND_FAULT;
    text->detail->message_length = text->length;
  }
  set_started(text->detail, file, line, function);
  MsStrBuild grown = ms_strbuild_new();
  ms_strbuild_append(&grown, ms_span_of(text->bytes, text->length));
  ms_strbuild_append_text(&grown, "\n  task started by:");
  render_frames(&grown, &text->detail->started);
  ms_free(text->bytes);
  text->bytes = grown.bytes.ptr;
  text->length = grown.bytes.len;
}

/* ---- fault ABI ---- */

void msrt_panic(const MsString *message) { ms_fault_post(MS_FAULT_KIND_FAULT, ms_string_span(message)); }
void msrt_post_fault(int64_t kind, const MsString *message) {
  ms_fault_post((MsFaultKind)kind, ms_string_span(message));
}
void msrt_post_int_overflow(void) {
  ms_fault_post_text(MS_FAULT_KIND_OVERFLOW,
                     "Int overflow; the result does not fit in signed 64 bits, so bound the operands or use BigInt");
}
void msrt_post_int_range(void) {
  ms_fault_post_text(MS_FAULT_KIND_OVERFLOW,
                     "Int overflow; the result does not fit the sized integer type's range, so bound the operands or "
                     "use a wider type");
}
void msrt_post_div_zero(void) {
  ms_fault_post_text(MS_FAULT_KIND_DIVISION_BY_ZERO, "division by zero; right must be nonzero, found 0");
}
void msrt_post_rem_zero(void) {
  ms_fault_post_text(MS_FAULT_KIND_DIVISION_BY_ZERO, "remainder by zero; right must be nonzero, found 0");
}
void msrt_post_div_overflow(int64_t a, int64_t b) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "division overflow; found left ");
  ms_strbuild_append_i64(&text, a);
  ms_strbuild_append_text(&text, " and right ");
  ms_strbuild_append_i64(&text, b);
  ms_strbuild_append_text(&text, "; result must be between -9223372036854775808 and 9223372036854775807");
  ms_fault_post_built(MS_FAULT_KIND_OVERFLOW, &text);
}
void msrt_fault_posted(void) {
  MsUnwind *const unwind = &ms_task_running()->unwind;
  MsFaultText text = unwind->pending;
  unwind->pending = (MsFaultText){0};
  ms_fault_exit(&text);
}
void msrt_shield_enter(void) { ms_shield_enter(); }
void msrt_shield_exit(void) { ms_shield_exit(); }
void msrt_unwinding_pause(void) { (void)ms_unwinding_take(); }
void msrt_unwinding_resume(void) { ms_cancel_deliver(); }
uint8_t msrt_unwinding(void) { return ms_unwinding() ? 1 : 0; }
void msrt_native_failed(uint8_t status) {
  if (status == MS_STATUS_CANCELLED || ms_cancel_flag() != 0) {
    ms_cancel_deliver();
  }
}
