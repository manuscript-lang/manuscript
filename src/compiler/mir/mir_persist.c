/* compiler/mir/mir_persist.c: persistent dense maps (PosMap). */
#include "compiler/mir/mir_internal.h"
#include "base/alloc.h"

enum { PS_BRANCH_BITS = 4, PM_FAN = 16 };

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
