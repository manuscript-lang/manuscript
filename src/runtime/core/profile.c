/* profile.c: deterministic per-function profiling runtime for `ms bench --profile`.
 *
 * Uses a lock-free chunked slab table (32 exponential slabs starting at 256 slots) so function counters
 * have no fixed cap and never relocate across threads. Allocation attribution installs a lightweight
 * hook into base/alloc.h only during the profiled benchmark window; normal builds pay zero overhead. */
#include "runtime/core/alloc.h"

#include <stdatomic.h>
#include <stdio.h>

#include "base/fatal.h"
#include "base/heap.h"
#include "base/sort.h"
#include "base/strbuild.h"
#include "runtime/core/isolate.h"
#include "runtime/core/scheduler.h"
#include "runtime/sys/spin.h"

enum { PROF_BASE_SHIFT = 8, PROF_BASE_SIZE = 1u << PROF_BASE_SHIFT, PROF_SLABS = 32 };

typedef struct ProfSlot {
  _Atomic uintptr_t name_ptr; /* owned UTF-8 bytes from ms_heap_alloc, freed at exit */
  _Atomic size_t name_len;
  _Atomic int64_t calls;
  _Atomic int64_t mir_ops;
  _Atomic int64_t allocations;
  _Atomic int64_t allocated_bytes;
  _Atomic int64_t clones;
} ProfSlot;

static _Atomic uintptr_t prof_slabs[PROF_SLABS];
static _Atomic uint32_t prof_slab_count;
static _Atomic bool prof_active;
static _Atomic bool prof_exit_registered;
static MsSpin prof_lock;
static _Thread_local int64_t tls_prof_fn;

static inline int64_t *cur_fn_ptr(void) {
  MsSched *const sched = ms_thread_sched;
  return sched != NULL && sched->current != NULL ? &sched->current->prof_fn : &tls_prof_fn;
}

static inline size_t slab_size(uint32_t k) { return (size_t)PROF_BASE_SIZE << k; }

static inline bool slab_locate(int64_t fn_id, uint32_t *slab_out, size_t *off_out) {
  if (fn_id <= 0) return false;
  const uint64_t idx = (uint64_t)(fn_id - 1);
  const uint64_t shifted = (idx >> PROF_BASE_SHIFT) + 1u;
  const uint32_t k = 63u - (uint32_t)__builtin_clzll(shifted);
  if (k >= PROF_SLABS) return false;
  const size_t start = ((size_t)1u << k) - 1u;
  *slab_out = k;
  *off_out = (size_t)idx - (start << PROF_BASE_SHIFT);
  return true;
}

static void prof_release(void) {
  ms_alloc_set_profile_hook(NULL);
  atomic_store_explicit(&prof_active, false, memory_order_release);
  ms_spin_lock(&prof_lock);
  for (uint32_t k = 0; k < PROF_SLABS; k++) {
    ProfSlot *slab = (ProfSlot *)atomic_exchange_explicit(&prof_slabs[k], 0, memory_order_acq_rel);
    if (slab == NULL) continue;
    const size_t n = slab_size(k);
    for (size_t i = 0; i < n; i++) {
      uint8_t *name = (uint8_t *)atomic_load_explicit(&slab[i].name_ptr, memory_order_relaxed);
      if (name != NULL) ms_heap_free(name);
    }
    ms_heap_free(slab);
  }
  atomic_store_explicit(&prof_slab_count, 0, memory_order_release);
  ms_spin_unlock(&prof_lock);
}

static ProfSlot *slot_get_existing(int64_t fn_id) {
  uint32_t k = 0;
  size_t off = 0;
  if (!slab_locate(fn_id, &k, &off)) return NULL;
  ProfSlot *slab = (ProfSlot *)atomic_load_explicit(&prof_slabs[k], memory_order_acquire);
  return slab != NULL ? &slab[off] : NULL;
}

static ProfSlot *slot_get_or_alloc(int64_t fn_id) {
  uint32_t k = 0;
  size_t off = 0;
  if (!slab_locate(fn_id, &k, &off)) return NULL;
  ProfSlot *slab = (ProfSlot *)atomic_load_explicit(&prof_slabs[k], memory_order_acquire);
  if (slab != NULL) return &slab[off];
  ms_spin_lock(&prof_lock);
  slab = (ProfSlot *)atomic_load_explicit(&prof_slabs[k], memory_order_acquire);
  if (slab == NULL) {
    const size_t bytes = slab_size(k) * sizeof(ProfSlot);
    slab = ms_heap_alloc_zeroed(bytes);
    if (slab == NULL) {
      ms_spin_unlock(&prof_lock);
      ms_fatal(MS_FATAL_OUT_OF_MEMORY, "out of memory");
    }
    atomic_store_explicit(&prof_slabs[k], (uintptr_t)slab, memory_order_release);
    uint32_t cur = atomic_load_explicit(&prof_slab_count, memory_order_relaxed);
    if (k + 1 > cur) atomic_store_explicit(&prof_slab_count, k + 1, memory_order_release);
    if (!atomic_exchange_explicit(&prof_exit_registered, true, memory_order_acq_rel)) ms_release_at_exit(prof_release);
  }
  ms_spin_unlock(&prof_lock);
  return &slab[off];
}

static void slot_register_name(ProfSlot *slot, const MsString *name) {
  if (name == NULL || atomic_load_explicit(&slot->name_ptr, memory_order_acquire) != 0) return;
  const MsSpan sp = ms_string_span(name);
  ms_spin_lock(&prof_lock);
  if (atomic_load_explicit(&slot->name_ptr, memory_order_relaxed) == 0) {
    const size_t alloc_len = sp.len > 0 ? sp.len : 1;
    uint8_t *copy = ms_heap_alloc(alloc_len);
    if (copy == NULL) {
      ms_spin_unlock(&prof_lock);
      ms_fatal(MS_FATAL_OUT_OF_MEMORY, "out of memory");
    }
    if (sp.len > 0)
      __builtin_memcpy(copy, sp.ptr, sp.len);
    else
      copy[0] = 0;
    atomic_store_explicit(&slot->name_len, sp.len, memory_order_relaxed);
    atomic_store_explicit(&slot->name_ptr, (uintptr_t)copy, memory_order_release);
  }
  ms_spin_unlock(&prof_lock);
}

static void prof_on_alloc(size_t bytes) {
  if (!atomic_load_explicit(&prof_active, memory_order_acquire)) return;
  const int64_t fn_id = *cur_fn_ptr();
  ProfSlot *slot = slot_get_existing(fn_id);
  if (slot == NULL) return;
  atomic_fetch_add_explicit(&slot->allocations, 1, memory_order_relaxed);
  atomic_fetch_add_explicit(&slot->allocated_bytes, (int64_t)bytes, memory_order_relaxed);
}

int64_t msrt_prof_enter(int64_t fn_id, const MsString *name) {
  if (!atomic_load_explicit(&prof_active, memory_order_acquire)) return 0;
  ProfSlot *slot = slot_get_or_alloc(fn_id);
  if (slot != NULL) {
    if (atomic_load_explicit(&slot->name_ptr, memory_order_acquire) == 0) slot_register_name(slot, name);
    atomic_fetch_add_explicit(&slot->calls, 1, memory_order_relaxed);
  }
  int64_t *cur = cur_fn_ptr();
  const int64_t prev = *cur;
  *cur = fn_id;
  return prev;
}

void msrt_prof_leave(int64_t prev_fn_id) {
  if (!atomic_load_explicit(&prof_active, memory_order_acquire)) return;
  *cur_fn_ptr() = prev_fn_id;
}

void msrt_prof_ops(int64_t fn_id, int64_t count) {
  msrt_ops_add(count);
  if (!atomic_load_explicit(&prof_active, memory_order_acquire)) return;
  ProfSlot *slot = slot_get_existing(fn_id);
  if (slot != NULL && atomic_load_explicit(&slot->calls, memory_order_relaxed) > 0)
    atomic_fetch_add_explicit(&slot->mir_ops, count, memory_order_relaxed);
}

void msrt_prof_clone(void) {
  if (!atomic_load_explicit(&prof_active, memory_order_acquire)) return;
  ProfSlot *slot = slot_get_existing(*cur_fn_ptr());
  if (slot != NULL) atomic_fetch_add_explicit(&slot->clones, 1, memory_order_relaxed);
}

void msstd_core_profile_begin(void) {
  atomic_store_explicit(&prof_active, false, memory_order_release);
  ms_alloc_set_profile_hook(NULL);
  const uint32_t nslabs = atomic_load_explicit(&prof_slab_count, memory_order_acquire);
  for (uint32_t k = 0; k < nslabs; k++) {
    ProfSlot *slab = (ProfSlot *)atomic_load_explicit(&prof_slabs[k], memory_order_acquire);
    if (slab == NULL) continue;
    const size_t n = slab_size(k);
    for (size_t i = 0; i < n; i++) {
      atomic_store_explicit(&slab[i].calls, 0, memory_order_relaxed);
      atomic_store_explicit(&slab[i].mir_ops, 0, memory_order_relaxed);
      atomic_store_explicit(&slab[i].allocations, 0, memory_order_relaxed);
      atomic_store_explicit(&slab[i].allocated_bytes, 0, memory_order_relaxed);
      atomic_store_explicit(&slab[i].clones, 0, memory_order_relaxed);
    }
  }
  *cur_fn_ptr() = 0;
  ms_alloc_set_profile_hook(prof_on_alloc);
  atomic_store_explicit(&prof_active, true, memory_order_release);
}

void msstd_core_profile_end(void) {
  atomic_store_explicit(&prof_active, false, memory_order_release);
  ms_alloc_set_profile_hook(NULL);
  *cur_fn_ptr() = 0;
}

typedef struct ProfEntry {
  MsSpan name;
  int64_t calls;
  int64_t mir_ops;
  int64_t allocations;
  int64_t allocated_bytes;
  int64_t clones;
} ProfEntry;

static int64_t compare_entries(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const ProfEntry *x = (const ProfEntry *)(const void *)a;
  const ProfEntry *y = (const ProfEntry *)(const void *)b;
  if (x->mir_ops != y->mir_ops) return x->mir_ops > y->mir_ops ? -1 : 1;
  if (x->allocations != y->allocations) return x->allocations > y->allocations ? -1 : 1;
  if (x->clones != y->clones) return x->clones > y->clones ? -1 : 1;
  if (x->calls != y->calls) return x->calls > y->calls ? -1 : 1;
  return ms_span_compare(x->name, y->name);
}

static void append_json_escaped(MsStrBuild *out, MsSpan text) {
  ms_strbuild_append_byte(out, '"');
  for (size_t i = 0; i < text.len; i++) {
    const uint8_t c = text.ptr[i];
    if (c == '"' || c == '\\') {
      ms_strbuild_append_byte(out, '\\');
      ms_strbuild_append_byte(out, c);
    } else if (c == '\n') {
      ms_strbuild_append_text(out, "\\n");
    } else if (c == '\r') {
      ms_strbuild_append_text(out, "\\r");
    } else if (c == '\t') {
      ms_strbuild_append_text(out, "\\t");
    } else if (c < 0x20) {
      ms_strbuild_printf(out, "\\u%04x", (unsigned)c);
    } else {
      ms_strbuild_append_byte(out, c);
    }
  }
  ms_strbuild_append_byte(out, '"');
}

static void append_per_op(MsStrBuild *out, int64_t count, int64_t operations) {
  if (operations <= 1 || count % operations == 0) {
    ms_strbuild_printf(out, "%lld", (long long)(operations <= 1 ? count : count / operations));
  } else {
    char buf[64];
    (void)snprintf(buf, sizeof buf, "%.6g", (double)count / (double)operations);
    ms_strbuild_append_text(out, buf);
  }
}

void msstd_core_profile_json(int64_t operations, MsString *out) {
  const int64_t ops = operations > 0 ? operations : 1;
  const uint32_t nslabs = atomic_load_explicit(&prof_slab_count, memory_order_acquire);
  size_t count = 0;
  for (uint32_t k = 0; k < nslabs; k++) {
    ProfSlot *slab = (ProfSlot *)atomic_load_explicit(&prof_slabs[k], memory_order_acquire);
    if (slab == NULL) continue;
    const size_t n = slab_size(k);
    for (size_t i = 0; i < n; i++) {
      if (atomic_load_explicit(&slab[i].calls, memory_order_relaxed) > 0 ||
          atomic_load_explicit(&slab[i].mir_ops, memory_order_relaxed) > 0 ||
          atomic_load_explicit(&slab[i].allocations, memory_order_relaxed) > 0 ||
          atomic_load_explicit(&slab[i].clones, memory_order_relaxed) > 0) {
        count++;
      }
    }
  }
  if (count == 0) {
    *out = ms_string_from_span(ms_span_of_text("[]"));
    return;
  }
  ProfEntry *entries = ms_heap_alloc(count * sizeof(ProfEntry));
  if (entries == NULL) ms_fatal(MS_FATAL_OUT_OF_MEMORY, "out of memory");
  size_t at = 0;
  for (uint32_t k = 0; k < nslabs && at < count; k++) {
    ProfSlot *slab = (ProfSlot *)atomic_load_explicit(&prof_slabs[k], memory_order_acquire);
    if (slab == NULL) continue;
    const size_t n = slab_size(k);
    for (size_t i = 0; i < n && at < count; i++) {
      const int64_t calls = atomic_load_explicit(&slab[i].calls, memory_order_relaxed);
      const int64_t mir_ops = atomic_load_explicit(&slab[i].mir_ops, memory_order_relaxed);
      const int64_t allocs = atomic_load_explicit(&slab[i].allocations, memory_order_relaxed);
      const int64_t bytes = atomic_load_explicit(&slab[i].allocated_bytes, memory_order_relaxed);
      const int64_t clones = atomic_load_explicit(&slab[i].clones, memory_order_relaxed);
      if (calls == 0 && mir_ops == 0 && allocs == 0 && clones == 0) continue;
      const uint8_t *np = (const uint8_t *)atomic_load_explicit(&slab[i].name_ptr, memory_order_acquire);
      const size_t nl = np != NULL ? atomic_load_explicit(&slab[i].name_len, memory_order_relaxed) : 0;
      entries[at++] = (ProfEntry){
          .name = nl > 0 ? ms_span_of(np, nl) : ms_span_of_text("<unknown>"),
          .calls = calls,
          .mir_ops = mir_ops,
          .allocations = allocs,
          .allocated_bytes = bytes,
          .clones = clones,
      };
    }
  }
  ms_sort((uint8_t *)entries, at, sizeof(ProfEntry), compare_entries, NULL);

  MsStrBuild json = ms_strbuild_new();
  ms_strbuild_append_byte(&json, '[');
  for (size_t i = 0; i < at; i++) {
    if (i > 0) ms_strbuild_append_byte(&json, ',');
    ms_strbuild_append_text(&json, "{\"name\":");
    append_json_escaped(&json, entries[i].name);
    ms_strbuild_append_text(&json, ",\"calls\":");
    append_per_op(&json, entries[i].calls, ops);
    ms_strbuild_append_text(&json, ",\"mir_ops\":");
    append_per_op(&json, entries[i].mir_ops, ops);
    ms_strbuild_append_text(&json, ",\"allocations\":");
    append_per_op(&json, entries[i].allocations, ops);
    ms_strbuild_append_text(&json, ",\"allocated_bytes\":");
    append_per_op(&json, entries[i].allocated_bytes, ops);
    ms_strbuild_append_text(&json, ",\"clones\":");
    append_per_op(&json, entries[i].clones, ops);
    ms_strbuild_append_byte(&json, '}');
  }
  ms_strbuild_append_byte(&json, ']');
  ms_heap_free(entries);
  *out = ms_string_from_span(ms_strbuild_span(&json));
  ms_strbuild_free(&json);
}
