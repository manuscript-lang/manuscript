/* ms_rt/shape_json.h: JSON serialization and decoding through shape tables (abi/shape.h). */
#ifndef MS_RUNTIME_STD_SHAPE_JSON_H
#define MS_RUNTIME_STD_SHAPE_JSON_H

#include "abi/shape.h"

/* Native handle encoded/decoded as JSON text, resolved by shape name. */
typedef struct MsObjectCodec {
  const char *name;
  void (*text)(const MsObj *object, MsString *out);
  uint8_t (*parse)(const MsString *text, MsObj **out);
} MsObjectCodec;

const MsObjectCodec *ms_object_codec(const char *name);

uint8_t msstd_json_w_value(void *writer, const MsShapeTable *table, const void *slot);
uint8_t msstd_json_stringify(const MsShapeTable *table, const void *value, uint8_t has_max_bytes,
                             int64_t max_bytes, uint8_t has_indent, int64_t indent, uint8_t strict,
                             uint8_t html_safe, MsString *out, MsString *err);

/* Builds a value of the table's root shape from the JSON `text` into `out` (size of the root shape; zeroed
 * here). The six budgets are the (has, value) pairs of JsonLimits. An unknown object member fails unless
 * `ignore_unknown_fields`. Returns the status of a syntax or limit failure, or MS_STATUS_INVALID_DATA with
 * `err` set to the reason ("invalid data: at $.a[0]: expected number, found string") when the document
 * does not fit the type; on failure nothing is left owned in `out`. */
uint8_t msstd_json_decode(const MsShapeTable *table, const MsString *text, uint8_t has_max_bytes,
                          int64_t max_bytes, uint8_t has_max_depth, int64_t max_depth, uint8_t has_max_values,
                          int64_t max_values, uint8_t ignore_unknown_fields, void *out, MsString *err);

typedef int64_t (*JsonCtorFn)(int64_t kind, uint8_t *payload, uint8_t *out);
uint8_t msstd_json_parse_tree(const MsString *text, uint8_t has_max_bytes, int64_t max_bytes,
                              uint8_t has_max_depth, int64_t max_depth, uint8_t has_max_values,
                              int64_t max_values, const MsTypeDesc *desc, JsonCtorFn ctor, uint8_t *out,
                              MsString *err);

#endif
