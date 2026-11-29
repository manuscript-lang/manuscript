/* compiler/natives/native_sig.c: looks a runtime native up in the generated sorted tables of signatures. */
#include "compiler/natives/native_sigs.h"

static int64_t cmp_span_cstr(MsSpan a, const char *b) {
  return ms_span_compare(a, ms_span_of_text(b));
}

const MsNativeSig *ms_native_sig_find(MsSpan name) {
  unsigned lo = 0;
  unsigned hi = ms_native_sig_count;
  while (lo < hi) {
    const unsigned mid = lo + (hi - lo) / 2;
    const int64_t cmp = cmp_span_cstr(name, ms_native_sigs[mid].name);
    if (cmp == 0) {
      return &ms_native_sigs[mid];
    }
    if (cmp < 0) {
      hi = mid;
    } else {
      lo = mid + 1;
    }
  }
  return NULL;
}

static int64_t cmp_method(MsSpan type, MsSpan operation, const char *method) {
  const MsSpan full = ms_span_of_text(method);
  const size_t n1 = type.len < full.len ? type.len : full.len;
  for (size_t i = 0; i < n1; i++) {
    if (type.ptr[i] != full.ptr[i]) {
      return (int64_t)type.ptr[i] - (int64_t)full.ptr[i];
    }
  }
  if (full.len <= type.len) {
    return 1;
  }
  if (full.ptr[type.len] != '.') {
    return (int64_t)'.' - (int64_t)full.ptr[type.len];
  }
  return ms_span_compare(operation, ms_span_of(full.ptr + type.len + 1, full.len - type.len - 1));
}

const MsNativeSig *ms_native_sig_find_method(MsSpan type, MsSpan operation) {
  unsigned lo = 0;
  unsigned hi = ms_native_method_count;
  while (lo < hi) {
    const unsigned mid = lo + (hi - lo) / 2;
    const int64_t cmp = cmp_method(type, operation, ms_native_methods[mid].method);
    if (cmp == 0) {
      return &ms_native_sigs[ms_native_methods[mid].index];
    }
    if (cmp < 0) {
      hi = mid;
    } else {
      lo = mid + 1;
    }
  }
  return NULL;
}

const char *ms_native_repr_find(MsSpan type) {
  unsigned lo = 0;
  unsigned hi = ms_native_repr_count;
  while (lo < hi) {
    const unsigned mid = lo + (hi - lo) / 2;
    const int64_t cmp = cmp_span_cstr(type, ms_native_reprs[mid].type);
    if (cmp == 0) {
      return ms_native_reprs[mid].repr;
    }
    if (cmp < 0) {
      hi = mid;
    } else {
      lo = mid + 1;
    }
  }
  return NULL;
}

const char *ms_native_op_find(MsSpan name) {
  unsigned lo = 0;
  unsigned hi = ms_native_op_count;
  while (lo < hi) {
    const unsigned mid = lo + (hi - lo) / 2;
    const int64_t cmp = cmp_span_cstr(name, ms_native_ops[mid].name);
    if (cmp == 0) {
      return ms_native_ops[mid].op;
    }
    if (cmp < 0) {
      hi = mid;
    } else {
      lo = mid + 1;
    }
  }
  return NULL;
}
