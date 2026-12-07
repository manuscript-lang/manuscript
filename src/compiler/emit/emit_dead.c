/* compiler/emit/emit_dead.c: drops the register definitions nothing reads.
 *
 * The emitter writes a MIR value's register where the value is made, and a use that takes the value through a stack
 * cell, a held result or a cell's address reads the cell and not the register: the `load`, `ptrtoint` or `add` that
 * made it stays unread (a quarter of the loads of the test executable of the router). Such a line has no effect;
 * LLVM would delete it, but only after reading it. A line that defines a register by a pure operation and whose register
 * is named nowhere else is dropped, and so are the lines that only fed it (found by counting names again, so a chain
 * goes away together). Loads that are volatile stay: Debug builds use them to keep a value in its frame slot. */
#include "compiler/emit/emit_func.h"

#include "base/alloc.h"
#include "base/hash.h"

typedef struct Name {
  size_t at, len; /* the register's name in the text, after `%` */
  uint32_t count; /* the times it is named, its definition included */
  uint32_t line;  /* 1 + the number of the pure line that defines it; 0 when none does */
  size_t def_at, def_end; /* that line's bytes */
} Name;

typedef struct Names {
  Name *entries;
  uint32_t *index; /* open addressing over `entries`; UINT32_MAX empty */
  size_t mask, len;
} Names;

static const uint8_t NAME_BYTE[256] = {
    ['.'] = 1, ['0'] = 1, ['1'] = 1, ['2'] = 1, ['3'] = 1, ['4'] = 1, ['5'] = 1, ['6'] = 1, ['7'] = 1, ['8'] = 1,
    ['9'] = 1, ['A'] = 1, ['B'] = 1, ['C'] = 1, ['D'] = 1, ['E'] = 1, ['F'] = 1, ['G'] = 1, ['H'] = 1, ['I'] = 1,
    ['J'] = 1, ['K'] = 1, ['L'] = 1, ['M'] = 1, ['N'] = 1, ['O'] = 1, ['P'] = 1, ['Q'] = 1, ['R'] = 1, ['S'] = 1,
    ['T'] = 1, ['U'] = 1, ['V'] = 1, ['W'] = 1, ['X'] = 1, ['Y'] = 1, ['Z'] = 1, ['_'] = 1, ['a'] = 1, ['b'] = 1,
    ['c'] = 1, ['d'] = 1, ['e'] = 1, ['f'] = 1, ['g'] = 1, ['h'] = 1, ['i'] = 1, ['j'] = 1, ['k'] = 1, ['l'] = 1,
    ['m'] = 1, ['n'] = 1, ['o'] = 1, ['p'] = 1, ['q'] = 1, ['r'] = 1, ['s'] = 1, ['t'] = 1, ['u'] = 1, ['v'] = 1,
    ['w'] = 1, ['x'] = 1, ['y'] = 1, ['z'] = 1,
};

static inline bool name_byte(uint8_t byte) {
  return NAME_BYTE[byte] != 0;
}

static Name *name_entry(Names *names, const uint8_t *text, size_t at, size_t len, bool add) {
  size_t slot = ms_hash_span(ms_span_of(text + at, len)) & names->mask;
  while (names->index[slot] != UINT32_MAX) {
    Name *entry = &names->entries[names->index[slot]];
    if (entry->len == len && __builtin_memcmp(text + entry->at, text + at, len) == 0) {
      return entry;
    }
    slot = (slot + 1) & names->mask;
  }
  if (!add) {
    return NULL;
  }
  names->entries[names->len] = (Name){.at = at, .len = len};
  names->index[slot] = (uint32_t)names->len++;
  return &names->entries[names->len - 1];
}

/* Adds `delta` to the count of every register the span `[at, end)` names. */
static void count_line(Names *names, const uint8_t *text, size_t at, size_t end, bool add, int delta) {
  for (size_t pos = at; pos < end;) {
    const uint8_t *pct = __builtin_memchr(text + pos, '%', end - pos);
    if (pct == NULL) {
      break;
    }
    const size_t start = (size_t)(pct - text) + 1;
    size_t stop = start;
    while (stop < end && name_byte(text[stop])) {
      stop++;
    }
    if (stop > start) {
      Name *entry = name_entry(names, text, start, stop - start, add);
      if (entry != NULL) {
        entry->count = (uint32_t)((int)entry->count + delta);
      }
    }
    pos = stop;
  }
}

/* Takes the line `[at, end)` out of the counts and queues each register it leaves named only by its own definition. */
static void drop_line(Names *names, const uint8_t *text, size_t at, size_t end, size_t *queue, size_t *queued) {
  for (size_t pos = at; pos < end;) {
    const uint8_t *pct = __builtin_memchr(text + pos, '%', end - pos);
    if (pct == NULL) {
      break;
    }
    const size_t start = (size_t)(pct - text) + 1;
    size_t stop = start;
    while (stop < end && name_byte(text[stop])) {
      stop++;
    }
    if (stop > start) {
      Name *entry = name_entry(names, text, start, stop - start, false);
      if (entry != NULL && --entry->count == 1 && entry->line != 0) {
        queue[(*queued)++] = (size_t)(entry - names->entries);
      }
    }
    pos = stop;
  }
}

static bool starts(const uint8_t *text, size_t at, size_t end, const char *prefix, size_t len) {
  return at + len <= end && __builtin_memcmp(text + at, prefix, len) == 0;
}

#define STARTS(text, at, end, lit) starts((text), (at), (end), (lit), sizeof(lit) - 1)

/* The register a line `  %name = <operation> ...` defines when the operation has no effect, else false. */
static bool pure_definition(const uint8_t *text, size_t at, size_t end, size_t *name, size_t *name_len) {
  if (!STARTS(text, at, end, "  %")) {
    return false;
  }
  *name = at + 3;
  size_t stop = *name;
  while (stop < end && name_byte(text[stop])) {
    stop++;
  }
  *name_len = stop - *name;
  if (*name_len == 0 || !STARTS(text, stop, end, " = ") || stop + 3 >= end) {
    return false;
  }
  const size_t op = stop + 3;
  switch (text[op]) {
  case 'a':
    return STARTS(text, op, end, "add ") || STARTS(text, op, end, "and ") || STARTS(text, op, end, "ashr ");
  case 'g':
    return STARTS(text, op, end, "getelementptr ");
  case 'i':
    return STARTS(text, op, end, "icmp ") || STARTS(text, op, end, "inttoptr ");
  case 'l':
    return STARTS(text, op, end, "load i") || STARTS(text, op, end, "load ptr") ||
           STARTS(text, op, end, "load double") || STARTS(text, op, end, "load float") ||
           STARTS(text, op, end, "lshr ");
  case 'm':
    return STARTS(text, op, end, "mul ");
  case 'o':
    return STARTS(text, op, end, "or ");
  case 'p':
    return STARTS(text, op, end, "ptrtoint ") || STARTS(text, op, end, "phi ");
  case 's':
    return STARTS(text, op, end, "sub ") || STARTS(text, op, end, "shl ") || STARTS(text, op, end, "sext ") ||
           STARTS(text, op, end, "select ");
  case 't':
    return STARTS(text, op, end, "trunc ");
  case 'x':
    return STARTS(text, op, end, "xor ");
  case 'z':
    return STARTS(text, op, end, "zext ");
  default:
    return false;
  }
}

void emit_drop_dead_definitions(MsStrBuild *body) {
  const MsSpan span = ms_strbuild_span(body);
  const uint8_t *text = span.ptr;
  size_t lines = 1;
  size_t mentions = 0; /* the `%` signs: no more names than these are ever added */
  for (size_t at = 0; at < span.len; at++) {
    lines += text[at] == '\n' ? 1 : 0;
    mentions += text[at] == '%' ? 1 : 0;
  }
  Names names = {.entries = ms_alloc((mentions + 1) * sizeof(Name)), .mask = 1};
  while (names.mask < mentions * 2 + 2) {
    names.mask <<= 1;
  }
  names.index = ms_alloc(names.mask * sizeof(uint32_t));
  __builtin_memset(names.index, 0xff, names.mask * sizeof(uint32_t));
  names.mask -= 1;
  count_line(&names, text, 0, span.len, true, 1);
  /* The pure definitions, each found once; those whose register nothing else names start the queue. */
  size_t *queue = ms_alloc((names.len + 1) * sizeof(size_t));
  size_t queued = 0;
  size_t number = 0;
  for (size_t at = 0; at < span.len; number++) {
    const uint8_t *newline = __builtin_memchr(text + at, '\n', span.len - at);
    const size_t end = newline == NULL ? span.len : (size_t)(newline - text);
    size_t name = 0;
    size_t name_len = 0;
    if (pure_definition(text, at, end, &name, &name_len)) {
      Name *entry = name_entry(&names, text, name, name_len, false);
      if (entry != NULL && entry->line == 0) {
        entry->line = (uint32_t)number + 1;
        entry->def_at = at;
        entry->def_end = end;
        if (entry->count == 1) {
          queue[queued++] = (size_t)(entry - names.entries);
        }
      }
    }
    at = end + 1;
  }
  bool *dead = ms_alloc_zeroed(lines + 1);
  size_t dropped = 0;
  while (queued > 0) {
    const Name *entry = &names.entries[queue[--queued]];
    dead[entry->line - 1] = true;
    dropped++;
    drop_line(&names, text, entry->def_at, entry->def_end, queue, &queued);
  }
  if (dropped != 0) {
    MsStrBuild out = ms_strbuild_new();
    ms_list_reserve(&out.bytes, 1, span.len);
    number = 0;
    for (size_t at = 0; at < span.len; number++) {
      const uint8_t *newline = __builtin_memchr(text + at, '\n', span.len - at);
      const size_t end = newline == NULL ? span.len : (size_t)(newline - text);
      if (!dead[number]) {
        ms_strbuild_append(&out, ms_span_of(text + at, end - at));
        if (newline != NULL) {
          ms_strbuild_append_byte(&out, '\n');
        }
      }
      at = end + 1;
    }
    ms_strbuild_free(body);
    *body = out;
  }
  ms_free(dead);
  ms_free(queue);
  ms_free(names.entries);
  ms_free(names.index);
}
