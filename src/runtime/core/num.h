/* runtime/core/num.h: the number natives (num.c): conversions, parsing, to_string, and precision formatting. */
#ifndef MS_RUNTIME_CORE_NUM_H
#define MS_RUNTIME_CORE_NUM_H

#include "base/string.h"

uint8_t msrt_float_to_float32(double v, float *out);
void msrt_float_to_precision(double v, int64_t digits, MsString *out);
void msrt_float_to_exponential(double v, int64_t digits, MsString *out);
void msrt_float_to_fixed(double v, int64_t digits, MsString *out);
uint8_t msrt_numbers_parse_int(const MsString *text, int64_t radix, int64_t *out);
uint8_t msrt_numbers_parse_float(const MsString *text, double *out);
uint8_t msrt_string_parse_int(const MsString *s, int64_t *out);
uint8_t msrt_string_parse_float(const MsString *s, double *out);
void msrt_int_to_string(int64_t v, MsString *out);
void msrt_uint_to_string(int64_t v, MsString *out);
uint8_t msrt_int_to_string_radix(int64_t v, int64_t radix, MsString *out);
uint8_t msrt_uint_to_string_radix(int64_t v, int64_t radix, MsString *out);
void msrt_float_to_string(double v, MsString *out);
void msrt_float32_to_string(double v, MsString *out);
void msrt_bool_to_string(uint8_t v, MsString *out);

#endif
