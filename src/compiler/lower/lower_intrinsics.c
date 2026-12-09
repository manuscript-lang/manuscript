/* Runtime natives that lowering writes out as MIR instead of calling, and how the runtime represents an extern type.
 * Both are lowering's own knowledge of the code it emits; the operations are listed in lower_native.c. */
#include "compiler/lower/lower_internal.h"

typedef struct NativeName {
  const char *name;
  const char *value;
} NativeName;

static const char *find_name(const NativeName *table, size_t count, MsSpan name) {
  for (size_t at = 0; at < count; at++) {
    if (ms_span_is_text(name, table[at].name)) {
      return table[at].value;
    }
  }
  return NULL;
}

static const NativeName native_ops[] = {
    {"msrt_bits_count_ones", "popcnt"},
    {"msrt_bits_leading_zeros", "clz"},
    {"msrt_bits_rotate_left", "rotl"},
    {"msrt_bits_rotate_right", "rotr"},
    {"msrt_bits_trailing_zeros", "ctz"},
    {"msrt_bits_wrapping_add", "iadd"},
    {"msrt_bits_wrapping_multiply", "imul"},
    {"msrt_bits_wrapping_subtract", "isub"},
    {"msrt_bytes_is_empty", "list_is_empty"},
    {"msrt_bytes_length", "list_len"},
    {"msrt_bytesbuilder_length", "list_len"},
    {"msrt_float32_from_bits", "float32_bits_float"},
    {"msrt_float32_to_bits", "float32_bits"},
    {"msrt_float_from_bits", "bits_float"},
    {"msrt_float_to_bits", "float_bits"},
    {"msrt_float_truncate_to_int", "ftruncate_int"},
    {"msrt_list_is_empty", "list_is_empty"},
    {"msrt_list_length", "list_len"},
    {"msrt_string_scalar_at", "scalar_at"},
    {"msrt_string_is_empty", "str_is_empty"},
    {"msrt_string_length", "str_bytes"},
    {"msstd_math_ceil", "fceil"},
    {"msstd_math_floor", "ffloor"},
    {"msstd_math_sqrt", "fsqrt"},
    {"msstd_math_truncate", "ftrunc"},
};

/* The operation lowering writes out in place of a call of the native called `name`, or NULL. The operation names no
 * parameter types: lowering sees the operands. */
const char *fn_native_op(MsSpan name) {
  return find_name(native_ops, MS_COUNT_OF(native_ops), name);
}

static const NativeName native_reprs[] = {
    {"BigInt", "value"},
    {"Bytes", "bytes_buffer"},
    {"BytesBuilder", "bytes_buffer"},
    {"Decimal", "inline24"},
    {"Map", "collection"},
    {"Set", "collection"},
};

/* How the runtime represents the extern type `type`: `bytes_buffer` (a Bytes buffer), `inline<N>` (a plain value of N
 * bytes it reads and writes by address), `collection` (a multi-word collection object) or `value` (an immutable value
 * object). NULL for a default handle object. */
const char *fn_native_repr(MsSpan type) {
  return find_name(native_reprs, MS_COUNT_OF(native_reprs), type);
}

/* The natives that read a value by its shape table and have no declaration: lowering builds their calls itself
 * (`msstd_value_text`, `to_string`, `equals` and `hash`). */
bool fn_shape_native(MsSpan name) {
  static const char *const names[] = {"msstd_value_text", "msstd_value_to_string", "msstd_value_equals", "msstd_value_hash"};
  for (size_t at = 0; at < MS_COUNT_OF(names); at++) {
    if (ms_span_is_text(name, names[at])) return true;
  }
  return false;
}
