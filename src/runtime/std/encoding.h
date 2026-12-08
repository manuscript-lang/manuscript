/* runtime/std/encoding.h: minimal standard Base64 encode/decode helpers used by shape_json_{read,write}.c. */
#ifndef MS_RUNTIME_STD_ENCODING_H
#define MS_RUNTIME_STD_ENCODING_H

#include "base/bytes.h"
#include "base/string.h"

bool ms_encoding_b64_decode_std(const MsString *text, MsBytes *out);
void ms_encoding_b64_encode_std(const MsBytes *data, MsString *out);

#endif
