/* compiler/mir/mir_persist.c: persistent sets, maps of dense keys, and open-addressed uint64 hash maps. */
#include "compiler/mir/mir_internal.h"

#include "base/alloc.h"
#include "base/sort.h"

enum {
  PS_LEAF_BITS = 6,
  PS_BRANCH_BITS = 4,
  PS_FAN = 1 << PS_BRANCH_BITS,
  PM_FAN = 16
};

struct PNode {
  bool leaf;
  union {
    uint64_t word;             /* leaf: values base..base+64, one bit each; never zero */
    const PNode *kids[PS_FAN]; /* branch: at least one is present */
  } u;
};

static uint32_t ps_slot(uint32_t v, uint32_t height) {
  return (v >> (PS_LEAF_BITS + PS_BRANCH_BITS * (height - 1))) & (PS_FAN - 1);
}

static uint64_t ps_capacity(uint32_t height) {
  return UINT64_C(1) << (PS_LEAF_BITS + PS_BRANCH_BITS * height);
}

static PNode *ps_new(MsArena *a, const PNode *like) {
  PNode *n = MS_ARENA_NEW(a, PNode);
  if (like != NULL) {
    *n = *like;
  } else {
    __builtin_memset(n, 0, sizeof *n);
  }
  return n;
}

bool owner_has(const OwnerSet *s, uint32_t v) {
  if ((uint64_t)v >= ps_capacity(s->height)) {
    return false;
  }
  const PNode *n = s->root;
  uint32_t h = s->height;
  while (n != NULL && !n->leaf) {
    n = n->u.kids[ps_slot(v, h--)];
  }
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
    if (s->root != NULL) {
      PNode *up = ps_new(a, NULL);
      up->u.kids[0] = s->root;
      s->root = up;
    }
    s->height++;
  }
  s->root = ps_insert_in(a, s->root, s->height, v);
}

static const PNode *ps_remove_in(MsArena *a, const PNode *node, uint32_t height, uint32_t v) {
  if (node->leaf) {
    const uint64_t left = node->u.word & ~(UINT64_C(1) << (v & 63));
    if (left == node->u.word) {
      return node;
    }
    if (left == 0) {
      return NULL;
    }
    PNode *out = ps_new(a, node);
    out->u.word = left;
    return out;
  }
  const uint32_t i = ps_slot(v, height);
  const PNode *child = node->u.kids[i];
  if (child == NULL) {
    return node;
  }
  const PNode *next = ps_remove_in(a, child, height - 1, v);
  if (next == child) {
    return node;
  }
  PNode *out = ps_new(a, node);
  out->u.kids[i] = next;
  for (uint32_t k = 0; k < PS_FAN; k++) {
    if (out->u.kids[k] != NULL) {
      return out;
    }
  }
  return NULL;
}

bool owner_remove(MsArena *a, OwnerSet *s, uint32_t v) {
  if (!owner_has(s, v)) {
    return false;
  }
  s->root = ps_remove_in(a, s->root, s->height, v);
  return true;
}

static bool ps_only_zero(const PNode *n) {
  for (uint32_t i = 1; i < PS_FAN; i++) {
    if (n->u.kids[i] != NULL) {
      return false;
    }
  }
  return true;
}

static bool ps_same(const PNode *x, const PNode *y) {
  if (x == y) {
    return true;
  }
  if (x == NULL || y == NULL || x->leaf != y->leaf) {
    return false;
  }
  if (x->leaf) {
    return x->u.word == y->u.word;
  }
  for (uint32_t i = 0; i < PS_FAN; i++) {
    if (!ps_same(x->u.kids[i], y->u.kids[i])) {
      return false;
    }
  }
  return true;
}

bool owner_equal(const OwnerSet *x, const OwnerSet *y) {
  const PNode *rx = x->root, *ry = y->root;
  uint32_t hx = x->height, hy = y->height;
  while (hx > hy && rx != NULL) {
    if (!ps_only_zero(rx)) {
      return false;
    }
    rx = rx->u.kids[0];
    hx--;
  }
  while (hy > hx && ry != NULL) {
    if (!ps_only_zero(ry)) {
      return false;
    }
    ry = ry->u.kids[0];
    hy--;
  }
  return ps_same(rx, ry);
}

uint32_t owner_first(const OwnerSet *s) {
  const PNode *n = s->root;
  uint32_t h = s->height;
  uint64_t base = 0;
  while (n != NULL && !n->leaf) {
    const uint64_t span = ps_capacity(h - 1);
    for (uint32_t i = 0; i < PS_FAN; i++) {
      if (n->u.kids[i] != NULL) {
        base += (uint64_t)i * span;
        n = n->u.kids[i];
        h--;
        break;
      }
    }
  }
  return n != NULL ? (uint32_t)(base + (uint64_t)__builtin_ctzll(n->u.word)) : MIR_NONE;
}

typedef struct PsVec {
  MirIdList list;
} PsVec;

static void ps_push(PsVec *vec, uint32_t value) {
  mir_idlist_push(&vec->list, value);
}

/* The collected values in the arena, then the scratch list is released. */
static uint32_t *ps_finish(MsArena *arena, PsVec *vec, uint32_t *count) {
  uint32_t *out = MS_ARENA_NEW_ARRAY(arena, uint32_t, vec->list.len + 1);
  if (vec->list.len > 0) {
    __builtin_memcpy(out, vec->list.ptr, sizeof(uint32_t) * vec->list.len);
  }
  *count = (uint32_t)vec->list.len;
  mir_idlist_free(&vec->list);
  return out;
}

static void ps_push_bits(PsVec *out, uint64_t bits, uint64_t base) {
  while (bits != 0) {
    ps_push(out, (uint32_t)(base + (uint64_t)__builtin_ctzll(bits)));
    bits &= bits - 1;
  }
}

static void ps_collect(const PNode *node, uint32_t height, uint64_t base, PsVec *out) {
  if (node->leaf) {
    ps_push_bits(out, node->u.word, base);
    return;
  }
  const uint64_t span = ps_capacity(height - 1);
  for (uint32_t i = 0; i < PS_FAN; i++) {
    if (node->u.kids[i] != NULL) {
      ps_collect(node->u.kids[i], height - 1, base + (uint64_t)i * span, out);
    }
  }
}

uint32_t *owner_to_vec(MsArena *a, const OwnerSet *s, uint32_t *n) {
  PsVec out = {{0}};
  if (s->root != NULL) {
    ps_collect(s->root, s->height, 0, &out);
  }
  return ps_finish(a, &out, n);
}

/* ---- PosMap ---- */

struct PMapNode {
  bool leaf;
  uint16_t has;
  union {
    uint64_t val[PM_FAN];
    const PMapNode *kids[PM_FAN];
  } u;
};

static uint32_t pm_slot(uint32_t k, uint32_t height) {
  return (k >> (PS_BRANCH_BITS * height)) & (PM_FAN - 1);
}

static uint64_t pm_capacity(uint32_t height) {
  return UINT64_C(1) << (PS_BRANCH_BITS * (height + 1));
}

static PMapNode *pm_new(MsArena *a, const PMapNode *like) {
  PMapNode *n = MS_ARENA_NEW(a, PMapNode);
  if (like != NULL) {
    *n = *like;
  } else {
    __builtin_memset(n, 0, sizeof *n);
  }
  return n;
}

bool posmap_get(const PosMap *m, uint32_t k, uint64_t *out) {
  if ((uint64_t)k >= pm_capacity(m->height)) {
    return false;
  }
  const PMapNode *node = m->root;
  uint32_t height = m->height;
  while (node != NULL) {
    if (node->leaf) {
      const uint32_t i = pm_slot(k, 0);
      if ((node->has & (1u << i)) == 0) {
        return false;
      }
      *out = node->u.val[i];
      return true;
    }
    node = node->u.kids[pm_slot(k, height--)];
  }
  return false;
}

static const PMapNode *pm_insert_in(MsArena *a, const PMapNode *node, uint32_t height, uint32_t k,
                  uint64_t v, bool *grew) {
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
    if (m->root != NULL) {
      PMapNode *up = pm_new(a, NULL);
      up->u.kids[0] = m->root;
      m->root = up;
    }
    m->height++;
  }
  bool grew = false;
  m->root = pm_insert_in(a, m->root, m->height, k, v, &grew);
  m->len += grew ? 1u : 0u;
}

static bool pm_any_kid(const PMapNode *n) {
  for (uint32_t i = 0; i < PM_FAN; i++) {
    if (n->u.kids[i] != NULL) {
      return true;
    }
  }
  return false;
}

static const PMapNode *pm_remove_in(MsArena *a, const PMapNode *node, uint32_t height, uint32_t k,
                  bool *gone) {
  if (node->leaf) {
    const uint32_t i = pm_slot(k, 0);
    const uint16_t bit = (uint16_t)(1u << i);
    if ((node->has & bit) == 0) {
      return node;
    }
    *gone = true;
    if (node->has == bit) {
      return NULL;
    }
    PMapNode *out = pm_new(a, node);
    out->has &= (uint16_t)~bit;
    out->u.val[i] = 0;
    return out;
  }
  const uint32_t i = pm_slot(k, height);
  const PMapNode *child = node->u.kids[i];
  if (child == NULL) {
    return node;
  }
  const PMapNode *next = pm_remove_in(a, child, height - 1, k, gone);
  if (!*gone) {
    return node;
  }
  PMapNode *out = pm_new(a, node);
  out->u.kids[i] = next;
  return pm_any_kid(out) ? out : NULL;
}

bool posmap_remove(MsArena *a, PosMap *m, uint32_t k) {
  if (m->root == NULL || (uint64_t)k >= pm_capacity(m->height)) {
    return false;
  }
  bool gone = false;
  const PMapNode *next = pm_remove_in(a, m->root, m->height, k, &gone);
  if (gone) {
    m->root = next;
    m->len--;
  }
  return gone;
}

static void pm_walk(const PMapNode *node, uint64_t *out, uint32_t *n) {
  if (node->leaf) {
    uint16_t bits = node->has;
    while (bits != 0) {
      const uint32_t i = (uint32_t)__builtin_ctz(bits);
      out[(*n)++] = node->u.val[i];
      bits &= (uint16_t)(bits - 1);
    }
    return;
  }
  for (uint32_t i = 0; i < PM_FAN; i++) {
    if (node->u.kids[i] != NULL) {
      pm_walk(node->u.kids[i], out, n);
    }
  }
}

uint32_t posmap_values_into(const PosMap *m, uint64_t *out) {
  uint32_t n = 0;
  if (m->root != NULL) {
    pm_walk(m->root, out, &n);
  }
  return n;
}

uint64_t *posmap_values(MsArena *a, const PosMap *m) {
  uint64_t *out = MS_ARENA_NEW_ARRAY(a, uint64_t, (size_t)m->len + 1);
  (void)posmap_values_into(m, out);
  return out;
}

static bool pm_same(const PMapNode *x, const PMapNode *y) {
  if (x == y) {
    return true;
  }
  if (x == NULL || y == NULL || x->leaf != y->leaf) {
    return false;
  }
  if (x->leaf) {
    if (x->has != y->has) {
      return false;
    }
    uint16_t bits = x->has;
    while (bits != 0) {
      const uint32_t i = (uint32_t)__builtin_ctz(bits);
      if (x->u.val[i] != y->u.val[i]) {
        return false;
      }
      bits &= (uint16_t)(bits - 1);
    }
    return true;
  }
  for (uint32_t i = 0; i < PM_FAN; i++) {
    if (!pm_same(x->u.kids[i], y->u.kids[i])) {
      return false;
    }
  }
  return true;
}

static bool posmap_same_entries(const PosMap *x, const PosMap *y) {
  if (x->root == NULL || y->root == NULL) {
    return x->root == y->root;
  }
  return x->height == y->height && pm_same(x->root, y->root);
}

bool posmap_same_values(const PosMap *x, const PosMap *y) {
  if (x->len != y->len) {
    return false;
  }
  if (x->len == 0 || posmap_same_entries(x, y)) {
    return true;
  }
  uint64_t stack_a[64];
  uint64_t stack_b[64];
  const bool heap = x->len > MS_COUNT_OF(stack_a);
  uint64_t *a = heap ? ms_alloc((size_t)x->len * sizeof *a) : stack_a;
  uint64_t *b = heap ? ms_alloc((size_t)y->len * sizeof *b) : stack_b;
  uint32_t na = 0, nb = 0;
  pm_walk(x->root, a, &na);
  pm_walk(y->root, b, &nb);
  bool same = na == nb;
  for (uint32_t i = 0; i < na && same; i++) {
    same = a[i] == b[i];
  }
  if (heap) {
    ms_free(a);
    ms_free(b);
  }
  return same;
}

/* ---- open-addressed uint64 map ---- */

static uint32_t slot_of(uint64_t key, uint32_t mask) {
  key ^= key >> 33;
  key *= UINT64_C(0xff51afd7ed558ccd);
  key ^= key >> 33;
  return (uint32_t)key & mask;
}

static uint32_t find(const MirHash *map, uint64_t key) {
  uint32_t index = slot_of(key, map->cap - 1);
  while (map->used[index] != 0 && map->key[index] != key) {
    index = (index + 1) & (map->cap - 1);
  }
  return index;
}

bool mh_get(const MirHash *map, uint64_t key, uint64_t *value) {
  if (map->cap == 0) {
    return false;
  }
  const uint32_t index = find(map, key);
  if (map->used[index] == 0) {
    return false;
  }
  if (value != NULL) {
    *value = map->val[index];
  }
  return true;
}

static void allocate(MsArena *arena, MirHash *map, uint32_t cap) {
  map->key = MS_ARENA_NEW_ARRAY(arena, uint64_t, cap);
  map->val = MS_ARENA_NEW_ARRAY(arena, uint64_t, cap);
  map->used = MS_ARENA_NEW_ARRAY(arena, uint8_t, cap);
  map->cap = cap;
  map->n = 0;
}

static void grow(MsArena *arena, MirHash *map) {
  const MirHash old = *map;
  allocate(arena, map, old.cap != 0 ? old.cap * 2 : 16);
  for (uint32_t index = 0; index < old.cap; index++) {
    if (old.used[index] == 0) {
      continue;
    }
    const uint32_t at = find(map, old.key[index]);
    map->used[at] = 1;
    map->key[at] = old.key[index];
    map->val[at] = old.val[index];
    map->n++;
  }
}

bool mh_put(MsArena *arena, MirHash *map, uint64_t key, uint64_t value) {
  if (map->cap == 0 || (map->n + 1) * 2 > map->cap) {
    grow(arena, map);
  }
  const uint32_t index = find(map, key);
  const bool fresh = map->used[index] == 0;
  if (fresh) {
    map->used[index] = 1;
    map->key[index] = key;
    map->n++;
  }
  map->val[index] = value;
  return fresh;
}

static int64_t compare_keys(uint8_t *env, const uint8_t *x, const uint8_t *y) {
  (void)env;
  uint64_t a = 0, b = 0;
  __builtin_memcpy(&a, x, sizeof a);
  __builtin_memcpy(&b, y, sizeof b);
  return a < b ? -1 : (a > b ? 1 : 0);
}

uint64_t *mh_keys(MsArena *arena, const MirHash *map) {
  uint64_t *out = MS_ARENA_NEW_ARRAY(arena, uint64_t, (size_t)map->n + 1);
  uint32_t count = 0;
  for (uint32_t index = 0; index < map->cap; index++) {
    if (map->used[index] != 0) {
      out[count++] = map->key[index];
    }
  }
  if (count > 1) {
    ms_sort((uint8_t *)out, count, sizeof *out, compare_keys, NULL);
  }
  return out;
}
