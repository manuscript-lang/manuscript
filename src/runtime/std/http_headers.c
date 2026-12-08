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

/* RFC 9110 tchar canonicalization tables: valid tchars map to their upper/lower form, non-tchars map to 0. */
static const uint8_t CANON_UPPER[256] = {
    ['!'] = '!', ['#'] = '#', ['$'] = '$', ['%'] = '%', ['&'] = '&', ['\''] = '\'', ['*'] = '*', ['+'] = '+',
    ['-'] = '-', ['.'] = '.', ['0'] = '0', ['1'] = '1', ['2'] = '2', ['3'] = '3', ['4'] = '4', ['5'] = '5',
    ['6'] = '6', ['7'] = '7', ['8'] = '8', ['9'] = '9', ['A'] = 'A', ['B'] = 'B', ['C'] = 'C', ['D'] = 'D',
    ['E'] = 'E', ['F'] = 'F', ['G'] = 'G', ['H'] = 'H', ['I'] = 'I', ['J'] = 'J', ['K'] = 'K', ['L'] = 'L',
    ['M'] = 'M', ['N'] = 'N', ['O'] = 'O', ['P'] = 'P', ['Q'] = 'Q', ['R'] = 'R', ['S'] = 'S', ['T'] = 'T',
    ['U'] = 'U', ['V'] = 'V', ['W'] = 'W', ['X'] = 'X', ['Y'] = 'Y', ['Z'] = 'Z', ['^'] = '^', ['_'] = '_',
    ['`'] = '`', ['a'] = 'A', ['b'] = 'B', ['c'] = 'C', ['d'] = 'D', ['e'] = 'E', ['f'] = 'F', ['g'] = 'G',
    ['h'] = 'H', ['i'] = 'I', ['j'] = 'J', ['k'] = 'K', ['l'] = 'L', ['m'] = 'M', ['n'] = 'N', ['o'] = 'O',
    ['p'] = 'P', ['q'] = 'Q', ['r'] = 'R', ['s'] = 'S', ['t'] = 'T', ['u'] = 'U', ['v'] = 'V', ['w'] = 'W',
    ['x'] = 'X', ['y'] = 'Y', ['z'] = 'Z', ['|'] = '|', ['~'] = '~',
};

static const uint8_t CANON_LOWER[256] = {
    ['!'] = '!', ['#'] = '#', ['$'] = '$', ['%'] = '%', ['&'] = '&', ['\''] = '\'', ['*'] = '*', ['+'] = '+',
    ['-'] = '-', ['.'] = '.', ['0'] = '0', ['1'] = '1', ['2'] = '2', ['3'] = '3', ['4'] = '4', ['5'] = '5',
    ['6'] = '6', ['7'] = '7', ['8'] = '8', ['9'] = '9', ['A'] = 'a', ['B'] = 'b', ['C'] = 'c', ['D'] = 'd',
    ['E'] = 'e', ['F'] = 'f', ['G'] = 'g', ['H'] = 'h', ['I'] = 'i', ['J'] = 'j', ['K'] = 'k', ['L'] = 'l',
    ['M'] = 'm', ['N'] = 'n', ['O'] = 'o', ['P'] = 'p', ['Q'] = 'q', ['R'] = 'r', ['S'] = 's', ['T'] = 't',
    ['U'] = 'u', ['V'] = 'v', ['W'] = 'w', ['X'] = 'x', ['Y'] = 'y', ['Z'] = 'z', ['^'] = '^', ['_'] = '_',
    ['`'] = '`', ['a'] = 'a', ['b'] = 'b', ['c'] = 'c', ['d'] = 'd', ['e'] = 'e', ['f'] = 'f', ['g'] = 'g',
    ['h'] = 'h', ['i'] = 'i', ['j'] = 'j', ['k'] = 'k', ['l'] = 'l', ['m'] = 'm', ['n'] = 'n', ['o'] = 'o',
    ['p'] = 'p', ['q'] = 'q', ['r'] = 'r', ['s'] = 's', ['t'] = 't', ['u'] = 'u', ['v'] = 'v', ['w'] = 'w',
    ['x'] = 'x', ['y'] = 'y', ['z'] = 'z', ['|'] = '|', ['~'] = '~',
};

/* Writes the canonical spelling of `name` (the same length) to `out`. */
static void canonical_into(MsSpan name, uint8_t *restrict out) {
  const uint8_t *restrict src = name.ptr;
  const size_t len = name.len;
  const uint8_t *tbl = CANON_UPPER;
  for (size_t i = 0; i < len; i++) {
    const uint8_t b = src[i];
    const uint8_t c = tbl[b];
    if (__builtin_expect(c == 0, 0)) {
      __builtin_memcpy(out, src, len); /* a name that is not a token keeps its spelling */
      return;
    }
    out[i] = c;
    tbl = b == '-' ? CANON_UPPER : CANON_LOWER;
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

static inline int span_compare_fast(MsSpan a, MsSpan b) {
  const size_t n = a.len < b.len ? a.len : b.len;
  if (n > 0) {
    if (a.ptr[0] != b.ptr[0]) {
      return (int)a.ptr[0] - (int)b.ptr[0];
    }
    if (n > 1) {
      const int cmp = __builtin_memcmp(a.ptr + 1, b.ptr + 1, n - 1);
      if (cmp != 0) {
        return cmp;
      }
    }
  }
  return a.len == b.len ? 0 : a.len < b.len ? -1 : 1;
}

MsHeaders *ms_headers_from_received(const MsHeaderField *fields, size_t count) {
  MsHeaders *headers = ms_headers_new();
  if (count == 0) {
    return headers;
  }
  size_t bytes = 0;
  for (size_t i = 0; i < count; i++) {
    bytes += fields[i].name.len + fields[i].value.len;
  }
  if (bytes > 0) {
    ms_list_reserve(&headers->text, 1, bytes);
  }
  ms_list_reserve(&headers->groups, sizeof(Group), count);
  ms_list_reserve(&headers->values, sizeof(Slice), count);
  uint8_t *const text_ptr = headers->text.ptr;
  Group *const groups = (Group *)(void *)headers->groups.ptr;
  Slice *const values = (Slice *)(void *)headers->values.ptr;
  size_t text_len = 0;
  size_t group_count = 0;
  size_t value_count = 0;
  for (size_t i = 0; i < count; i++) {
    const MsSpan raw_name = fields[i].name;
    const MsSpan raw_value = fields[i].value;
    const Slice name = {.at = text_len, .len = raw_name.len};
    if (raw_name.len > 0) {
      canonical_into(raw_name, text_ptr + text_len);
    }
    const MsSpan spelled = ms_span_of(name.len > 0 ? text_ptr + name.at : NULL, name.len);
    size_t low = 0; /* groups stay sorted, and a canonical spelling is the same bytes for every case */
    size_t high = group_count;
    int order = 1;
    while (low < high) {
      const size_t mid = low + (high - low) / 2;
      const Group *g = &groups[mid];
      order = span_compare_fast(spelled, ms_span_of(g->name.len > 0 ? text_ptr + g->name.at : NULL, g->name.len));
      if (order > 0) {
        low = mid + 1;
      } else if (order < 0) {
        high = mid;
      } else {
        /* the group already holds this spelling: store only the value and insert into the group's run */
        const Slice val = {.at = text_len, .len = raw_value.len};
        if (raw_value.len > 0) {
          __builtin_memcpy(text_ptr + text_len, raw_value.ptr, raw_value.len);
          text_len += raw_value.len;
        }
        Group *hit = &groups[mid];
        const size_t at = hit->first + hit->count;
        if (at < value_count) {
          __builtin_memmove(values + at + 1, values + at, (value_count - at) * sizeof(Slice));
          for (size_t j = 0; j < group_count; j++) {
            if (j != mid && groups[j].first >= at) {
              groups[j].first++;
            }
          }
        }
        values[at] = val;
        value_count++;
        hit->count++;
        break;
      }
    }
    if (order != 0) {
      text_len += name.len;
      const Slice val = {.at = text_len, .len = raw_value.len};
      if (raw_value.len > 0) {
        __builtin_memcpy(text_ptr + text_len, raw_value.ptr, raw_value.len);
        text_len += raw_value.len;
      }
      values[value_count] = val;
      if (low < group_count) {
        __builtin_memmove(groups + low + 1, groups + low, (group_count - low) * sizeof(Group));
      }
      groups[low] = (Group){.name = name, .first = value_count, .count = 1};
      value_count++;
      group_count++;
    }
  }
  headers->text.len = text_len;
  headers->groups.len = group_count;
  headers->values.len = value_count;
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
