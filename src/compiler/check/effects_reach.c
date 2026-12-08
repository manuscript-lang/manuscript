/* compiler/check/effects_reach.c: effect propagation over the callable graph, path search, and directive reading. */
#include <stdint.h>

#include "base/chars.h"
#include "base/sort.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/effects_directives.h"

/* ---- dense effect graph ---- */

#define MS_REACH_NONE UINT32_MAX

MS_MAP_DEFINE(MsReachIndex, ms_reach_index, uint32_t, uint32_t, ms_hash_u32_key, ms_equal_u32_key)

/* A matrix of bits: one row per node, `words` 64-bit words each. Arena-owned. */
typedef struct MsBitRows {
  uint64_t *data;
  uint32_t words;
} MsBitRows;

static inline bool ms_bits_has(const MsBitRows *rows, uint32_t row, uint32_t bit) {
  return (rows->data[(size_t)row * rows->words + bit / 64] >> (bit % 64)) & 1;
}

static inline void ms_bits_set(MsBitRows *rows, uint32_t row, uint32_t bit) {
  rows->data[(size_t)row * rows->words + bit / 64] |= UINT64_C(1) << (bit % 64);
}

typedef struct MsReachGraph {
  const MsReachNode *nodes;
  uint32_t count;
  const MsSpan *names; /* the distinct declared effect names, sorted: a name's position is its bit */
  uint32_t name_count;
  uint32_t ffi_bit;    /* index of `"ffi"` in `names`, or MS_REACH_NONE when absent */
  MsReachIndex index;  /* owned: callable id -> node */
  MsBitRows declared;  /* the effects each node declares */
  MsBitRows inner;     /* the effects reaching each node from its callees */
  MsBitRows out;       /* the effects callers see */
} MsReachGraph;

/* The node a reference to `callee` names, or MS_REACH_NONE. */
static inline uint32_t ms_reach_target(const MsReachGraph *graph, MsName callee) {
  const uint32_t *found = ms_reach_index_get(&graph->index, callee);
  return found == NULL ? MS_REACH_NONE : *found;
}

/* ---- shortest chain path search (from effects_paths.c) ---- */

static int64_t compare_by_label(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  const MsReachGraph *graph = (const MsReachGraph *)(void *)env;
  uint32_t left = 0;
  uint32_t right = 0;
  __builtin_memcpy(&left, a, sizeof left);
  __builtin_memcpy(&right, b, sizeof right);
  return ms_span_compare(graph->nodes[left].label, graph->nodes[right].label);
}

/* Scratch for one search: who reached each node, and the queue. */
typedef struct Search {
  uint32_t *parent; /* MS_REACH_NONE until reached */
  uint32_t *queue;
  uint32_t *next; /* the callees to visit from the node being expanded */
} Search;

/* The callees of `at` that carry the effect, are not yet reached and are not the start, sorted by label. */
static uint32_t collect_next(MsReachGraph *graph, const Search *search, uint32_t at, uint32_t bit,
                             uint32_t start) {
  const MsReachNode *node = &graph->nodes[at];
  uint32_t count = 0;
  for (uint32_t edge = 0; edge < node->edge_count; edge++) {
    const uint32_t callee = ms_reach_target(graph, node->edges[edge].callee);
    if (callee != MS_REACH_NONE && ms_bits_has(&graph->out, callee, bit) && callee != start &&
        search->parent[callee] == MS_REACH_NONE) {
      search->next[count++] = callee;
    }
  }
  ms_sort((uint8_t *)search->next, count, sizeof(uint32_t), compare_by_label, (uint8_t *)(void *)graph);
  return count;
}

static uint32_t build_path(const Search *search, uint32_t start, uint32_t found, MsArena *arena,
                           const uint32_t **path) {
  uint32_t length = 1;
  for (uint32_t at = found; at != start; at = search->parent[at]) {
    length++;
  }
  uint32_t *nodes = MS_ARENA_NEW_ARRAY(arena, uint32_t, length);
  uint32_t at = found;
  for (uint32_t index = length; index > 0; index--) {
    nodes[index - 1] = at;
    at = search->parent[at];
  }
  *path = nodes;
  return length;
}

static uint32_t reach_path(MsReachGraph *graph, uint32_t start, uint32_t bit, MsArena *arena,
                           const uint32_t **path) {
  Search search = {.parent = MS_ARENA_NEW_ARRAY(arena, uint32_t, graph->count),
                   .queue = MS_ARENA_NEW_ARRAY(arena, uint32_t, graph->count),
                   .next = MS_ARENA_NEW_ARRAY(arena, uint32_t, graph->count)};
  for (uint32_t index = 0; index < graph->count; index++) {
    search.parent[index] = MS_REACH_NONE;
  }
  uint32_t head = 0;
  uint32_t tail = 0;
  search.queue[tail++] = start;
  while (head < tail) {
    const uint32_t at = search.queue[head++];
    const uint32_t count = collect_next(graph, &search, at, bit, start);
    for (uint32_t index = 0; index < count; index++) {
      const uint32_t callee = search.next[index];
      if (search.parent[callee] != MS_REACH_NONE) {
        continue;
      }
      search.parent[callee] = at;
      if (ms_bits_has(&graph->declared, callee, bit)) {
        return build_path(&search, start, callee, arena, path);
      }
      search.queue[tail++] = callee;
    }
  }
  uint32_t *alone = MS_ARENA_NEW_ARRAY(arena, uint32_t, 1);
  alone[0] = start;
  *path = alone;
  return 1;
}

/* ---- propagation and violations ---- */

/* The distinct declared effect names of all nodes, sorted. */
static uint32_t collect_names(const MsReachNode *nodes, uint32_t count, MsArena *arena, const MsSpan **names) {
  size_t total = 0;
  for (uint32_t index = 0; index < count; index++) {
    total += nodes[index].declared_count;
  }
  MsSpan *all = MS_ARENA_NEW_ARRAY(arena, MsSpan, total + 1);
  size_t filled = 0;
  for (uint32_t index = 0; index < count; index++) {
    for (uint32_t at = 0; at < nodes[index].declared_count; at++) {
      all[filled++] = nodes[index].declared[at];
    }
  }
  ms_sort((uint8_t *)all, filled, sizeof(MsSpan), ms_sort_compare_spans, NULL);
  size_t distinct = 0;
  for (size_t index = 0; index < filled; index++) {
    if (distinct == 0 || ms_span_compare(all[distinct - 1], all[index]) != 0) {
      all[distinct++] = all[index];
    }
  }
  *names = all;
  return (uint32_t)distinct;
}

static uint32_t slot_of(const MsReachGraph *graph, MsSpan name) {
  uint32_t low = 0;
  uint32_t high = graph->name_count;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    const int64_t order = ms_span_compare(graph->names[middle], name);
    if (order == 0) {
      return middle;
    }
    if (order < 0) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  return MS_REACH_NONE;
}

static MsBitRows new_rows(MsArena *arena, uint32_t count, uint32_t words) {
  return (MsBitRows){.data = MS_ARENA_NEW_ARRAY(arena, uint64_t, (size_t)count * words + 1), .words = words};
}

static bool row_any(const MsBitRows *rows, uint32_t row) {
  for (uint32_t word = 0; word < rows->words; word++) {
    if (rows->data[(size_t)row * rows->words + word] != 0) {
      return true;
    }
  }
  return false;
}

/* The callers of each node, as compressed rows: callers of node n are list[start[n] .. start[n + 1]). */
typedef struct Callers {
  uint32_t *start;
  uint32_t *list;
} Callers;

static Callers build_callers(const MsReachGraph *graph, MsArena *arena) {
  Callers callers = {.start = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)graph->count + 2)};
  size_t edges = 0;
  for (uint32_t node = 0; node < graph->count; node++) {
    for (uint32_t edge = 0; edge < graph->nodes[node].edge_count; edge++) {
      const uint32_t callee = ms_reach_target(graph, graph->nodes[node].edges[edge].callee);
      if (callee != MS_REACH_NONE) {
        callers.start[callee + 1]++;
        edges++;
      }
    }
  }
  for (uint32_t node = 0; node < graph->count; node++) {
    callers.start[node + 1] += callers.start[node];
  }
  callers.list = MS_ARENA_NEW_ARRAY(arena, uint32_t, edges + 1);
  uint32_t *fill = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)graph->count + 1);
  for (uint32_t node = 0; node < graph->count; node++) {
    for (uint32_t edge = 0; edge < graph->nodes[node].edge_count; edge++) {
      const uint32_t callee = ms_reach_target(graph, graph->nodes[node].edges[edge].callee);
      if (callee != MS_REACH_NONE) {
        callers.list[callers.start[callee] + fill[callee]++] = node;
      }
    }
  }
  return callers;
}

/* Hands the effects `callee` shows to one caller; true when the caller shows more than before. */
static bool pass_up(MsReachGraph *graph, uint32_t callee, uint32_t caller) {
  const bool keeps_own = row_any(&graph->declared, caller);
  const bool shields = graph->nodes[caller].shields_ffi && graph->ffi_bit != MS_REACH_NONE;
  const uint32_t ffi_word = shields ? graph->ffi_bit / 64 : 0;
  const uint64_t ffi_mask = shields ? (UINT64_C(1) << (graph->ffi_bit % 64)) : 0;
  const uint32_t words = graph->out.words;
  bool grew = false;
  for (uint32_t word = 0; word < words; word++) {
    const uint64_t incoming = graph->out.data[(size_t)callee * words + word];
    const uint64_t fresh = incoming & ~graph->inner.data[(size_t)caller * words + word];
    if (fresh == 0) {
      continue;
    }
    graph->inner.data[(size_t)caller * words + word] |= fresh;
    if (!keeps_own) {
      const uint64_t shown = (shields && word == ffi_word) ? (fresh & ~ffi_mask) : fresh;
      const uint64_t added = shown & ~graph->out.data[(size_t)caller * words + word];
      if (added != 0) {
        graph->out.data[(size_t)caller * words + word] |= added;
        grew = true;
      }
    }
  }
  return grew;
}

static void propagate(MsReachGraph *graph, const Callers *callers, MsArena *arena) {
  uint32_t *work = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)graph->count + 1);
  bool *queued = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)graph->count + 1);
  uint32_t top = 0;
  for (uint32_t node = 0; node < graph->count; node++) {
    if (row_any(&graph->declared, node)) {
      work[top++] = node;
      queued[node] = true;
    }
  }
  while (top > 0) {
    const uint32_t callee = work[--top];
    queued[callee] = false;
    for (uint32_t at = callers->start[callee]; at < callers->start[callee + 1]; at++) {
      const uint32_t caller = callers->list[at];
      if (pass_up(graph, callee, caller) && !queued[caller]) {
        queued[caller] = true;
        work[top++] = caller;
      }
    }
  }
}

static bool ms_effect_matches(MsSpan pattern, MsSpan effect) {
  if (ms_span_is_text(pattern, "*")) {
    return true;
  }
  if (ms_span_ends_with_text(pattern, ".*")) {
    const MsSpan prefix = ms_span_of(pattern.ptr, pattern.len - 2);
    return ms_span_starts_with(effect, prefix) && effect.len > prefix.len && effect.ptr[prefix.len] == '.';
  }
  if (ms_span_starts_with_text(pattern, "*.")) {
    const MsSpan suffix = ms_span_of(pattern.ptr + 2, pattern.len - 2);
    size_t dot = effect.len;
    while (dot > 0 && effect.ptr[dot - 1] != '.') {
      dot--;
    }
    return dot > 0 && ms_span_equal(ms_span_of(effect.ptr + dot, effect.len - dot), suffix);
  }
  return ms_span_equal(pattern, effect);
}

static bool permitted(const MsEffectScope *scope, MsSpan effect) {
  if (!scope->present) {
    return true;
  }
  for (uint32_t index = 0; index < scope->count; index++) {
    if (ms_effect_matches(scope->patterns[index], effect)) {
      return true;
    }
  }
  return false;
}

/* Whether the reach of `effect` into `node` is outside every scope that applies to it. */
static bool unpermitted(const MsReachNode *node, MsSpan effect, bool *by_cap) {
  *by_cap = false;
  if (node->cap.present && !permitted(&node->cap, effect)) {
    *by_cap = true;
    return true;
  }
  if (!node->allow_fn.present && !node->allow_file.present) {
    return true;
  }
  return !(permitted(&node->allow_fn, effect) && permitted(&node->allow_file, effect));
}

static void propagate_indirect(const MsReachGraph *graph, const Callers *callers, MsArena *arena, bool *indirect) {
  uint32_t *work = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)graph->count + 1);
  bool *queued = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)graph->count + 1);
  uint32_t top = 0;
  for (uint32_t node = 0; node < graph->count; node++) {
    if (graph->nodes[node].indirect_call) {
      indirect[node] = true;
      work[top++] = node;
      queued[node] = true;
    }
  }
  while (top > 0) {
    const uint32_t callee = work[--top];
    queued[callee] = false;
    for (uint32_t at = callers->start[callee]; at < callers->start[callee + 1]; at++) {
      const uint32_t caller = callers->list[at];
      if (!indirect[caller]) {
        indirect[caller] = true;
        if (!queued[caller]) {
          queued[caller] = true;
          work[top++] = caller;
        }
      }
    }
  }
}

static MsEffectNames names_of_row(const MsReachGraph *graph, uint32_t row, MsArena *arena) {
  uint32_t total = 0;
  for (uint32_t bit = 0; bit < graph->name_count; bit++) {
    total += ms_bits_has(&graph->out, row, bit) ? 1 : 0;
  }
  MsSpan *names = MS_ARENA_NEW_ARRAY(arena, MsSpan, (size_t)total + 1);
  uint32_t filled = 0;
  for (uint32_t bit = 0; bit < graph->name_count; bit++) {
    if (ms_bits_has(&graph->out, row, bit)) {
      names[filled++] = graph->names[bit];
    }
  }
  return (MsEffectNames){.names = names, .count = total};
}

static MsPos reference_pos(const MsReachGraph *graph, uint32_t node, uint32_t first) {
  const MsReachNode *callable = &graph->nodes[node];
  for (uint32_t edge = 0; edge < callable->edge_count; edge++) {
    if (ms_reach_target(graph, callable->edges[edge].callee) == first) {
      return callable->edges[edge].pos;
    }
  }
  return callable->pos;
}

static MsReachViolation make_violation(MsReachGraph *graph, uint32_t node, uint32_t bit, bool package_cap,
                                       MsArena *arena) {
  const uint32_t *path = NULL;
  const uint32_t length = reach_path(graph, node, bit, arena, &path);
  MsSpan *labels = MS_ARENA_NEW_ARRAY(arena, MsSpan, length);
  for (uint32_t index = 0; index < length; index++) {
    labels[index] = graph->nodes[path[index]].label;
  }
  const uint32_t first = length > 1 ? path[1] : node;
  return (MsReachViolation){.file = graph->nodes[node].file,
                            .pos = reference_pos(graph, node, first),
                            .decl_pos = graph->nodes[node].pos,
                            .effect = graph->names[bit],
                            .path = labels,
                            .path_count = length,
                            .package_cap = package_cap};
}

/* Whether `node` has a direct edge to a callee that declares effect `bit` (or an unshielded @std/ wrapper carrying it). */
static bool directly_reaches(const MsReachGraph *graph, uint32_t node, uint32_t bit) {
  const MsReachNode *callable = &graph->nodes[node];
  for (uint32_t edge = 0; edge < callable->edge_count; edge++) {
    const uint32_t target = ms_reach_target(graph, callable->edges[edge].callee);
    if (target != MS_REACH_NONE &&
        (ms_bits_has(&graph->declared, target, bit) ||
         (!graph->nodes[target].project && ms_bits_has(&graph->out, target, bit)))) {
      return true;
    }
  }
  return false;
}

/* The violations in node order, then effect order. */
static void find_violations(MsReachGraph *graph, MsArena *arena, MsReach *reach) {
  MsReachViolation *found = NULL;
  uint32_t count = 0;
  uint32_t capacity = 0;
  for (uint32_t node = 0; node < graph->count; node++) {
    const MsReachNode *callable = &graph->nodes[node];
    if (!callable->project) {
      continue;
    }
    for (uint32_t bit = 0; bit < graph->name_count; bit++) {
      bool by_cap = false;
      if (callable->entry && (!ms_span_is_text(graph->names[bit], "ffi") || !directly_reaches(graph, node, bit))) {
        continue;
      }
      if (!ms_bits_has(&graph->inner, node, bit) || !unpermitted(callable, graph->names[bit], &by_cap)) {
        continue;
      }
      if (count == capacity) {
        MsReachViolation *grown = MS_ARENA_NEW_ARRAY(arena, MsReachViolation, capacity == 0 ? 8 : capacity * 2);
        for (uint32_t index = 0; index < count; index++) {
          grown[index] = found[index];
        }
        found = grown;
        capacity = capacity == 0 ? 8 : capacity * 2;
      }
      found[count++] = make_violation(graph, node, bit, by_cap, arena);
    }
  }
  reach->violations = found;
  reach->violation_count = count;
}

static MsReachGraph build_graph(const MsReachNode *nodes, uint32_t count, MsArena *arena) {
  MsReachGraph graph = {.nodes = nodes, .count = count, .ffi_bit = MS_REACH_NONE};
  graph.name_count = collect_names(nodes, count, arena, &graph.names);
  for (uint32_t bit = 0; bit < graph.name_count; bit++) {
    if (ms_span_is_text(graph.names[bit], "ffi")) {
      graph.ffi_bit = bit;
      break;
    }
  }
  const uint32_t words = (graph.name_count + 63) / 64;
  graph.declared = new_rows(arena, count, words);
  graph.inner = new_rows(arena, count, words);
  graph.out = new_rows(arena, count, words);
  for (uint32_t node = 0; node < count; node++) {
    ms_reach_index_put(&graph.index, nodes[node].id, node);
    for (uint32_t at = 0; at < nodes[node].declared_count; at++) {
      const uint32_t bit = slot_of(&graph, nodes[node].declared[at]);
      ms_bits_set(&graph.declared, node, bit);
      ms_bits_set(&graph.out, node, bit);
    }
  }
  return graph;
}

MsReach ms_effects_resolve(const MsReachNode *nodes, uint32_t count, MsArena *arena) {
  MsReach reach = {.node_count = count};
  uint32_t *node_modules = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)count + 1);
  uint32_t *node_decls = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)count + 1);
  reach.node_modules = node_modules;
  reach.node_decls = node_decls;
  reach.declared = MS_ARENA_NEW_ARRAY(arena, MsEffectNames, (size_t)count + 1);
  reach.permits = MS_ARENA_NEW_ARRAY(arena, MsEffectNames, (size_t)count + 1);
  reach.purity = MS_ARENA_NEW_ARRAY(arena, MsPurity, (size_t)count + 1);
  for (uint32_t node = 0; node < count; node++) {
    node_modules[node] = nodes[node].module;
    node_decls[node] = nodes[node].decl_node;
    const MsEffectScope *scope = nodes[node].allow_fn.present ? &nodes[node].allow_fn
                                 : nodes[node].allow_file.present ? &nodes[node].allow_file : NULL;
    if (nodes[node].project && scope != NULL) {
      reach.permits[node] = (MsEffectNames){.names = scope->patterns, .count = scope->count};
    }
  }
  MsReachGraph graph = build_graph(nodes, count, arena);
  const Callers callers = build_callers(&graph, arena);
  bool *indirect = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)count + 1);
  propagate_indirect(&graph, &callers, arena, indirect);
  if (graph.name_count > 0) {
    propagate(&graph, &callers, arena);
    for (uint32_t node = 0; node < count; node++) {
      reach.declared[node] = names_of_row(&graph, node, arena);
    }
    find_violations(&graph, arena, &reach);
  }
  for (uint32_t node = 0; node < count; node++) {
    reach.purity[node] = reach.declared[node].count > 0 ? MS_PURITY_EFFECTFUL
                         : indirect[node]               ? MS_PURITY_AMBIENT_PURE
                                                        : MS_PURITY_PURE;
  }
  ms_reach_index_free(&graph.index);
  return reach;
}

uint32_t ms_reach_find(const MsReach *reach, uint32_t module, uint32_t decl_node) {
  for (uint32_t i = 0; i < reach->node_count; i++) {
    if (reach->node_modules[i] == module && reach->node_decls[i] == decl_node) {
      return i;
    }
  }
  return MS_REACH_NONE;
}

/* ---- effect directive reading (from effects_directives.c) ---- */

void ms_directives_free(MsDirectives *directives) {
  ms_span_list_free(&directives->declared);
  ms_span_list_free(&directives->allow);
  ms_span_list_free(&directives->words);
  ms_directive_bad_list_free(&directives->bad);
}

static MsSpan after(MsSpan text, const char *prefix) {
  return ms_span_of(text.ptr + ms_span_of_text(prefix).len, text.len - ms_span_of_text(prefix).len);
}

static bool is_known_internal_directive(MsSpan rest) {
  return ms_span_is_text(rest, "data") || ms_span_is_text(rest, "clonable") ||
         ms_span_starts_with_text(rest, "status ") || ms_span_starts_with_text(rest, "words ");
}

/* Records the directive on one comment line, if it is one. */
static void read_line(MsDirectives *directives, MsSpan line, size_t offset, uint32_t line_no) {
  const MsSpan text = ms_span_trim(line);
  if (!ms_span_starts_with_text(text, "// ms:")) {
    return;
  }
  const MsSpan rest = ms_span_trim(after(text, "// ms:"));
  if (ms_span_starts_with_text(rest, "allow_effect ")) {
    const MsSpan arg = ms_span_trim(after(rest, "allow_effect "));
    if (arg.len == 0) {
      ms_directive_bad_list_push(&directives->bad, (MsDirectiveBad){.pos = {(uint32_t)offset, line_no, 1}, .text = rest});
      return;
    }
    ms_span_list_push(&directives->allow, arg);
    directives->has_allow = true;
  } else if (ms_span_starts_with_text(rest, "words ")) {
    ms_span_list_push(&directives->words, ms_span_trim(after(rest, "words ")));
  } else if (ms_span_starts_with_text(rest, "effect ")) {
    const MsSpan arg = ms_span_trim(after(rest, "effect "));
    if (arg.len == 0) {
      ms_directive_bad_list_push(&directives->bad, (MsDirectiveBad){.pos = {(uint32_t)offset, line_no, 1}, .text = rest});
      return;
    }
    ms_span_list_push(&directives->declared, arg);
  } else if (!is_known_internal_directive(rest)) {
    ms_directive_bad_list_push(&directives->bad, (MsDirectiveBad){.pos = {(uint32_t)offset, line_no, 1}, .text = rest});
  }
}

/* The line starting at `at` without its newline (and CR); `next` is where the following line starts. */
static MsSpan line_at(MsSpan source, size_t at, size_t *next) {
  size_t end = at;
  while (end < source.len && source.ptr[end] != '\n') {
    end++;
  }
  *next = end < source.len ? end + 1 : source.len + 1;
  size_t length = end - at;
  if (length > 0 && source.ptr[at + length - 1] == '\r') {
    length--;
  }
  return ms_span_of(source.ptr + at, length);
}

static bool is_comment(MsSpan line) {
  return ms_span_starts_with_text(ms_span_trim(line), "//");
}

/* The offset just past the leading comment lines of the file, or 0 when the file does not start with one. */
static size_t comment_block_end(MsSpan source) {
  size_t at = 0;
  size_t next = 0;
  while (at <= source.len && is_comment(line_at(source, at, &next))) {
    at = next;
  }
  return at;
}

MsDirectives ms_directives_header(MsSpan source) {
  MsDirectives found = {0};
  const size_t end = comment_block_end(source);
  size_t next = 0;
  if (end == 0 || end > source.len || ms_span_trim(line_at(source, end, &next)).len != 0) {
    return found;
  }
  uint32_t line_no = 1;
  for (size_t cursor = 0; cursor < end; line_no++) {
    read_line(&found, line_at(source, cursor, &next), cursor, line_no);
    cursor = next;
  }
  return found;
}

uint32_t *ms_line_starts(MsArena *arena, MsSpan source, uint32_t *count) {
  uint32_t lines = 1;
  for (size_t at = 0; at < source.len; at++) {
    lines += source.ptr[at] == '\n' ? 1u : 0u;
  }
  uint32_t *starts = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, lines);
  uint32_t line = 1;
  starts[0] = 0;
  for (size_t at = 0; at < source.len; at++) {
    if (source.ptr[at] == '\n') {
      starts[line++] = (uint32_t)at + 1;
    }
  }
  *count = lines;
  return starts;
}

MsDirectives ms_directives_above(MsSpan source, const uint32_t *line_starts, uint32_t line_count, uint32_t line) {
  MsDirectives found = {0};
  const size_t above = line > 0 ? line - 1 : 0; /* the 0-based index of the line above the declaration, plus one */
  if (above == 0) {
    return found;
  }
  uint32_t cur_line = (uint32_t)above;
  size_t start = above - 1 < line_count ? line_starts[above - 1] : SIZE_MAX;
  while (start != SIZE_MAX) {
    size_t next = 0;
    const MsSpan text = line_at(source, start, &next);
    if (!ms_span_starts_with_text(ms_span_trim(text), "//")) {
      break;
    }
    read_line(&found, text, start, cur_line);
    if (start == 0) {
      break;
    }
    start--; /* the newline that ends the line above */
    while (start > 0 && source.ptr[start - 1] != '\n') {
      start--;
    }
    if (cur_line > 1) {
      cur_line--;
    }
  }
  return found;
}
