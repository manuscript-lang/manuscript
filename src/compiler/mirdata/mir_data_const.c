/* compiler/mirdata/mir_data_const.c: the static image of a constant list or map. The recipe (MirListConst) is read
 * against the value's type and written as the leaves the code generators would build, at the offsets
 * mir_mem_layout gives the whole type, so a use that loads the image sees what a built value holds. */
#include "abi/layout.h"
#include "base/map.h"
#include "base/string.h"
#include "compiler/mirdata/mir_data_internal.h"

MS_LIST_DEFINE(ConstRelocList, const_reloc_list, MirReloc)

/* One register leaf of a value: its bits, or the address of a symbol. */
typedef struct ConstLeaf {
  uint64_t bits;
  bool is_data;
  uint32_t sym;
} ConstLeaf;

MS_LIST_DEFINE(ConstLeafList, const_leaf_list, ConstLeaf)

static void const_leaves(DataCx *cx, MirTy ty, const int64_t **w, ConstLeafList *out);

/* A symbol holding `size` bytes and the relocations gathered while writing them. */
static uint32_t const_sym(DataCx *cx, const char *kind, uint8_t *bytes, uint32_t size, uint32_t align, ConstRelocList *relocs) {
  MirDataSym sym = {.name = mird_name(cx, kind, (uint32_t)cx->data->syms.len), .size = size, .align = align, .bytes = ms_span_of(bytes, size)};
  sym.nrelocs = (uint32_t)relocs->len;
  sym.relocs = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirReloc, relocs->len + 1);
  for (size_t i = 0; i < relocs->len; i++) sym.relocs[i] = relocs->ptr[i];
  const_reloc_list_free(relocs);
  return mird_add_sym(cx, &sym);
}

static void put_bits(uint8_t *dst, uint64_t bits, uint32_t width) {
  for (uint32_t b = 0; b < width; b++) dst[b] = (uint8_t)(bits >> (8 * b));
}

/* Writes `leaves` (the leaves of type `ty`) into `dst`, `base` bytes into its symbol. */
static void write_leaves(DataCx *cx, MirTy ty, const ConstLeafList *values, uint8_t *dst, uint32_t base, ConstRelocList *relocs) {
  const MsSpan leaves = mir_leaves(cx->layouts, ty);
  uint32_t *offsets = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint32_t, leaves.len + 1);
  (void)mir_type_layout(cx->layouts, ty, offsets);
  for (size_t i = 0; i < leaves.len && i < values->len; i++) {
    const ConstLeaf *leaf = &values->ptr[i];
    if (leaf->is_data) {
      put_bits(dst + offsets[i], 0, 8); /* a backend that reads the addend from the bytes (Cranelift on Mach-O and COFF) must see 0 */
      const_reloc_list_push(relocs, (MirReloc){base + offsets[i], {.kind = MREF_DATA, .index = leaf->sym}});
      continue;
    }
    uint64_t bits = leaf->bits;
    if (leaves.ptr[i] == MIR_LEAF_F32) {
      double wide = 0;
      __builtin_memcpy(&wide, &bits, sizeof wide);
      const float narrow = (float)wide;
      uint32_t narrow_bits = 0;
      __builtin_memcpy(&narrow_bits, &narrow, sizeof narrow_bits);
      bits = narrow_bits;
    }
    put_bits(dst + offsets[i], bits, mir_leaf_size(leaves.ptr[i]));
  }
}

/* The elements array of a list: `count` elements of `elem` read from the recipe. */
static uint32_t const_elements(DataCx *cx, MirTy elem, uint32_t count, const int64_t **w) {
  const MirMemLayout mem = mir_type_mem(cx->layouts, elem);
  const uint32_t stride = mem.size, size = stride * count;
  uint8_t *bytes = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, size);
  ConstRelocList relocs = {0};
  for (uint32_t i = 0; i < count; i++) {
    ConstLeafList values = {0};
    const_leaves(cx, elem, w, &values);
    write_leaves(cx, elem, &values, bytes + (size_t)i * stride, i * stride, &relocs);
    const_leaf_list_free(&values);
  }
  return const_sym(cx, "cd", bytes, size, 16, &relocs);
}

/* The image of a map of `count` entries: the `MsMap` header, its entries and its index, laid out by the
 * runtime's own table code with the hashes the runtime computes, so lookups probe it like any map. Int and
 * String keys only (the lowering checks). */
static uint32_t const_map(DataCx *cx, MirTy ty, uint32_t count, const int64_t **w) {
  const MirTyData *d = mir_ty_data(cx->module, ty);
  const MirMemLayout key = mir_type_mem(cx->layouts, d->args[0]), value = mir_type_mem(cx->layouts, d->args[1]);
  const MsMapLayout layout = ms_map_layout_of(key.size, key.align, value.size, value.align);
  uint8_t *image = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, sizeof(MsMap));
  ConstRelocList image_relocs = {0}, slot_relocs = {0};
  MsMap table = {0};
  if (count != 0) {
    ms_table_reserve(&table, &layout, count);
    for (uint32_t i = 0; i < count; i++) {
      uint8_t *entry = ms_table_next_entry(&table, &layout);
      const uint32_t at = (uint32_t)(entry - table.slots);
      __builtin_memset(entry, 0, layout.stride); /* padding and relocated words are zero, so the image is the same on every host */
      uint64_t hash = 0;
      if (d->args[0] == MIR_STR) {
        MsString text = ms_string_from_span(ms_names_span(&cx->module->strings, (MsName)(*w)[0]));
        hash = ms_string_hash(&text);
        ms_string_release(&text);
      } else {
        hash = ms_hash_int((uint64_t)(*w)[0]);
      }
      hash |= MS_MAP_LIVE;
      mir_put_le64(entry, hash);
      ConstLeafList keys = {0}, values = {0};
      const_leaves(cx, d->args[0], w, &keys);
      const_leaves(cx, d->args[1], w, &values);
      write_leaves(cx, d->args[0], &keys, entry + layout.key_offset, at + (uint32_t)layout.key_offset, &slot_relocs);
      write_leaves(cx, d->args[1], &values, entry + layout.value_offset, at + (uint32_t)layout.value_offset, &slot_relocs);
      const_leaf_list_free(&keys);
      const_leaf_list_free(&values);
      ms_table_publish(&table, hash);
    }
    const uint32_t slots_size = (uint32_t)(table.used * layout.stride), index_size = (uint32_t)((table.mask + 1) * 8);
    uint8_t *slots = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, slots_size), *index = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, index_size);
    __builtin_memcpy(slots, table.slots, slots_size);
    __builtin_memcpy(index, table.index, index_size);
    ConstRelocList none = {0};
    const_reloc_list_push(&image_relocs, (MirReloc){0, {.kind = MREF_DATA, .index = const_sym(cx, "cd", slots, slots_size, 16, &slot_relocs)}});
    const_reloc_list_push(&image_relocs, (MirReloc){8, {.kind = MREF_DATA, .index = const_sym(cx, "cd", index, index_size, 8, &none)}});
    mir_put_le64(image + 16, table.len);
    mir_put_le64(image + 24, table.used);
    mir_put_le64(image + 32, table.used);
    mir_put_le64(image + 40, table.mask);
    ms_table_free(&table);
  }
  return const_sym(cx, "cd", image, sizeof(MsMap), 8, &image_relocs);
}

static void push_data(ConstLeafList *out, uint32_t sym) { const_leaf_list_push(out, (ConstLeaf){.is_data = true, .sym = sym}); }
static void push_bits(ConstLeafList *out, uint64_t bits) { const_leaf_list_push(out, (ConstLeaf){.bits = bits}); }

/* The word `String?` holds in its second leaf for none: the static tag with no length. */
static uint64_t none_string_word(void) { return (uint64_t)MS_STRING_TAG_STATIC << MS_STRING_TAG_SHIFT; }

/* Reads the value of type `ty` from the recipe at `*w` and appends its leaves. */
static void const_leaves(DataCx *cx, MirTy ty, const int64_t **w, ConstLeafList *out) {
  const MirTyData *d = mir_ty_data(cx->module, ty);
  const int64_t word = *(*w)++;
  if (d->kind == MK_LIST) {
    if (word != 0) push_data(out, const_elements(cx, d->elem, (uint32_t)word, w)); else push_bits(out, 0);
    push_bits(out, (uint64_t)word);
    push_bits(out, 0);
  } else if (mir_ty_is_map_or_set(cx->module, ty)) {
    const uint32_t made = const_map(cx, ty, (uint32_t)word, w);
    const MirDataSym *image = &cx->data->syms.ptr[made]; /* a map is its header inline: its words, with the symbols they point at */
    for (uint32_t i = 0; i < MIR_MAP_WORDS; i++) {
      uint64_t bits = 0;
      for (uint32_t b = 0; b < 8; b++) bits |= (uint64_t)image->bytes.ptr[i * 8 + b] << (8 * b);
      bool pointed = false;
      for (uint32_t r = 0; r < image->nrelocs; r++) {
        if (image->relocs[r].offset != i * 8) continue;
        push_data(out, image->relocs[r].to.index);
        pointed = true;
      }
      if (!pointed) push_bits(out, bits);
    }
  } else if (ty == MIR_STR) {
    bool is_static = false;
    uint64_t lo = 0, hi = 0;
    mir_str_lit_words(ms_names_span(&cx->module->strings, (MsName)word), &is_static, &lo, &hi);
    if (is_static) push_data(out, mird_string_sym(cx, (uint32_t)word)); else push_bits(out, lo);
    push_bits(out, hi);
  } else if (d->is_opt) {
    const size_t first = out->len;
    const bool str_like = mir_is_str_like(cx->layouts, ty), flagged = mir_opt_has_flag(cx->layouts, ty);
    const size_t width = mir_leaves(cx->layouts, ty).len;
    if (word != 0) {
      if (flagged) push_bits(out, 1);
      const_leaves(cx, mir_opt_elem(cx->module, ty), w, out);
    } else if (str_like) {
      push_bits(out, 0);
      push_bits(out, none_string_word());
    }
    while (out->len - first < width) push_bits(out, 0);
  } else if (d->kind == MK_ALT) {
    const MirShape *shape = mir_shape(cx->layouts, ty);
    if (shape->alt == MIR_ALT_BOXED) {
      push_data(out, mird_unit_sym(cx, ty, d->id, (uint32_t)word));
      return;
    }
    push_bits(out, (uint64_t)word);
    for (size_t i = 1; i < shape->leaves.len; i++) push_bits(out, 0);
  } else {
    push_bits(out, (uint64_t)word);
  }
}

void mird_const_view(DataCx *cx, const MirFunc *func, const MirInst *inst) {
  MirModule *module = cx->module;
  const size_t id = (size_t)inst->imm.i;
  if (id >= module->list_consts.len || cx->data->list_consts.ptr[id] != MIR_NONE || module->list_consts.ptr[id].count == 0) return;
  const MirTy ty = mir_value_ty(func, inst->res);
  const int64_t *w = &module->list_const_values.ptr[module->list_consts.ptr[id].start];
  const uint32_t count = (uint32_t)*w++;
  cx->data->list_consts.ptr[id] = mir_ty_is_map_or_set(module, ty) ? const_map(cx, ty, count, &w)
                                                                     : const_elements(cx, mir_ty_data(module, ty)->elem, count, &w);
}
