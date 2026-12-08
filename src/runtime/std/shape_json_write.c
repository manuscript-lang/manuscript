/* JSON text of a value, walked through its shape table. See shape_json.h. The writer natives of json.h do the
 * framing, escaping, indent and budgets; this file decides what to write for each shape. */
#include "base/map.h"
#include "abi/status.h"
#include "runtime/core/obj.h"
#include "runtime/std/encoding.h"
#include "runtime/core/task.h"
#include "runtime/std/json.h"
#include "runtime/std/json_internal.h"
#include "runtime/std/shape_json.h"
#include "runtime/std/shape_text.h"
#include "runtime/std/shape_slot.h"

/* The walk is recursive and grows the task's stack; the writer refuses data nested past JSON_DEPTH_CEILING, and the
 * walk stops once it has. */
enum { MAX_DEPTH = 2 * JSON_DEPTH_CEILING };

#define AT(type, address) ((const type *)(const void *)(address))

typedef struct Encode {
  const MsShapeTable *table;
  JsonWriter *writer;
} Encode;

/* Whether a value was written: 0, or -1 when it has no JSON form and nothing was written. */
enum { WRITTEN = 0, NO_FORM = -1 };

static int encode(Encode *encode, uint32_t shape, const uint8_t *slot, int depth);

static int no_form(Encode *state) {
  state->writer->lost = true;
  return NO_FORM;
}

/* Writes a number in a slot: 8-byte unsigned goes through the unsigned writer, smaller integers are widened.
 */
static int encode_number(Encode *state, const MsShape *shape, const uint8_t *slot) {
  if (shape->kind == MS_SHAPE_UINT && shape->size == 8) {
    msstd_json_w_uint(state->writer, (int64_t)ms_shape_read_unsigned(shape, slot));
  } else if (shape->kind == MS_SHAPE_UINT) {
    msstd_json_w_int(state->writer, (int64_t)ms_shape_read_unsigned(shape, slot));
  } else if (shape->kind == MS_SHAPE_INT) {
    msstd_json_w_int(state->writer, ms_shape_read_signed(shape, slot));
  } else if (shape->size == 4) {
    msstd_json_w_float32(state->writer, (double)*AT(float, slot));
  } else {
    msstd_json_w_float(state->writer, *AT(double, slot));
  }
  return WRITTEN;
}

/* One array item; an element without a JSON form is `null`. */
static void encode_item(Encode *state, uint32_t shape, const uint8_t *slot, int depth) {
  json_w_separate(state->writer);
  if (encode(state, shape, slot, depth + 1) == NO_FORM) {
    msstd_json_w_undo(state->writer);
    json_w_separate(state->writer);
    json_w_put(state->writer, ms_span_of_text("null"));
  }
}

static int encode_list(Encode *state, const MsShape *shape, const uint8_t *slot, int depth) {
  const MsList *list = AT(MsList, slot);
  const MsShape *element = ms_shape_at(state->table, shape->elem);
  const size_t len = list->len;
  const uint8_t *const data = (const uint8_t *)list->ptr;
  json_w_open(state->writer, '[');
  if ((element->flags & (MS_SHAPE_JSON_FORM | MS_SHAPE_BOXED)) == 0) {
    if (element->kind == MS_SHAPE_INT && element->size == 8) {
      const int64_t *vals = AT(int64_t, data);
      for (size_t at = 0; at < len; at++) {
        json_w_separate(state->writer);
        msstd_json_w_int(state->writer, vals[at]);
      }
      json_w_close(state->writer, ']');
      return WRITTEN;
    }
    if (element->kind == MS_SHAPE_FLOAT && element->size == 8) {
      const double *vals = AT(double, data);
      for (size_t at = 0; at < len; at++) {
        json_w_separate(state->writer);
        msstd_json_w_float(state->writer, vals[at]);
      }
      json_w_close(state->writer, ']');
      return WRITTEN;
    }
    if (element->kind == MS_SHAPE_STRING) {
      const MsString *vals = AT(MsString, data);
      for (size_t at = 0; at < len; at++) {
        json_w_separate(state->writer);
        json_w_put_quoted(state->writer, ms_string_span(&vals[at]), false);
      }
      json_w_close(state->writer, ']');
      return WRITTEN;
    }
    if (element->kind == MS_SHAPE_BOOL) {
      for (size_t at = 0; at < len; at++) {
        json_w_separate(state->writer);
        json_w_put(state->writer, ms_span_of_text(data[at] ? "true" : "false"));
      }
      json_w_close(state->writer, ']');
      return WRITTEN;
    }
  }
  const size_t stride = element->size;
  for (size_t at = 0; at < len; at++) {
    encode_item(state, shape->elem, data + at * stride, depth);
  }
  json_w_close(state->writer, ']');
  return WRITTEN;
}

static int encode_bytes(Encode *state, const uint8_t *slot) {
  MsString text = ms_string_empty();
  msstd_encoding_base64_encode((const MsBytes *)(const void *)slot, 0, 1, &text);
  msstd_json_w_string(state->writer, &text);
  ms_string_release(&text);
  return WRITTEN;
}

/* The entry layout of a map or set shape. */
static MsMapLayout map_layout(const MsShapeTable *table, const MsShape *shape) {
  const MsShape *key = ms_shape_at(table, shape->elem);
  if (shape->kind == MS_SHAPE_SET) {
    return ms_map_layout_of(key->size, key->align, 0, 1);
  }
  const MsShape *value = ms_shape_at(table, shape->value);
  return ms_map_layout_of(key->size, key->align, value->size, value->align);
}

static const uint8_t *live_entry(const MsMap *map, const MsMapLayout *layout, size_t at) {
  const uint8_t *entry = map->slots + at * layout->stride;
  return (*AT(uint64_t, entry) & MS_MAP_LIVE) != 0 ? entry : NULL;
}

static int encode_set(Encode *state, const MsShape *shape, const uint8_t *slot, int depth) {
  const MsMap *map = AT(MsMap, slot);
  const MsMapLayout layout = map_layout(state->table, shape);
  msstd_json_w_begin_array(state->writer);
  for (size_t at = 0; at < map->used; at++) {
    const uint8_t *entry = live_entry(map, &layout, at);
    if (entry != NULL) {
      encode_item(state, shape->elem, entry + layout.key_offset, depth);
    }
  }
  msstd_json_w_end_array(state->writer);
  return WRITTEN;
}

/* An alternative whose cases all lack a payload: a map key can name its case. */
static bool plain_alternative(const MsShapeTable *table, const MsShape *shape) {
  if (shape->kind != MS_SHAPE_ALTERNATIVE || shape->count == 0) {
    return false;
  }
  for (uint32_t at = 0; at < shape->count; at++) {
    if (ms_shape_member(table, shape->first + at)->count != 0) {
      return false;
    }
  }
  return true;
}

static bool keyable(const MsShapeTable *table, const MsShape *key) {
  switch (key->kind) {
  case MS_SHAPE_STRING:
  case MS_SHAPE_INT:
  case MS_SHAPE_UINT:
  case MS_SHAPE_BOOL:
  case MS_SHAPE_FLOAT:
  case MS_SHAPE_DECIMAL:
    return true;
  default:
    return (key->flags & MS_SHAPE_TEXT_FORM) != 0 || plain_alternative(table, key);
  }
}

static void encode_key(Encode *state, uint32_t shape_index, const uint8_t *slot) {
  const MsShape *shape = ms_shape_at(state->table, shape_index);
  if (shape->kind == MS_SHAPE_STRING) {
    msstd_json_w_key(state->writer, AT(MsString, slot));
    return;
  }
  MsString name = ms_string_empty();
  if (plain_alternative(state->table, shape)) {
    const MsShapeMember *which = ms_shape_active_case(state->table, shape, ms_shape_resolve(shape, slot));
    name = ms_string_static(ms_span_of_text(ms_shape_text(state->table, which->name)));
  } else {
    ms_shape_text_at(state->table, shape_index, slot, false, &name);
  }
  msstd_json_w_key(state->writer, &name);
  ms_string_release(&name);
}

/* A map is an object keyed by the text of its keys; a value without a JSON form leaves its entry out. */
static int encode_map(Encode *state, const MsShape *shape, const uint8_t *slot, int depth) {
  if (!keyable(state->table, ms_shape_at(state->table, shape->elem))) {
    return no_form(state);
  }
  const MsMap *map = AT(MsMap, slot);
  const MsMapLayout layout = map_layout(state->table, shape);
  msstd_json_w_begin_object(state->writer);
  for (size_t at = 0; at < map->used; at++) {
    const uint8_t *entry = live_entry(map, &layout, at);
    if (entry == NULL) {
      continue;
    }
    encode_key(state, shape->elem, entry + layout.key_offset);
    if (encode(state, shape->value, entry + layout.value_offset, depth + 1) == NO_FORM) {
      msstd_json_w_undo(state->writer);
    }
  }
  msstd_json_w_end_object(state->writer);
  return WRITTEN;
}

static int encode_optional(Encode *state, const MsShape *shape, const uint8_t *slot, int depth) {
  const uint8_t *payload = ms_shape_some(shape, slot);
  if (payload == NULL) {
    msstd_json_w_null(state->writer);
    return WRITTEN;
  }
  return encode(state, shape->elem, payload, depth + 1);
}

/* Writes member `field` of the value at `base` unless it has no JSON form; an absent optional is left out. */
static void encode_member(Encode *state, const MsShapeMember *field, const uint8_t *base, int depth) {
  uint32_t shape_index = field->shape;
  const uint8_t *slot = ms_shape_member_at(base, field);
  const MsShape *shape = ms_shape_at(state->table, shape_index);
  if (shape->kind == MS_SHAPE_OPTIONAL && (shape->flags & MS_SHAPE_JSON_FORM) == 0) {
    slot = ms_shape_some(shape, ms_shape_resolve(shape, slot));
    if (slot == NULL) {
      return;
    }
    shape_index = shape->elem;
  }
  json_w_key_span(state->writer, ms_span_of_text(ms_shape_text(state->table, field->name)));
  if (encode(state, shape_index, slot, depth + 1) == NO_FORM) {
    msstd_json_w_undo(state->writer);
  }
}

static int encode_record(Encode *state, const MsShape *shape, const uint8_t *base, int depth) {
  json_w_open(state->writer, '{');
  for (uint32_t at = 0; at < shape->count; at++) {
    encode_member(state, ms_shape_member(state->table, shape->first + at), base, depth);
  }
  json_w_close(state->writer, '}');
  return WRITTEN;
}

/* A bare case is its name; a case with fields is `{"Case": {fields}}`. */
static int encode_alternative(Encode *state, const MsShape *shape, const uint8_t *base, int depth) {
  const MsShapeMember *which = ms_shape_active_case(state->table, shape, base);
  const MsSpan name = ms_span_of_text(ms_shape_text(state->table, which->name));
  if (which->count == 0) {
    json_w_put_quoted(state->writer, name, false);
    return WRITTEN;
  }
  json_w_open(state->writer, '{');
  json_w_key_span(state->writer, name);
  json_w_open(state->writer, '{');
  for (uint32_t at = 0; at < which->count; at++) {
    encode_member(state, ms_shape_member(state->table, which->first + at), base, depth);
  }
  json_w_close(state->writer, '}');
  json_w_close(state->writer, '}');
  return WRITTEN;
}

typedef struct TreeEncodeCall {
  Encode *state;
  const MsShape *shape;
  const uint8_t *slot;
  int depth;
  int result;
} TreeEncodeCall;

static int encode_tree_here(Encode *state, const MsShape *shape, const uint8_t *slot, int depth);

static void encode_tree_call(void *argument) {
  TreeEncodeCall *call = argument;
  call->result = encode_tree_here(call->state, call->shape, call->slot, call->depth);
}

/* Sixteen levels of the walk take a few KiB of stack, far below the room `ms_stack_call` keeps, so the stack is checked
 * once per sixteen levels rather than at every value. */
enum { STACK_CHECK_LEVELS = 16 };

static inline int encode_tree_step(Encode *state, const MsShape *shape, const uint8_t *slot, int depth) {
  if (depth % STACK_CHECK_LEVELS != 0) {
    return encode_tree_here(state, shape, slot, depth);
  }
  TreeEncodeCall call = {.state = state, .shape = shape, .slot = slot, .depth = depth};
  ms_stack_call(encode_tree_call, &call);
  return call.result;
}

/* The untyped JSON value is its own document: its case holds the value, a number as its token text.
 * Walks arrays and objects of JsonValue directly without re-entering the generic shape dispatcher. */
static int encode_tree_here(Encode *state, const MsShape *shape, const uint8_t *slot, int depth) {
  if (depth >= MAX_DEPTH) {
    return no_form(state);
  }
  const uint8_t *base = ms_shape_resolve(shape, slot);
  const MsShapeMember *first = ms_shape_member(state->table, shape->first);
  const MsShapeMember *which = ms_shape_active_case(state->table, shape, base);
  const MsShapeMember *field = ms_shape_member(state->table, which->first);
  const uint8_t *payload = ms_shape_member_at(base, field);
  switch (which - first) {
  case 0:
    json_w_put(state->writer, ms_span_of_text("null"));
    return WRITTEN;
  case 1:
    json_w_put(state->writer, ms_span_of_text(*payload ? "true" : "false"));
    return WRITTEN;
  case 2:
    json_w_number(state->writer, AT(MsString, payload));
    return WRITTEN;
  case 3:
    json_w_put_quoted(state->writer, ms_string_span(AT(MsString, payload)), false);
    return WRITTEN;
  case 4: {
    const MsList *list = AT(MsList, payload);
    const MsShape *list_shape = ms_shape_at(state->table, field->shape);
    const MsShape *elem = ms_shape_at(state->table, list_shape->elem);
    const size_t len = list->len;
    const size_t stride = elem->size;
    const uint8_t *const data = (const uint8_t *)list->ptr;
    json_w_open(state->writer, '[');
    if ((elem->flags & MS_SHAPE_JSON_TREE) != 0 && elem->kind == MS_SHAPE_ALTERNATIVE) {
      for (size_t at = 0; at < len; at++) {
        json_w_separate(state->writer);
        if (encode_tree_step(state, elem, data + at * stride, depth + 1) == NO_FORM) {
          msstd_json_w_undo(state->writer);
          json_w_separate(state->writer);
          json_w_put(state->writer, ms_span_of_text("null"));
        }
      }
    } else {
      for (size_t at = 0; at < len; at++) {
        encode_item(state, list_shape->elem, data + at * stride, depth);
      }
    }
    json_w_close(state->writer, ']');
    return WRITTEN;
  }
  case 5: {
    const MsMap *map = AT(MsMap, payload);
    const MsShape *map_shape = ms_shape_at(state->table, field->shape);
    const MsShape *key_shape = ms_shape_at(state->table, map_shape->elem);
    const MsShape *val_shape = ms_shape_at(state->table, map_shape->value);
    if (key_shape->kind == MS_SHAPE_STRING && (val_shape->flags & MS_SHAPE_JSON_TREE) != 0 &&
        val_shape->kind == MS_SHAPE_ALTERNATIVE) {
      const MsMapLayout layout = ms_map_layout_of(key_shape->size, key_shape->align, val_shape->size, val_shape->align);
      json_w_open(state->writer, '{');
      const size_t used = map->used;
      const size_t stride = layout.stride;
      const uint8_t *entry = map->slots;
      for (size_t at = 0; at < used; at++, entry += stride) {
        if ((*AT(uint64_t, entry) & MS_MAP_LIVE) == 0) {
          continue;
        }
        json_w_key_span(state->writer, ms_string_span(AT(MsString, entry + layout.key_offset)));
        if (encode_tree_step(state, val_shape, entry + layout.value_offset, depth + 1) == NO_FORM) {
          msstd_json_w_undo(state->writer);
        }
      }
      json_w_close(state->writer, '}');
      return WRITTEN;
    }
    return encode(state, field->shape, payload, depth + 1);
  }
  default:
    return encode(state, field->shape, payload, depth + 1);
  }
}

/* A BigInt or Decimal is its digits, written as a number. */
static int encode_digits(Encode *state, uint32_t shape_index, const uint8_t *slot) {
  MsString digits = ms_string_empty();
  ms_shape_text_at(state->table, shape_index, slot, false, &digits);
  json_w_number(state->writer, &digits);
  ms_string_release(&digits);
  return WRITTEN;
}

static int encode_here(Encode *state, uint32_t shape_index, const uint8_t *slot, int depth) {
  const MsShape *shape = ms_shape_at(state->table, shape_index);
  if (depth >= MAX_DEPTH) {
    return no_form(state);
  }
  if ((shape->flags & MS_SHAPE_JSON_FORM) != 0) {
    const MsShapeHook *hook = ms_shape_hook(state->table, shape_index);
    if (hook != NULL && hook->json_encode != NULL) {
      MsOwnSlot own;
      const uint8_t status = hook->json_encode(ms_own_gather(&own, state->table, shape, slot), state->writer);
      ms_own_done(&own);
      return status == 0 ? WRITTEN : no_form(state);
    }
  }
  if ((shape->flags & MS_SHAPE_JSON_TREE) != 0 && shape->kind == MS_SHAPE_ALTERNATIVE) {
    return encode_tree_here(state, shape, slot, depth);
  }
  const uint8_t *value = ms_shape_resolve(shape, slot);
  switch (shape->kind) {
  case MS_SHAPE_BOOL:
    json_w_put(state->writer, ms_span_of_text(*value ? "true" : "false"));
    return WRITTEN;
  case MS_SHAPE_INT:
  case MS_SHAPE_UINT:
  case MS_SHAPE_FLOAT:
    return encode_number(state, shape, value);
  case MS_SHAPE_STRING:
    json_w_put_quoted(state->writer, ms_string_span(AT(MsString, value)), false);
    return WRITTEN;
  case MS_SHAPE_BYTES:
    return encode_bytes(state, value);
  case MS_SHAPE_LIST:
    return encode_list(state, shape, value, depth);
  case MS_SHAPE_SET:
    return encode_set(state, shape, value, depth);
  case MS_SHAPE_MAP:
    return encode_map(state, shape, value, depth);
  case MS_SHAPE_OPTIONAL:
    return encode_optional(state, shape, value, depth);
  case MS_SHAPE_RECORD:
    return encode_record(state, shape, value, depth);
  case MS_SHAPE_ALTERNATIVE:
    return encode_alternative(state, shape, value, depth);
  case MS_SHAPE_BIGINT:
  case MS_SHAPE_DECIMAL:
    return encode_digits(state, shape_index, value);
  case MS_SHAPE_OBJECT: {
    const MsObjectCodec *codec = ms_object_codec(ms_shape_text(state->table, shape->name));
    if (codec == NULL) {
      return no_form(state);
    }
    MsString text = ms_string_empty();
    codec->text(*(MsObj *const *)(const void *)value, &text);
    msstd_json_w_string(state->writer, &text);
    ms_string_release(&text);
    return WRITTEN;
  }
  default: /* VOID, OPAQUE, FUNCTION */
    return no_form(state);
  }
}

typedef struct EncodeCall {
  Encode *state;
  uint32_t shape_index;
  const uint8_t *slot;
  int depth;
  int result;
} EncodeCall;

static void encode_call(void *argument) {
  EncodeCall *call = argument;
  call->result = encode_here(call->state, call->shape_index, call->slot, call->depth);
}

static int encode(Encode *state, uint32_t shape_index, const uint8_t *slot, int depth) {
  if (depth % STACK_CHECK_LEVELS != 0) {
    return encode_here(state, shape_index, slot, depth);
  }
  EncodeCall call = {.state = state, .shape_index = shape_index, .slot = slot, .depth = depth};
  ms_stack_call(encode_call, &call);
  return call.result;
}

uint8_t msstd_json_w_value(void *writer, const MsShapeTable *table, const void *slot) {
  Encode state = {.table = table, .writer = writer};
  return encode(&state, table->image->root, slot, 0) == WRITTEN ? 0 : 1;
}

uint8_t msstd_json_stringify(const MsShapeTable *table, const void *value, uint8_t has_max_bytes,
                             int64_t max_bytes, uint8_t has_indent, int64_t indent, uint8_t strict,
                             uint8_t html_safe, MsString *out, MsString *err) {
  (void)err; /* a failure here has no text beyond its status */
  JsonWriter writer;
  json_writer_init(&writer, has_max_bytes, max_bytes, has_indent, indent);
  if (html_safe != 0) {
    msstd_json_w_html_safe(&writer);
  }
  Encode state = {.table = table, .writer = &writer};
  const int written = encode(&state, table->image->root, value, 0);
  uint8_t status = MS_STATUS_OK;
  if (written == NO_FORM || (strict != 0 && msstd_json_w_lost(&writer) != 0)) {
    status = MS_STATUS_INVALID_DATA;
  } else {
    status = msstd_json_w_finish(&writer, out);
  }
  json_writer_destroy(&writer);
  return status;
}
