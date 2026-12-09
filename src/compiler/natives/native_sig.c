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
