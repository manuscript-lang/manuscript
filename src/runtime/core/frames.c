/* Symbol tables and frame walking for fault reports. See frames.h. */
#include "runtime/core/frames.h"

#include <stdatomic.h>

#include "base/alloc.h"
#include "base/cstr.h"
#include "base/fatal.h"
#include "base/sort.h"
#include "runtime/sys/sys.h"

typedef struct SortedTables {
  MsTables tables;
  MsFuncEntry *funcs;
  MsLineEntry *lines;
  uint32_t *scopes;
  uint8_t *strings;
  MsScopeEntry *scope_entries;
} SortedTables;

typedef struct {
  MsLineEntry line;
  uint32_t scope;
} LinePair;

static _Atomic(const MsTables *) installed_tables;
static SortedTables *owned_copy;
static const MsTables *_Atomic pending_tables;
static atomic_flag resolving = ATOMIC_FLAG_INIT;

static size_t array_bytes(size_t count, size_t size) {
  size_t bytes = 0;
  if (!ms_size_mul(count, size, &bytes)) ms_fatal(MS_FATAL_OVERFLOW, "symbol table size overflows");
  return bytes;
}

static bool funcs_sorted(const MsFuncEntry *f, size_t n) {
  for (size_t i = 1; i < n; i++)
    if (f[i].address < f[i - 1].address) return false;
  return true;
}

static bool lines_sorted(const MsLineEntry *l, size_t n) {
  for (size_t i = 1; i < n; i++)
    if (l[i].pc < l[i - 1].pc) return false;
  return true;
}

static int64_t cmp_func(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const uintptr_t x = ((const MsFuncEntry *)(const void *)a)->address,
                  y = ((const MsFuncEntry *)(const void *)b)->address;
  return x < y ? -1 : x > y ? 1 : 0;
}

static int64_t cmp_line(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const uintptr_t x = ((const LinePair *)(const void *)a)->line.pc, y = ((const LinePair *)(const void *)b)->line.pc;
  return x < y ? -1 : x > y ? 1 : 0;
}

static SortedTables *build_tables(const MsTables *const *parts, uint32_t count, bool join) {
  size_t funcs = 0, lines = 0, scopes = 0, strings = 0;
  bool any_scoped = false;
  for (uint32_t p = 0; p < count; p++) {
    const MsTables *from = parts[p];
    funcs += from->func_count;
    lines += from->line_count;
    if (join) {
      scopes += from->scope_count;
      strings += from->strings_len;
    }
    if (from->abi_version >= MS_TABLES_WITH_SCOPES && from->line_scopes != NULL) any_scoped = true;
  }
  SortedTables *copy = ms_alloc_zeroed(sizeof *copy);
  copy->funcs = ms_alloc(array_bytes(funcs + 1, sizeof(MsFuncEntry)));
  copy->lines = ms_alloc(array_bytes(lines + 1, sizeof(MsLineEntry)));
  copy->scopes = ms_alloc(array_bytes(lines + 1, sizeof(uint32_t)));
  if (join) {
    copy->scope_entries = ms_alloc(array_bytes(scopes + 1, sizeof(MsScopeEntry)));
    copy->strings = ms_alloc(strings + 1);
  }
  size_t nf = 0, nl = 0, ns = 0, nstr = 0;
  for (uint32_t p = 0; p < count; p++) {
    const MsTables *from = parts[p];
    const uint32_t sbase = join ? (uint32_t)nstr : 0, scbase = join ? (uint32_t)ns : 0;
    if (join && from->strings_len != 0) __builtin_memcpy(copy->strings + nstr, from->strings, from->strings_len);
    for (size_t i = 0; i < from->func_count; i++) {
      MsFuncEntry e = from->funcs[i];
      e.name_offset += sbase;
      if (e.file_offset != UINT32_MAX) e.file_offset += sbase;
      copy->funcs[nf++] = e;
    }
    const bool scoped = from->abi_version >= MS_TABLES_WITH_SCOPES && from->line_scopes != NULL;
    for (size_t i = 0; i < from->line_count; i++) {
      MsLineEntry e = from->lines[i];
      if (e.file_offset != UINT32_MAX) e.file_offset += sbase;
      const uint32_t sc = scoped ? from->line_scopes[i] : 0;
      copy->lines[nl] = e;
      copy->scopes[nl++] = sc == 0 ? 0 : sc + scbase;
    }
    for (size_t i = 0; i < from->scope_count && join && scoped; i++) {
      MsScopeEntry e = from->scopes[i];
      e.name_offset += sbase;
      if (e.file_offset != UINT32_MAX) e.file_offset += sbase;
      if (e.parent != 0) e.parent += scbase;
      copy->scope_entries[ns++] = e;
    }
    nstr += from->strings_len;
  }
  if (!funcs_sorted(copy->funcs, funcs)) ms_sort((uint8_t *)copy->funcs, funcs, sizeof(MsFuncEntry), cmp_func, NULL);
  if (!lines_sorted(copy->lines, lines)) {
    LinePair *pairs = ms_alloc(array_bytes(lines + 1, sizeof *pairs));
    for (size_t i = 0; i < lines; i++) pairs[i] = (LinePair){copy->lines[i], copy->scopes[i]};
    ms_sort((uint8_t *)pairs, lines, sizeof *pairs, cmp_line, NULL);
    for (size_t i = 0; i < lines; i++) {
      copy->lines[i] = pairs[i].line;
      copy->scopes[i] = pairs[i].scope;
    }
    ms_free(pairs);
  }
  if (join) {
    copy->tables = (MsTables){.abi_version = MS_TABLES_WITH_SCOPES,
                              .funcs = copy->funcs,
                              .func_count = funcs,
                              .lines = copy->lines,
                              .line_count = lines,
                              .strings = copy->strings,
                              .strings_len = strings,
                              .line_scopes = copy->scopes,
                              .scopes = copy->scope_entries,
                              .scope_count = ns};
  } else {
    copy->tables = *parts[0];
    copy->tables.funcs = copy->funcs;
    copy->tables.lines = copy->lines;
    copy->tables.line_scopes = any_scoped ? copy->scopes : NULL;
  }
  return copy;
}

void ms_frames_release(void) {
  atomic_store_explicit(&pending_tables, NULL, memory_order_release);
  atomic_store_explicit(&installed_tables, NULL, memory_order_release);
  if (owned_copy != NULL) {
    ms_free(owned_copy->strings);
    ms_free(owned_copy->scope_entries);
    ms_free(owned_copy->funcs);
    ms_free(owned_copy->lines);
    ms_free(owned_copy->scopes);
    ms_free(owned_copy);
    owned_copy = NULL;
  }
}

void ms_frames_install(const MsTables *tables) {
  ms_frames_release();
  atomic_store_explicit(&pending_tables, tables, memory_order_release);
}

const MsTables *ms_frames_tables(void) {
  const MsTables *ready = atomic_load_explicit(&installed_tables, memory_order_acquire);
  if (ready != NULL || atomic_load_explicit(&pending_tables, memory_order_acquire) == NULL) return ready;
  while (atomic_flag_test_and_set_explicit(&resolving, memory_order_acquire)) {
  }
  const MsTables *const tables = atomic_load_explicit(&pending_tables, memory_order_acquire);
  if (tables != NULL && atomic_load_explicit(&installed_tables, memory_order_acquire) == NULL) {
    SortedTables *copy = NULL;
    if (tables->abi_version == MS_TABLES_SET) {
      const MsTableSet *set = (const MsTableSet *)tables;
      copy = build_tables(set->parts, set->count, true);
    } else if (tables->funcs != NULL && !funcs_sorted(tables->funcs, tables->func_count)) {
      copy = build_tables(&tables, 1, false);
    }
    owned_copy = copy;
    atomic_store_explicit(&installed_tables, copy != NULL ? &copy->tables : tables, memory_order_release);
  }
  atomic_flag_clear_explicit(&resolving, memory_order_release);
  return atomic_load_explicit(&installed_tables, memory_order_acquire);
}

static const char *checked_name(const MsTables *t, uint32_t offset) {
  if (offset == UINT32_MAX || offset >= t->strings_len) return "?";
  for (size_t at = offset; at < t->strings_len; at++)
    if (t->strings[at] == 0) return (const char *)t->strings + offset;
  return "?";
}

const MsFuncEntry *ms_frames_find_function(const MsTables *tables, uintptr_t return_address) {
  if (tables->funcs == NULL || tables->func_count == 0) return NULL;
  const uintptr_t probe = return_address - 1;
  size_t low = 0, high = tables->func_count;
  while (low < high) {
    const size_t mid = low + (high - low) / 2;
    if (tables->funcs[mid].address <= probe)
      low = mid + 1;
    else
      high = mid;
  }
  if (low == 0) return NULL;
  const MsFuncEntry *const e = &tables->funcs[low - 1];
  return probe - e->address < e->size ? e : NULL;
}

typedef struct {
  uint32_t line, file_offset, scope;
} Position;

static Position find_line(const MsTables *t, const MsFuncEntry *fn, uintptr_t pc, bool fallback) {
  if (t->lines != NULL && t->line_count > 0) {
    const uintptr_t probe = pc - 1;
    size_t low = 0, high = t->line_count;
    while (low < high) {
      const size_t mid = low + (high - low) / 2;
      if (t->lines[mid].pc <= probe)
        low = mid + 1;
      else
        high = mid;
    }
    const bool scoped = t->abi_version >= MS_TABLES_WITH_SCOPES && t->line_scopes != NULL;
    while (low > 0 && t->lines[low - 1].pc >= fn->address) {
      if (!fallback || t->lines[low - 1].line != 0) {
        const MsLineEntry *const e = &t->lines[low - 1];
        return (Position){.line = e->line,
                          .file_offset = e->file_offset == UINT32_MAX ? fn->file_offset : e->file_offset,
                          .scope = scoped ? t->line_scopes[low - 1] : 0};
      }
      low--;
    }
  }
  return (Position){.line = fn->line, .file_offset = fn->file_offset};
}

static void read_words(uintptr_t address, uintptr_t *out, size_t count) {
  // NOLINTNEXTLINE(performance-no-int-to-ptr): a stack walk reads memory at addresses it computed
  __builtin_memcpy(out, (const void *)address, count * sizeof *out);
}

static bool segment_holding(uintptr_t fp, MsStackWindow *w) {
  for (;;) {
    if (w->high == 0 || (fp >= w->low && fp <= UINTPTR_MAX - 16 && fp + 16 <= w->high)) return true;
    if (w->chain == 0) return false;
    uintptr_t cell[3] = {0};
    read_words(w->chain, cell, MS_COUNT_OF(cell));
    *w = (MsStackWindow){.low = cell[0], .high = cell[1], .chain = cell[2]};
  }
}

void ms_frames_walk_chain(uintptr_t fp, MsStackWindow window, MsFrameVisit visit, void *context) {
  for (size_t s = 0; fp != 0 && fp % sizeof(uintptr_t) == 0 && s < MS_FRAMES_WALK_MAX + MS_FRAMES_NATIVE_MAX; s++) {
    if (!segment_holding(fp, &window)) return;
    uintptr_t rec[2] = {0};
    read_words(fp, rec, MS_COUNT_OF(rec));
    if (rec[1] == 0 || !visit(rec[1], context) || (rec[0] <= fp && (window.high == 0 || rec[0] >= window.low))) return;
    fp = rec[0];
  }
}

typedef struct {
  const MsTables *tables;
  MsFrameList *list;
  size_t steps, native;
  bool innermost;
} FrameCollector;

static bool append_frame(MsFrameList *list, const MsFrame *frame) {
  if (list->count > 0) {
    MsFrame *const last = &list->frames[list->count - 1];
    if (last->line == frame->line && ms_cstr_equal(last->function, frame->function) &&
        ms_cstr_equal(last->file, frame->file)) {
      last->repeated++;
      return true;
    }
  }
  if (list->count == MS_FRAMES_REPORT_MAX) {
    list->truncated = true;
    return false;
  }
  list->frames[list->count++] = *frame;
  return true;
}

static bool collector_add(uintptr_t pc, void *context) {
  FrameCollector *const c = context;
  const MsTables *const t = c->tables;
  if (t == NULL) return false;
  const MsFuncEntry *const fn = ms_frames_find_function(t, pc);
  if (fn == NULL) return ++c->native <= MS_FRAMES_NATIVE_MAX;
  Position pos = find_line(t, fn, pc, false);
  if (pos.line == 0 && c->innermost) pos = find_line(t, fn, pc, true);
  c->innermost = false;
  if (pos.line == 0) return c->steps > 0 && --c->steps > 0;
  uint32_t name_off = fn->name_offset, file_off = pos.file_offset, line = pos.line, scope = pos.scope;
  for (;;) {
    if (c->steps == 0) return false;
    c->steps--;
    const MsScopeEntry *const inlined =
        (t->abi_version >= MS_TABLES_WITH_SCOPES && t->scopes != NULL && scope > 0 && scope <= t->scope_count)
            ? &t->scopes[scope - 1]
            : NULL;
    if (inlined != NULL) {
      name_off = inlined->name_offset;
      if (inlined->file_offset != UINT32_MAX) file_off = inlined->file_offset;
    }
    const MsFrame f = {.file = checked_name(t, file_off), .function = checked_name(t, name_off), .line = line};
    if (line != 0 && !append_frame(c->list, &f)) return false;
    if (inlined == NULL) return true;
    line = inlined->call_line;
    scope = inlined->parent;
    if (line == 0 && scope == 0) return true;
    name_off = fn->name_offset;
    file_off = fn->file_offset;
  }
}

typedef struct {
  const MsTables *tables;
  MsFrameVisit visit;
  void *context;
  bool started;
} NativeWalk;

static bool native_visit(uintptr_t pc, void *state) {
  NativeWalk *const w = state;
  if (!w->started) {
    if (ms_frames_find_function(w->tables, pc) == NULL) return true;
    w->started = true;
  }
  return w->visit(pc, w->context);
}

void ms_frames_collect(uintptr_t fp, MsStackWindow window, MsFrameList *list) {
  FrameCollector c = {.tables = ms_frames_tables(), .list = list, .steps = MS_FRAMES_WALK_MAX, .innermost = true};
  if (ms_sys_frame_pointer_chain()) {
    ms_frames_walk_chain(fp, window, collector_add, &c);
    return;
  }
  if (c.tables != NULL) {
    NativeWalk walk = {.tables = c.tables, .visit = collector_add, .context = &c};
    ms_sys_unwind(native_visit, &walk, MS_FRAMES_WALK_MAX + MS_FRAMES_NATIVE_MAX);
  }
}
