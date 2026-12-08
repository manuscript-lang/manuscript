/* compiler/mir/mir_persist.c: persistent sets/maps, open-addressed uint64 maps, and binary MIR codec. */
#include "compiler/mir/mir_codec.h"
#include "compiler/mir/mir_internal.h"

#include "base/alloc.h"
#include "base/sort.h"
#include "base/wire.h"

enum { PS_LEAF_BITS = 6, PS_BRANCH_BITS = 4, PS_FAN = 16, PM_FAN = 16, CODEC_VERSION = 1 };

/* ---- persistent dense sets (OwnerSet) ---- */

struct PNode {
  bool leaf;
  union {
    uint64_t word;
    const PNode *kids[PS_FAN];
  } u;
};

static uint32_t ps_slot(uint32_t v, uint32_t height) {
  return (v >> (PS_LEAF_BITS + PS_BRANCH_BITS * (height - 1))) & (PS_FAN - 1);
}
static uint64_t ps_capacity(uint32_t height) { return UINT64_C(1) << (PS_LEAF_BITS + PS_BRANCH_BITS * height); }
static PNode *ps_new(MsArena *a, const PNode *like) {
  PNode *n = MS_ARENA_NEW(a, PNode);
  if (like != NULL) *n = *like;
  return n;
}

bool owner_has(const OwnerSet *s, uint32_t v) {
  if ((uint64_t)v >= ps_capacity(s->height)) return false;
  const PNode *n = s->root;
  uint32_t h = s->height;
  while (n != NULL && !n->leaf) n = n->u.kids[ps_slot(v, h--)];
  return n != NULL && (n->u.word >> (v & 63) & 1) != 0;
}

static const PNode *ps_insert_in(MsArena *a, const PNode *node, uint32_t height, uint32_t v) {
  PNode *out = ps_new(a, node);
  if (height == 0) {
    out->leaf = true;
    out->u.word |= UINT64_C(1) << (v & 63);
    return out;
  }
  const uint32_t i = ps_slot(v, height);
  out->u.kids[i] = ps_insert_in(a, out->u.kids[i], height - 1, v);
  return out;
}

void owner_insert(MsArena *a, OwnerSet *s, uint32_t v) {
  while ((uint64_t)v >= ps_capacity(s->height)) {
    if (s->root != NULL) { PNode *up = ps_new(a, NULL); up->u.kids[0] = s->root; s->root = up; }
    s->height++;
  }
  s->root = ps_insert_in(a, s->root, s->height, v);
}

static const PNode *ps_remove_in(MsArena *a, const PNode *node, uint32_t height, uint32_t v) {
  if (node->leaf) {
    const uint64_t left = node->u.word & ~(UINT64_C(1) << (v & 63));
    if (left == node->u.word) return node;
    if (left == 0) return NULL;
    PNode *out = ps_new(a, node);
    out->u.word = left;
    return out;
  }
  const uint32_t i = ps_slot(v, height);
  const PNode *child = node->u.kids[i];
  if (child == NULL) return node;
  const PNode *next = ps_remove_in(a, child, height - 1, v);
  if (next == child) return node;
  PNode *out = ps_new(a, node);
  out->u.kids[i] = next;
  for (uint32_t k = 0; k < PS_FAN; k++) if (out->u.kids[k] != NULL) return out;
  return NULL;
}

bool owner_remove(MsArena *a, OwnerSet *s, uint32_t v) {
  if (!owner_has(s, v)) return false;
  s->root = ps_remove_in(a, s->root, s->height, v);
  return true;
}

static bool ps_same(const PNode *x, const PNode *y) {
  if (x == y) return true;
  if (x == NULL || y == NULL || x->leaf != y->leaf) return false;
  if (x->leaf) return x->u.word == y->u.word;
  for (uint32_t i = 0; i < PS_FAN; i++) if (!ps_same(x->u.kids[i], y->u.kids[i])) return false;
  return true;
}

static bool ps_descend(const PNode **node, uint32_t *height, uint32_t target) {
  while (*height > target && *node != NULL) {
    for (uint32_t i = 1; i < PS_FAN; i++) if ((*node)->u.kids[i] != NULL) return false;
    *node = (*node)->u.kids[0];
    (*height)--;
  }
  return true;
}

bool owner_equal(const OwnerSet *x, const OwnerSet *y) {
  const PNode *rx = x->root, *ry = y->root;
  uint32_t hx = x->height, hy = y->height;
  return ps_descend(&rx, &hx, hy) && ps_descend(&ry, &hy, hx) && ps_same(rx, ry);
}

uint32_t owner_first(const OwnerSet *s) {
  const PNode *n = s->root;
  uint32_t h = s->height;
  uint64_t base = 0;
  while (n != NULL && !n->leaf) {
    const uint64_t span = ps_capacity(h - 1);
    for (uint32_t i = 0; i < PS_FAN; i++) {
      if (n->u.kids[i] != NULL) { base += (uint64_t)i * span; n = n->u.kids[i]; h--; break; }
    }
  }
  return n != NULL ? (uint32_t)(base + (uint64_t)__builtin_ctzll(n->u.word)) : MIR_NONE;
}

static void ps_collect(const PNode *node, uint32_t height, uint64_t base, MirIdList *out) {
  if (node->leaf) {
    for (uint64_t bits = node->u.word; bits != 0; bits &= bits - 1) {
      mir_idlist_push(out, (uint32_t)(base + (uint64_t)__builtin_ctzll(bits)));
    }
    return;
  }
  const uint64_t span = ps_capacity(height - 1);
  for (uint32_t i = 0; i < PS_FAN; i++) {
    if (node->u.kids[i] != NULL) ps_collect(node->u.kids[i], height - 1, base + (uint64_t)i * span, out);
  }
}

uint32_t *owner_to_vec(MsArena *a, const OwnerSet *s, uint32_t *n) {
  MirIdList list = {0};
  if (s->root != NULL) ps_collect(s->root, s->height, 0, &list);
  uint32_t *out = MS_ARENA_NEW_ARRAY(a, uint32_t, list.len + 1);
  if (list.len > 0) __builtin_memcpy(out, list.ptr, sizeof(uint32_t) * list.len);
  *n = (uint32_t)list.len;
  mir_idlist_free(&list);
  return out;
}

/* ---- persistent dense maps (PosMap) ---- */

struct PMapNode {
  bool leaf;
  uint16_t has;
  union {
    uint64_t val[PM_FAN];
    const PMapNode *kids[PM_FAN];
  } u;
};

static uint32_t pm_slot(uint32_t k, uint32_t height) { return (k >> (PS_BRANCH_BITS * height)) & (PM_FAN - 1); }
static uint64_t pm_capacity(uint32_t height) { return UINT64_C(1) << (PS_BRANCH_BITS * (height + 1)); }
static PMapNode *pm_new(MsArena *a, const PMapNode *like) {
  PMapNode *n = MS_ARENA_NEW(a, PMapNode);
  if (like != NULL) *n = *like;
  return n;
}

bool posmap_get(const PosMap *m, uint32_t k, uint64_t *out) {
  if ((uint64_t)k >= pm_capacity(m->height)) return false;
  const PMapNode *node = m->root;
  uint32_t height = m->height;
  while (node != NULL) {
    if (node->leaf) {
      const uint32_t i = pm_slot(k, 0);
      if ((node->has & (1u << i)) == 0) return false;
      *out = node->u.val[i];
      return true;
    }
    node = node->u.kids[pm_slot(k, height--)];
  }
  return false;
}

static const PMapNode *pm_insert_in(MsArena *a, const PMapNode *node, uint32_t height, uint32_t k, uint64_t v,
                                    bool *grew) {
  PMapNode *out = pm_new(a, node);
  if (height == 0) {
    const uint32_t i = pm_slot(k, 0);
    const uint16_t bit = (uint16_t)(1u << i);
    out->leaf = true;
    *grew = (out->has & bit) == 0;
    out->has |= bit;
    out->u.val[i] = v;
    return out;
  }
  const uint32_t i = pm_slot(k, height);
  out->u.kids[i] = pm_insert_in(a, out->u.kids[i], height - 1, k, v, grew);
  return out;
}

void posmap_insert(MsArena *a, PosMap *m, uint32_t k, uint64_t v) {
  while ((uint64_t)k >= pm_capacity(m->height)) {
    if (m->root != NULL) { PMapNode *up = pm_new(a, NULL); up->u.kids[0] = m->root; m->root = up; }
    m->height++;
  }
  bool grew = false;
  m->root = pm_insert_in(a, m->root, m->height, k, v, &grew);
  m->len += grew ? 1u : 0u;
}

static const PMapNode *pm_remove_in(MsArena *a, const PMapNode *node, uint32_t height, uint32_t k, bool *gone) {
  if (node->leaf) {
    const uint32_t i = pm_slot(k, 0);
    const uint16_t bit = (uint16_t)(1u << i);
    if ((node->has & bit) == 0) return node;
    *gone = true;
    if (node->has == bit) return NULL;
    PMapNode *out = pm_new(a, node);
    out->has &= (uint16_t)~bit;
    out->u.val[i] = 0;
    return out;
  }
  const uint32_t i = pm_slot(k, height);
  const PMapNode *child = node->u.kids[i];
  if (child == NULL) return node;
  const PMapNode *next = pm_remove_in(a, child, height - 1, k, gone);
  if (!*gone) return node;
  PMapNode *out = pm_new(a, node);
  out->u.kids[i] = next;
  for (uint32_t p = 0; p < PM_FAN; p++) if (out->u.kids[p] != NULL) return out;
  return NULL;
}

bool posmap_remove(MsArena *a, PosMap *m, uint32_t k) {
  if (m->root == NULL || (uint64_t)k >= pm_capacity(m->height)) return false;
  bool gone = false;
  const PMapNode *next = pm_remove_in(a, m->root, m->height, k, &gone);
  if (gone) { m->root = next; m->len--; }
  return gone;
}

static void pm_walk(const PMapNode *node, uint64_t *out, uint32_t *n) {
  if (node->leaf) {
    for (uint16_t bits = node->has; bits != 0; bits &= (uint16_t)(bits - 1)) {
      out[(*n)++] = node->u.val[(uint32_t)__builtin_ctz(bits)];
    }
    return;
  }
  for (uint32_t i = 0; i < PM_FAN; i++) if (node->u.kids[i] != NULL) pm_walk(node->u.kids[i], out, n);
}

uint32_t posmap_values_into(const PosMap *m, uint64_t *out) {
  uint32_t n = 0;
  if (m->root != NULL) pm_walk(m->root, out, &n);
  return n;
}

uint64_t *posmap_values(MsArena *a, const PosMap *m) {
  uint64_t *out = MS_ARENA_NEW_ARRAY(a, uint64_t, (size_t)m->len + 1);
  (void)posmap_values_into(m, out);
  return out;
}

static bool pm_same(const PMapNode *x, const PMapNode *y) {
  if (x == y) return true;
  if (x == NULL || y == NULL || x->leaf != y->leaf) return false;
  if (x->leaf) {
    if (x->has != y->has) return false;
    for (uint16_t bits = x->has; bits != 0; bits &= (uint16_t)(bits - 1)) {
      const uint32_t i = (uint32_t)__builtin_ctz(bits);
      if (x->u.val[i] != y->u.val[i]) return false;
    }
    return true;
  }
  for (uint32_t i = 0; i < PM_FAN; i++) if (!pm_same(x->u.kids[i], y->u.kids[i])) return false;
  return true;
}

bool posmap_same_values(const PosMap *x, const PosMap *y) {
  if (x->len != y->len) return false;
  if (x->len == 0 || (x->root == NULL ? y->root == NULL
                                      : (y->root != NULL && x->height == y->height && pm_same(x->root, y->root)))) {
    return true;
  }
  uint64_t stack_a[64], stack_b[64];
  const bool heap = x->len > MS_COUNT_OF(stack_a);
  uint64_t *a = heap ? ms_alloc((size_t)x->len * sizeof *a) : stack_a;
  uint64_t *b = heap ? ms_alloc((size_t)y->len * sizeof *b) : stack_b;
  uint32_t na = 0, nb = 0;
  pm_walk(x->root, a, &na);
  pm_walk(y->root, b, &nb);
  bool same = na == nb;
  for (uint32_t i = 0; i < na && same; i++) same = a[i] == b[i];
  if (heap) { ms_free(a); ms_free(b); }
  return same;
}

/* ---- open-addressed uint64 map ---- */

static uint32_t mh_find(const MirHash *map, uint64_t key) {
  uint64_t h = key;
  h ^= h >> 33;
  h *= UINT64_C(0xff51afd7ed558ccd);
  h ^= h >> 33;
  uint32_t index = (uint32_t)h & (map->cap - 1);
  while (map->used[index] != 0 && map->key[index] != key) index = (index + 1) & (map->cap - 1);
  return index;
}

bool mh_get(const MirHash *map, uint64_t key, uint64_t *value) {
  if (map->cap == 0) return false;
  const uint32_t index = mh_find(map, key);
  if (map->used[index] == 0) return false;
  if (value != NULL) *value = map->val[index];
  return true;
}

static void mh_grow(MsArena *arena, MirHash *map) {
  const MirHash old = *map;
  const uint32_t cap = old.cap != 0 ? old.cap * 2 : 16;
  map->key = MS_ARENA_NEW_ARRAY(arena, uint64_t, cap);
  map->val = MS_ARENA_NEW_ARRAY(arena, uint64_t, cap);
  map->used = MS_ARENA_NEW_ARRAY(arena, uint8_t, cap);
  map->cap = cap;
  map->n = 0;
  for (uint32_t i = 0; i < old.cap; i++) {
    if (old.used[i] == 0) continue;
    const uint32_t at = mh_find(map, old.key[i]);
    map->used[at] = 1;
    map->key[at] = old.key[i];
    map->val[at] = old.val[i];
    map->n++;
  }
}

bool mh_put(MsArena *arena, MirHash *map, uint64_t key, uint64_t value) {
  if (map->cap == 0 || (map->n + 1) * 2 > map->cap) mh_grow(arena, map);
  const uint32_t index = mh_find(map, key);
  const bool fresh = map->used[index] == 0;
  if (fresh) { map->used[index] = 1; map->key[index] = key; map->n++; }
  map->val[index] = value;
  return fresh;
}

static int64_t compare_u64(uint8_t *env, const uint8_t *x, const uint8_t *y) {
  (void)env;
  uint64_t a = 0, b = 0;
  __builtin_memcpy(&a, x, sizeof a);
  __builtin_memcpy(&b, y, sizeof b);
  return a < b ? -1 : (a > b ? 1 : 0);
}

uint64_t *mh_keys(MsArena *arena, const MirHash *map) {
  uint64_t *out = MS_ARENA_NEW_ARRAY(arena, uint64_t, (size_t)map->n + 1);
  uint32_t count = 0;
  for (uint32_t i = 0; i < map->cap; i++) if (map->used[i] != 0) out[count++] = map->key[i];
  if (count > 1) ms_sort((uint8_t *)out, count, sizeof *out, compare_u64, NULL);
  return out;
}

/* ---- binary MIR codec (mir_codec.h) on base/wire.h ---- */

typedef struct Codec {
  MirModule *module;
  bool writing, bad;
  const char *why;
  MsStrBuild *out;
  MsWireIn r;
} Codec;

static void c_fail(Codec *c, const char *why) {
  if (!c->bad) { c->bad = true; c->why = why; }
  c->r.ok = false;
}
static void c_wire_chk(Codec *c, const char *why) { if (!c->r.ok) c_fail(c, why); }

static void c_u64(Codec *c, uint64_t *v) {
  if (c->writing) {
    uint64_t x = *v;
    do {
      uint8_t byte = (uint8_t)(x & 0x7fu);
      x >>= 7;
      if (x != 0) byte |= 0x80u;
      ms_wire_u8(c->out, byte);
    } while (x != 0);
    return;
  }
  uint64_t result = 0;
  uint32_t shift = 0;
  for (;;) {
    if (c->bad || !c->r.ok) { *v = 0; return; }
    const uint8_t byte = ms_wire_get_u8(&c->r);
    if (!c->r.ok) { c_fail(c, "the bytes end inside a number"); *v = 0; return; }
    if (shift >= 64 || (shift == 63 && byte > 1)) { c_fail(c, "a number is too wide"); *v = 0; return; }
    result |= (uint64_t)(byte & 0x7fu) << shift;
    if ((byte & 0x80u) == 0) { *v = result; return; }
    shift += 7;
  }
}
static void c_u32(Codec *c, uint32_t *v) {
  if (c->writing) ms_wire_vu32(c->out, *v);
  else { *v = ms_wire_get_vu32(&c->r); c_wire_chk(c, "the bytes end inside a number"); }
}
static void c_i64(Codec *c, int64_t *v) {
  uint64_t u = 0;
  if (c->writing) { const uint64_t s = (uint64_t)*v; u = (s << 1) ^ (0ULL - (s >> 63)); }
  c_u64(c, &u);
  if (!c->writing) *v = (int64_t)((u >> 1) ^ (0ULL - (u & 1)));
}
static void c_u8(Codec *c, uint8_t *v) {
  uint32_t x = *v;
  c_u32(c, &x);
  *v = (uint8_t)x;
}
static void c_bool(Codec *c, bool *v) {
  uint8_t b = *v ? 1 : 0;
  c_u8(c, &b);
  *v = b != 0;
}
static void c_count(Codec *c, uint32_t *count) {
  c_u32(c, count);
  if (!c->writing && (c->bad || !ms_wire_rem_allows(&c->r, *count, 1))) {
    c_fail(c, "a count is larger than the bytes left");
    *count = 0;
  }
}

#define C_ARRAY(c, array, count, T)                                                                          \
  do {                                                                                                       \
    c_count((c), &(count));                                                                                  \
    if (!(c)->writing) (array) = (count) != 0 ? MS_ARENA_NEW_ARRAY(&(c)->module->arena, T, (count)) : NULL;  \
  } while (0)

#define C_LIST(c, list, T, push, code)                                                                       \
  do {                                                                                                       \
    uint32_t n_ = (uint32_t)(list).len;                                                                      \
    c_count((c), &n_);                                                                                       \
    for (uint32_t i_ = 0; i_ < n_ && !(c)->bad; i_++) {                                                      \
      T item_ = (c)->writing ? (list).ptr[i_] : (T){0};                                                      \
      code((c), &item_);                                                                                     \
      if (!(c)->writing) push(&(list), item_);                                                               \
    }                                                                                                        \
  } while (0)

static void c_span(Codec *c, MsSpan *s) {
  uint32_t len = (uint32_t)s->len;
  c_count(c, &len);
  if (c->writing) { ms_strbuild_append(c->out, *s); return; }
  if (c->bad || !ms_wire_rem_allows(&c->r, len, 1)) {
    c_fail(c, "a text is cut short");
    *s = (MsSpan){0};
    return;
  }
  *s = ms_arena_copy(&c->module->arena, ms_wire_get_bytes(&c->r, len));
}

static void c_loc(Codec *c, MirLoc *loc) {
  c_u32(c, &loc->file); c_u32(c, &loc->line); c_u32(c, &loc->col); c_u32(c, &loc->scope);
}
static void c_imm(Codec *c, MirImm *imm) {
  c_u8(c, &imm->tag); c_u32(c, &imm->a); c_u32(c, &imm->b); c_u32(c, &imm->c); c_i64(c, &imm->i);
}
static void c_values(Codec *c, uint32_t **values, uint32_t *count) {
  C_ARRAY(c, *values, *count, uint32_t);
  for (uint32_t i = 0; i < *count && !c->bad; i++) c_u32(c, &(*values)[i]);
}
static void c_inst(Codec *c, MirInst *inst) {
  c_u8(c, &inst->op); c_u32(c, &inst->res); c_imm(c, &inst->imm); c_loc(c, &inst->loc);
  c_values(c, &inst->args, &inst->nargs);
}
static void c_target(Codec *c, MirTarget *t) { c_u32(c, &t->block); c_values(c, &t->args, &t->nargs); }
static void c_term(Codec *c, MirTerm *term) {
  c_u8(c, &term->kind); c_u32(c, &term->value); c_target(c, &term->a); c_target(c, &term->b);
  C_ARRAY(c, term->cases, term->ncases, MirCase);
  for (uint32_t i = 0; i < term->ncases && !c->bad; i++) {
    c_i64(c, &term->cases[i].value);
    c_target(c, &term->cases[i].target);
  }
  c_u8(c, &term->fault);
}
static void c_block_param(Codec *c, MirBlockParam *p) { c_u32(c, &p->value); c_u8(c, &p->mode); }
static void c_block(Codec *c, MirBlockData *block) {
  C_LIST(c, block->params, MirBlockParam, mir_block_param_list_push, c_block_param);
  C_LIST(c, block->insts, MirInst, mir_inst_list_push, c_inst);
  c_term(c, &block->term);
  c_loc(c, &block->term_loc);
  c_bool(c, &block->cold);
}
static void c_param(Codec *c, MirParam *p) { c_u32(c, &p->ty); c_u8(c, &p->mode); }
static void c_scope(Codec *c, MirScope *s) {
  c_u32(c, &s->name); c_u32(c, &s->file); c_u32(c, &s->parent); c_u32(c, &s->call_line);
}
static void c_named_value(Codec *c, MirNamedValue *n) {
  c_u32(c, &n->value); c_u32(c, &n->name); c_bool(c, &n->param); c_u32(c, &n->scope);
}

static void c_func(Codec *c, MirFunc *f) {
  c_u32(c, &f->name); c_u32(c, &f->display); c_u32(c, &f->ret);
  c_bool(c, &f->ret_borrowed); c_bool(c, &f->ret_view); c_bool(c, &f->raw_scratch); c_bool(c, &f->closer);
  c_bool(c, &f->has_slot_result); c_u32(c, &f->slot_result); c_bool(c, &f->has_close_exit);
  c_u32(c, &f->close_exit[0]); c_u32(c, &f->close_exit[1]); c_bool(c, &f->has_slot_close); c_u32(c, &f->slot_close);
  c_bool(c, &f->scoped); c_bool(c, &f->keeps_scoped); c_bool(c, &f->runs_once); c_bool(c, &f->glue);
  c_u8(c, &f->linkage); c_u8(c, &f->kind); c_u8(c, &f->inline_hint); c_u8(c, &f->sort);
  C_ARRAY(c, f->params, f->nparams, MirParam);
  for (uint32_t i = 0; i < f->nparams && !c->bad; i++) c_param(c, &f->params[i]);
  C_ARRAY(c, f->capture_closers, f->ncapture_closers, MirCaptureCloser);
  for (uint32_t i = 0; i < f->ncapture_closers && !c->bad; i++) {
    c_u32(c, &f->capture_closers[i].capture); c_u32(c, &f->capture_closers[i].func);
  }
  C_ARRAY(c, f->exact, f->nexact, uint64_t);
  for (uint32_t i = 0; i < f->nexact && !c->bad; i++) c_u64(c, &f->exact[i]);
  c_count(c, &f->nentry);
  if (!c->writing) f->entry = f->nentry != 0 ? MS_ARENA_NEW_ARRAY(&c->module->arena, int64_t, (size_t)f->nentry * 2) : NULL;
  for (uint32_t i = 0; i < f->nentry * 2u && !c->bad; i++) c_i64(c, &f->entry[i]);
  C_ARRAY(c, f->facts, f->nfacts, MirFact);
  for (uint32_t i = 0; i < f->nfacts && !c->bad; i++) {
    c_u32(c, &f->facts[i].value); c_i64(c, &f->facts[i].lo); c_i64(c, &f->facts[i].hi);
  }
  c_values(c, &f->captures, &f->ncaptures);
  c_loc(c, &f->loc);
  C_LIST(c, f->scopes, MirScope, mir_scope_list_push, c_scope);
  C_LIST(c, f->names, MirNamedValue, mir_named_value_list_push, c_named_value);
  C_LIST(c, f->values, MirTy, mir_tylist_push, c_u32);
  C_LIST(c, f->blocks, MirBlockData, mir_block_list_push, c_block);
}

static void c_fields(Codec *c, MirField **fields, uint32_t *count) {
  C_ARRAY(c, *fields, *count, MirField);
  for (uint32_t i = 0; i < *count && !c->bad; i++) {
    MirField *f = &(*fields)[i];
    c_u32(c, &f->name); c_u32(c, &f->ty); c_u32(c, &f->default_fn1); c_bool(c, &f->borrowed);
  }
}
static void c_type_def(Codec *c, MirTypeDef *d) {
  c_u32(c, &d->name); c_fields(c, &d->fields, &d->nfields);
  c_bool(c, &d->indirect); c_bool(c, &d->opaque); c_bool(c, &d->native); c_bool(c, &d->decimal);
  c_bool(c, &d->c_struct); c_bool(c, &d->c_packed); c_bool(c, &d->c_union);
  c_u32(c, &d->text_fn1); c_u32(c, &d->json_fn1);
}
static void c_alt_def(Codec *c, MirAltDef *a) {
  c_u32(c, &a->name); c_u8(c, &a->std);
  C_ARRAY(c, a->cases, a->ncases, MirCaseDef);
  for (uint32_t i = 0; i < a->ncases && !c->bad; i++) {
    c_u32(c, &a->cases[i].name); c_fields(c, &a->cases[i].fields, &a->cases[i].nfields);
  }
  c_u64(c, &a->borrowed); c_bool(c, &a->opaque);
  c_u32(c, &a->text_fn1); c_u32(c, &a->json_fn1); c_u32(c, &a->tree_fn1);
}
static void c_obj_hook(Codec *c, MirObjHook *h) { c_u32(c, &h->ty); c_u32(c, &h->text_fn1); c_u32(c, &h->json_fn1); }
static void c_iface_def(Codec *c, MirIfaceDef *iface) {
  c_u32(c, &iface->name); c_u8(c, &iface->std);
  C_ARRAY(c, iface->methods, iface->nmethods, MirMethodSig);
  for (uint32_t i = 0; i < iface->nmethods && !c->bad; i++) {
    MirMethodSig *m = &iface->methods[i];
    c_u32(c, &m->name); c_values(c, &m->params, &m->nparams);
    c_u64(c, &m->owned); c_bool(c, &m->consumes); c_bool(c, &m->ret_borrowed); c_u32(c, &m->ret);
  }
}
static void c_vtable(Codec *c, MirVtable *v) {
  c_u32(c, &v->name); c_u32(c, &v->iface); c_values(c, &v->methods, &v->nmethods);
  c_u32(c, &v->data_ty); c_u32(c, &v->close_drop);
}
static void c_desc_glue(Codec *c, MirDescGlue *g) { c_u32(c, &g->ty); c_u32(c, &g->eq); c_u32(c, &g->hash); }
static void c_list_const(Codec *c, MirListConst *l) { c_u32(c, &l->start); c_u32(c, &l->count); }
static void c_extern(Codec *c, MirExtern *e) {
  c_u32(c, &e->name);
  C_ARRAY(c, e->params, e->nparams, MirParam);
  for (uint32_t i = 0; i < e->nparams && !c->bad; i++) c_param(c, &e->params[i]);
  c_u32(c, &e->ret); c_bool(c, &e->noreturn); c_bool(c, &e->pure); c_bool(c, &e->fresh);
  c_bool(c, &e->leaf); c_bool(c, &e->reads); c_bool(c, &e->views); c_bool(c, &e->variadic);
  c_u32(c, &e->nfixed); c_bool(c, &e->indirect); c_bool(c, &e->c_abi); c_u8(c, &e->role);
}

static void c_names(Codec *c, MsNames *names) {
  uint32_t count = (uint32_t)(names->base_len + names->spans.len);
  c_count(c, &count);
  for (uint32_t id = 1; id < count && !c->bad; id++) {
    MsSpan text = c->writing ? ms_names_span(names, id) : (MsSpan){0};
    c_span(c, &text);
    if (!c->writing && !c->bad && ms_names_intern(names, text) != id) c_fail(c, "a name is interned twice");
  }
}

static void c_types(Codec *c, MirModule *module) {
  uint32_t count = (uint32_t)module->types.kinds.len;
  c_count(c, &count);
  if (!c->writing && count < MIR_BUILTIN_TYPES) c_fail(c, "the type table is missing the builtin types");
  for (uint32_t id = MIR_BUILTIN_TYPES; id < count && !c->bad; id++) {
    MirTyData d = c->writing ? *module->types.kinds.ptr[id] : (MirTyData){0};
    c_u8(c, &d.kind); c_u8(c, &d.obj_class); c_bool(c, &d.ret_borrowed);
    c_u32(c, &d.id); c_u32(c, &d.elem); c_u32(c, &d.name);
    MirTy *args = NULL;
    C_ARRAY(c, args, d.nargs, MirTy);
    for (uint32_t i = 0; i < d.nargs && !c->bad; i++) {
      MirTy arg = c->writing ? d.args[i] : 0;
      c_u32(c, &arg);
      if (!c->writing) args[i] = arg;
    }
    d.args = args;
    c_u64(c, &d.owned);
    if (!c->writing && !c->bad && mir_ty_intern(module, &d) != id) c_fail(c, "a type is interned twice");
  }
}

static void c_run(Codec *c) {
  uint32_t seen = CODEC_VERSION;
  c_u32(c, &seen);
  if (seen != CODEC_VERSION) c_fail(c, "the bytes are of another codec version");
  const uint32_t shape[] = {(uint32_t)sizeof(MirFunc), (uint32_t)sizeof(MirInst), (uint32_t)sizeof(MirTerm),
                            (uint32_t)sizeof(MirExtern), (uint32_t)sizeof(MirTyData), (uint32_t)sizeof(MirTypeDef),
                            (uint32_t)sizeof(MirAltDef), (uint32_t)sizeof(MirIfaceDef), (uint32_t)sizeof(MirVtable),
                            (uint32_t)sizeof(MirModule)};
  for (size_t i = 0; i < MS_COUNT_OF(shape); i++) {
    uint32_t v = shape[i];
    c_u32(c, &v);
    if (v != shape[i]) c_fail(c, "the bytes were written by a build with other structure sizes");
  }
  if (c->bad) return;
  MirModule *m = c->module;
  c_names(c, &m->names); c_names(c, &m->strings); c_types(c, m);
  c_u32(c, &m->name);
  C_LIST(c, m->files, MsSpan, ms_span_list_push, c_span);
  C_LIST(c, m->type_defs, MirTypeDef, mir_type_def_list_push, c_type_def);
  C_LIST(c, m->alts, MirAltDef, mir_alt_def_list_push, c_alt_def);
  C_LIST(c, m->obj_hooks, MirObjHook, mir_obj_hook_list_push, c_obj_hook);
  C_LIST(c, m->ifaces, MirIfaceDef, mir_iface_def_list_push, c_iface_def);
  C_LIST(c, m->vtables, MirVtable, mir_vtable_list_push, c_vtable);
  C_LIST(c, m->desc_glue, MirDescGlue, mir_desc_glue_list_push, c_desc_glue);
  C_LIST(c, m->blobs, MsSpan, ms_span_list_push, c_span);
  C_LIST(c, m->list_consts, MirListConst, mir_list_const_list_push, c_list_const);
  C_LIST(c, m->list_const_values, int64_t, mir_int64list_push, c_i64);
  C_LIST(c, m->field_masks, uint32_t, mir_idlist_push, c_u32);
  C_LIST(c, m->externs, MirExtern, mir_extern_list_push, c_extern);
  C_LIST(c, m->funcs, MirFunc, mir_func_list_push, c_func);
  c_u32(c, &m->entry); c_u32(c, &m->inline_base); c_bool(c, &m->drops_cached);
}

void mir_encode(const MirModule *module, MsStrBuild *out) {
  Codec c = {.module = (MirModule *)(uintptr_t)module, .writing = true, .out = out};
  c_run(&c);
}

static bool names_in_range(const MirModule *m) {
  const size_t count = ms_names_count(&m->names);
  for (size_t i = 0; i < m->funcs.len; i++) if (m->funcs.ptr[i].name >= count) return false;
  for (size_t i = 0; i < m->type_defs.len; i++) if (m->type_defs.ptr[i].name >= count) return false;
  for (size_t i = 0; i < m->externs.len; i++) if (m->externs.ptr[i].name >= count) return false;
  return true;
}

bool mir_decode(MsSpan bytes, MirModule *module, MsStrBuild *why) {
  mir_module_init(module);
  Codec c = {.module = module, .r = ms_wire_in(bytes)};
  c_run(&c);
  if (!c.bad && c.r.at != bytes.len) c_fail(&c, "bytes remain after the module");
  if (c.bad) { ms_strbuild_append_text(why, c.why); mir_module_free(module); return false; }
  if (!names_in_range(module)) {
    ms_strbuild_append_text(why, "a declaration names an id outside the name table");
    mir_module_free(module);
    return false;
  }
  mir_decls_reindex(module);
  return true;
}
