/* runtime/std/http_headers.c: the header multimap. Every name and value is a slice of one text buffer; a group
 * is a name and a run of value slices. Building, copying or freeing headers is a few allocations whatever the field
 * count, and lookups scan the groups, which is right for the tens of fields a head may carry. Text a change
 * replaces stays in the buffer until the headers are freed. */
#include "runtime/std/http_headers.h"

#include "base/alloc.h"
#include "base/utf8.h"

typedef struct Slice {
  size_t at; /* in the text buffer */
  size_t len;
} Slice;

typedef struct Group {
  Slice name;   /* the spelling of the first use */
  size_t first; /* values[first, first + count) */
  size_t count; /* at least one */
} Group;

struct MsHeaders {
  MsObj object;
  MsList text;   /* uint8_t */
  MsList groups; /* Group */
  MsList values; /* Slice */
};

bool ms_header_valid_name(MsSpan name) {
  for (size_t i = 0; i < name.len; i++) {
    if (!ms_header_token_byte(name.ptr[i])) {
      return false;
    }
  }
  return name.len > 0;
}

bool ms_header_valid_value(MsSpan value) {
  for (size_t i = 0; i < value.len; i++) {
    const uint8_t b = value.ptr[i];
    if ((b < 32 && b != '\t') || b == 127) {
      return false;
    }
  }
  return ms_utf8_is_valid(value.ptr, value.len);
}

/* Writes the canonical spelling of `name` (the same length) to `out`. */
static void canonical_into(MsSpan name, uint8_t *out) {
  bool upper = true;
  bool token = true;
  for (size_t i = 0; i < name.len; i++) {
    const uint8_t b = name.ptr[i];
    const uint8_t lower = b | 0x20;
    token = token && ms_header_token_byte(b);
    out[i] = lower >= 'a' && lower <= 'z' ? (upper ? lower ^ 0x20 : lower) : b;
    upper = b == '-';
  }
  if (!token) { /* a name that is not a token keeps its spelling */
    __builtin_memcpy(out, name.ptr, name.len);
  }
}

void ms_header_canonical(MsSpan name, MsStrBuild *out) {
  if (name.len == 0) {
    return;
  }
  uint8_t *at = ms_list_extend(&out->bytes, 1, name.len);
  canonical_into(name, at);
}

static uint8_t fold(uint8_t b) {
  return (uint8_t)(b >= 'A' && b <= 'Z' ? b + 32 : b);
}

/* Compares ASCII case-insensitively: negative, zero or positive like memcmp. */
static int fold_compare(MsSpan a, MsSpan b) {
  const size_t n = a.len < b.len ? a.len : b.len;
  for (size_t i = 0; i < n; i++) {
    const int d = (int)fold(a.ptr[i]) - (int)fold(b.ptr[i]);
    if (d != 0) {
      return d;
    }
  }
  return a.len == b.len ? 0 : a.len < b.len ? -1 : 1;
}

static Group *group_at(const MsHeaders *headers, size_t index) {
  return (Group *)(void *)headers->groups.ptr + index;
}

static Slice *value_at(const MsHeaders *headers, size_t index) {
  return (Slice *)(void *)headers->values.ptr + index;
}

static MsSpan text_of(const MsHeaders *headers, Slice slice) {
  return ms_span_of(headers->text.ptr + slice.at, slice.len);
}

/* Copies `bytes` to the end of the text buffer. `bytes` must not point into it. */
static Slice store(MsHeaders *headers, MsSpan bytes) {
  const Slice slice = {.at = headers->text.len, .len = bytes.len};
  if (bytes.len == 0) {
    return slice;
  }
  __builtin_memcpy(ms_list_extend(&headers->text, 1, bytes.len), bytes.ptr, bytes.len);
  return slice;
}

static Group *find_group(const MsHeaders *headers, MsSpan name) {
  for (size_t i = 0; i < headers->groups.len; i++) {
    Group *group = group_at(headers, i);
    if (group->name.len == name.len && fold_compare(text_of(headers, group->name), name) == 0) {
      return group;
    }
  }
  return NULL;
}

/* Inserts a value slice after the group's last one; later groups' runs move up by one. */
static void push_value(MsHeaders *headers, Group *group, Slice value) {
  const size_t at = group->first + group->count;
  (void)ms_list_extend(&headers->values, sizeof value, 1);
  __builtin_memmove(value_at(headers, at + 1), value_at(headers, at), (headers->values.len - 1 - at) * sizeof value);
  *value_at(headers, at) = value;
  for (size_t i = 0; i < headers->groups.len; i++) {
    Group *other = group_at(headers, i);
    other->first += other != group && other->first >= at ? 1 : 0;
  }
  group->count++;
}

/* Drops `count` value slices from `at`; later groups' runs move down. */
static void drop_values(MsHeaders *headers, size_t at, size_t count) {
  __builtin_memmove(value_at(headers, at), value_at(headers, at + count),
                    (headers->values.len - at - count) * sizeof(Slice));
  headers->values.len -= count;
  for (size_t i = 0; i < headers->groups.len; i++) {
    Group *other = group_at(headers, i);
    other->first -= other->first > at ? count : 0;
  }
}

/* Adds a group at index `at` whose one value is `value`. */
static void insert_group(MsHeaders *headers, size_t at, Slice name, Slice value) {
  const Group group = {.name = name, .first = headers->values.len, .count = 1};
  ms_list_push(&headers->values, sizeof value, &value);
  (void)ms_list_extend(&headers->groups, sizeof group, 1);
  __builtin_memmove(group_at(headers, at + 1), group_at(headers, at), (headers->groups.len - 1 - at) * sizeof group);
  *group_at(headers, at) = group;
}

static void headers_drop(MsObj *object) {
  ms_headers_free((MsHeaders *)(void *)object);
}

/* The copy a record's `.clone()` makes of the headers it holds; headers have one owner, so nothing else copies them. */
static MsObj *headers_clone(MsObj *object) {
  return &ms_headers_copy((const MsHeaders *)(const void *)object)->object;
}

void ms_bytes_list_free(MsList *list) {
  for (size_t i = 0; i < list->len; i++) {
    MsBytes *bytes = (MsBytes *)(void *)list->ptr + i;
    ms_bytes_free(bytes);
  }
  ms_list_free(list);
}

MsHeaders *ms_headers_new(void) {
  MsHeaders *headers = ms_alloc(sizeof *headers);
  *headers = (MsHeaders){.object = {.clone = headers_clone, .drop = headers_drop}};
  return headers;
}

void ms_headers_free(MsHeaders *headers) {
  ms_list_free(&headers->text);
  ms_list_free(&headers->groups);
  ms_list_free(&headers->values);
  ms_free(headers);
}

MsObj *ms_headers_object(MsHeaders *headers) {
  return &headers->object;
}

const MsHeaders *ms_headers_of(const MsObj *object) {
  return (const MsHeaders *)(const void *)object;
}

static void copy_list(MsList *into, const MsList *from, size_t element_size) {
  if (from->len == 0) {
    return;
  }
  __builtin_memcpy(ms_list_extend(into, element_size, from->len), from->ptr, from->len * element_size);
}

MsHeaders *ms_headers_copy(const MsHeaders *headers) {
  MsHeaders *copy = ms_headers_new();
  copy_list(&copy->text, &headers->text, 1);
  copy_list(&copy->groups, &headers->groups, sizeof(Group));
  copy_list(&copy->values, &headers->values, sizeof(Slice));
  return copy;
}

void ms_headers_add(MsHeaders *headers, MsSpan name, MsSpan value) {
  Group *group = find_group(headers, name);
  if (group != NULL) {
    push_value(headers, group, store(headers, value));
    return;
  }
  const Slice named = store(headers, name);
  insert_group(headers, headers->groups.len, named, store(headers, value));
}

uint8_t ms_headers_append(MsHeaders *headers, MsSpan name, MsSpan value) {
  if (!ms_header_valid_name(name)) {
    return MS_STATUS_INVALID_INPUT;
  }
  ms_headers_add(headers, name, value);
  return MS_STATUS_OK;
}

void ms_headers_set(MsHeaders *headers, MsSpan name, MsSpan value) {
  Group *group = find_group(headers, name);
  if (group == NULL) {
    ms_headers_add(headers, name, value);
    return;
  }
  drop_values(headers, group->first + 1, group->count - 1);
  group->count = 1;
  *value_at(headers, group->first) = store(headers, value);
}

bool ms_headers_remove(MsHeaders *headers, MsSpan name) {
  Group *group = find_group(headers, name);
  if (group == NULL) {
    return false;
  }
  const Group gone = *group;
  const size_t index = (size_t)(group - group_at(headers, 0));
  headers->groups.len--;
  __builtin_memmove(group, group + 1, (headers->groups.len - index) * sizeof gone);
  drop_values(headers, gone.first, gone.count);
  return true;
}

bool ms_headers_first(const MsHeaders *headers, MsSpan name, MsSpan *out) {
  const Group *group = find_group(headers, name);
  if (group == NULL) {
    return false;
  }
  *out = text_of(headers, *value_at(headers, group->first));
  return true;
}

bool ms_headers_values(const MsHeaders *headers, MsSpan name, MsList *out) {
  const Group *group = find_group(headers, name);
  if (group == NULL) {
    return false;
  }
  *out = (MsList){0};
  for (size_t v = 0; v < group->count; v++) {
    const MsBytes copy = ms_bytes_from_span(text_of(headers, *value_at(headers, group->first + v)));
    ms_list_push(out, sizeof copy, &copy);
  }
  return true;
}

size_t ms_headers_group_count(const MsHeaders *headers) {
  return headers->groups.len;
}

MsSpan ms_headers_group_name(const MsHeaders *headers, size_t group) {
  return text_of(headers, group_at(headers, group)->name);
}

size_t ms_headers_group_size(const MsHeaders *headers, size_t group) {
  return group_at(headers, group)->count;
}

MsSpan ms_headers_group_value(const MsHeaders *headers, size_t group, size_t index) {
  return text_of(headers, *value_at(headers, group_at(headers, group)->first + index));
}

MsHeaders *ms_headers_from_received(const MsHeaderField *fields, size_t count) {
  MsHeaders *headers = ms_headers_new();
  size_t bytes = 0;
  for (size_t i = 0; i < count; i++) {
    bytes += fields[i].name.len + fields[i].value.len;
  }
  ms_list_reserve(&headers->text, 1, bytes);
  ms_list_reserve(&headers->groups, sizeof(Group), count);
  ms_list_reserve(&headers->values, sizeof(Slice), count);
  for (size_t i = 0; i < count; i++) {
    const Slice name = {.at = headers->text.len, .len = fields[i].name.len};
    canonical_into(fields[i].name, ms_list_extend(&headers->text, 1, name.len));
    const MsSpan spelled = text_of(headers, name);
    size_t low = 0; /* groups stay sorted, and a canonical spelling is the same bytes for every case */
    size_t high = headers->groups.len;
    int order = 1;
    while (low < high && order != 0) {
      const size_t mid = low + (high - low) / 2;
      order = ms_span_compare(spelled, ms_headers_group_name(headers, mid));
      low = order > 0 ? mid + 1 : low;
      high = order < 0 ? mid : high;
      if (order == 0) {
        headers->text.len = name.at; /* the group already holds this spelling */
        push_value(headers, group_at(headers, mid), store(headers, fields[i].value));
      }
    }
    if (order != 0) {
      insert_group(headers, low, name, store(headers, fields[i].value));
    }
  }
  return headers;
}

bool ms_headers_is_text(const MsHeaders *headers) {
  if (ms_utf8_is_ascii(headers->text.ptr, headers->text.len)) {
    return true; /* every value is ASCII, the common case */
  }
  for (size_t v = 0; v < headers->values.len; v++) {
    const MsSpan value = text_of(headers, *value_at(headers, v));
    if (!ms_utf8_is_valid(value.ptr, value.len)) {
      return false;
    }
  }
  return true;
}
