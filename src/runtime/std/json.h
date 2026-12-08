/* ms_rt/json.h: the @std/data/json natives (src/runtime/std/json_*.c). Fallible functions return a status (0
 * ok, 1 InvalidInput, 3 LimitExceeded, 4 InvalidData) and write their result through `out` only on success. A
 * document and a writer are handle objects the program owns; node ids are only valid for the document that
 * issued them. Symbols are listed in src/runtime/symbols/json.txt.
 *
 * The untyped `JsonValue` has a layout the compiler chooses, so it passes a constructor `ctor(case, payload, out)`
 * with the value's descriptor that moves a payload (a Bool byte, a String, a list or a String-keyed map of the
 * alternative) into a new value of the case (null 0, bool 1, number 2, string 3, array 4, object 5). */
#ifndef MS_RUNTIME_STD_JSON_H
#define MS_RUNTIME_STD_JSON_H

#include "abi/status.h"
#include "base/desc.h"
#include "base/list.h"
#include "base/map.h"
#include "base/string.h"


typedef int64_t (*JsonCtorFn)(int64_t kind, uint8_t *payload, uint8_t *out);

/* Parses `text` into a document: on success *out is a new handle object the caller owns and *root the root
 * node id. A syntax error is InvalidData and, when `err` is not null, sets it to `line L, column C:
 * <reason>`. */
uint8_t msstd_json_parse(const MsString *text, uint8_t has_max_bytes, int64_t max_bytes,
                         uint8_t has_max_depth, int64_t max_depth, uint8_t has_max_values, int64_t max_values,
                         void **out, uint32_t *root, MsString *err);

/* Builds the node `id` of a parsed document as one value of the alternative `desc` describes, with the same
 * constructor `msstd_json_parse_tree` takes; written to `out` on success. */
uint8_t msstd_json_node_tree(const void *doc, uint32_t id, const MsTypeDesc *desc, JsonCtorFn ctor, uint8_t *out);

/* Parses `text` straight into a value of the recursive alternative described by `desc`, built by `ctor` (see
 * the notes above), written to `out` on success. */
uint8_t msstd_json_parse_tree(const MsString *text, uint8_t has_max_bytes, int64_t max_bytes,
                              uint8_t has_max_depth, int64_t max_depth, uint8_t has_max_values,
                              int64_t max_values, const MsTypeDesc *desc, JsonCtorFn ctor, uint8_t *out,
                              MsString *err);

/* Reading a document: a node's kind, a Bool's value, a string or number's text and an object's keys (views
 * into the document), the child count of an array or object, and the node ids of children. `i` is below the
 * count. */
uint8_t msstd_json_kind(const void *d, uint32_t id);
uint8_t msstd_json_bool(const void *d, uint32_t id);
void msstd_json_text(const void *d, uint32_t id, MsString *out);
/* Borrowed views into the parsed document's text buffer (no allocation). */
MsSpan ms_json_text_span(const void *d, uint32_t id);
MsSpan ms_json_key_span(const void *d, uint32_t id, int64_t i);

/* The cold path of a typed decode: records why node `id` was rejected (code 0 the value does not fit type
 * `text`, 1 expected kind `text`, 2 missing field `text`, 3 unknown field, 4 unknown variant), and reads the
 * message back for the failed decode of the document under `root`. */
void msstd_json_mismatch(const void *d, uint32_t id, int64_t code, const MsString *text);
void msstd_json_mismatch_text(const void *d, uint32_t root, MsString *out);
int64_t msstd_json_len(const void *d, uint32_t id);
uint32_t msstd_json_item(const void *d, uint32_t id, int64_t i);
void msstd_json_key(const void *d, uint32_t id, int64_t i, MsString *out);

/* Fields: the index of member `key` of an object (-1 when absent). */
int64_t msstd_json_find(const void *d, uint32_t id, const MsString *key);

/* Scalars: number text as an Int (also within lo..=hi), a UInt64 as its bit pattern, a Float32 as the double
 * holding it, a Float. A text that is not an in-range number is InvalidInput. */
uint8_t msstd_json_dec_int(const MsString *text, int64_t *out);
uint8_t msstd_json_dec_int_in(const MsString *text, int64_t lo, int64_t hi, int64_t *out);
uint8_t msstd_json_dec_uint(const MsString *text, int64_t *out);
uint8_t msstd_json_dec_float32(const MsString *text, double *out);
uint8_t msstd_json_dec_float(const MsString *text, double *out);

/* The writer: typed encoders call it in document order. A budget (`has_*`, value) that is negative makes
 * `finish` answer InvalidInput; the first failure (the byte budget, a number that is not JSON, nesting past
 * the ceiling) is kept and every later call does nothing. `w_tree` walks a value of the untyped alternative
 * through `view`, which calls back into the writer's scalar natives and `tree_array` and `tree_object` for
 * containers. */
void *msstd_json_writer_new(uint8_t has_max_bytes, int64_t max_bytes, uint8_t has_indent, int64_t indent);

/* Makes the writer escape `<`, `>`, `&`, U+2028 and U+2029 in strings as `\\uXXXX`, so the text can sit in an HTML page. */
void msstd_json_w_html_safe(void *writer);
void msstd_json_w_item(void *w);
void msstd_json_w_key(void *w, const MsString *key);
void msstd_json_w_undo(void *w);
void msstd_json_w_begin_array(void *w);
void msstd_json_w_end_array(void *w);
void msstd_json_w_begin_object(void *w);
void msstd_json_w_end_object(void *w);
void msstd_json_w_no_form(void *w);
uint8_t msstd_json_w_lost(const void *w);
void msstd_json_w_null(void *w);
void msstd_json_w_bool(void *w, uint8_t value);
void msstd_json_w_int(void *w, int64_t value);
void msstd_json_w_uint(void *w, int64_t value);
void msstd_json_w_float32(void *w, double value);
void msstd_json_w_float(void *w, double value);
void msstd_json_w_number(void *w, const MsString *text);
void msstd_json_w_string(void *w, const MsString *text);
uint8_t msstd_json_w_finish(void *w, MsString *out);

#endif
