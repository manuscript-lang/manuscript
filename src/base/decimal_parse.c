/* base/decimal_parse.c: exact decimal text to a Decimal (decimal_parse.h). */
#include "base/decimal_parse.h"

#include "base/wide.h"

bool ms_decimal_parse(MsSpan sp, MsDecimal *out) {
  size_t end = sp.len, i = 0, dot = sp.len, epos = sp.len;
  if (end > 0 && sp.ptr[end - 1] == 'd') end--;
  const bool neg = end > 0 && sp.ptr[0] == '-';
  if (end > 0 && (sp.ptr[0] == '-' || sp.ptr[0] == '+')) i = 1;
  const size_t ms = i;
  for (size_t k = ms; k < end && epos == sp.len; k++)
    if (sp.ptr[k] == 'e' || sp.ptr[k] == 'E') epos = k;
  const size_t me = epos == sp.len ? end : epos;
  if (me == ms) return false;
  size_t lz = 0, tz = 0, cnt = 0;
  bool nz = false;
  for (size_t k = ms; k < me; k++) {
    if (sp.ptr[k] == '.' && dot == sp.len) {
      dot = k;
      continue;
    }
    if (sp.ptr[k] < '0' || sp.ptr[k] > '9') return false;
    cnt++;
    if (sp.ptr[k] == '0' && !nz)
      lz++;
    else {
      nz = true;
      tz = sp.ptr[k] == '0' ? tz + 1 : 0;
    }
  }
  if (dot != sp.len && (dot == ms || dot == me - 1)) return false;
  int64_t exp = 0;
  bool eneg = false;
  size_t es = epos == sp.len ? end : epos + 1;
  if (epos != sp.len) {
    if (es < end && (sp.ptr[es] == '-' || sp.ptr[es] == '+')) eneg = sp.ptr[es++] == '-';
    if (es == end) return false;
    for (size_t k = es; k < end; k++) {
      if (sp.ptr[k] < '0' || sp.ptr[k] > '9') return false;
      exp = exp * 10 + (sp.ptr[k] - '0');
      if (exp > (int64_t)INT32_MAX + 1) return false;
    }
    if (exp > INT32_MAX && !(eneg && exp == (int64_t)INT32_MAX + 1)) return false;
    if (eneg) exp = -exp;
  }
  if (lz == cnt) {
    *out = (MsDecimal){0, 0, 0};
    return true;
  }
  const size_t frac = dot == sp.len ? 0 : me - dot - 1, width = cnt - lz - tz;
  const int64_t q = exp - (int64_t)frac + (int64_t)tz;
  if (width > 34 || q < -6176 || q + (int64_t)width - 1 > 6144) return false;
  MsU128 val = 0;
  size_t seen = 0;
  for (size_t k = ms; k < me; k++)
    if (sp.ptr[k] >= '0' && sp.ptr[k] <= '9') {
      if (seen >= lz && seen < cnt - tz) val = val * 10 + (MsU128)(sp.ptr[k] - '0');
      seen++;
    }
  const MsU128 b = neg ? (MsU128)0 - val : val;
  *out = (MsDecimal){(uint64_t)b, (int64_t)(uint64_t)(b >> 64), q};
  return true;
}
