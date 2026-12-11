#ifndef MS_ABI_ABI_H
#define MS_ABI_ABI_H

#include <stddef.h>
#include <stdint.h>
#include "base/bytes.h"
#include "base/desc.h"
#include "base/list.h"
#include "base/map.h"
#include "base/string.h"

_Static_assert(offsetof(MsString, tagged) == 8 && sizeof(MsString) == 16, "MsString layout");
_Static_assert(offsetof(MsList, len) == 8 && offsetof(MsList, cap) == 16 && sizeof(MsList) == 24, "MsList layout");
_Static_assert(sizeof(MsBytes) == sizeof(MsList), "MsBytes layout");
_Static_assert(offsetof(MsMap, slots) == 0 && offsetof(MsMap, index) == 8 && offsetof(MsMap, len) == 16 &&
                   offsetof(MsMap, used) == 24 && offsetof(MsMap, cap) == 32 && offsetof(MsMap, mask) == 40 &&
                   offsetof(MsMap, desc) == 48 && sizeof(MsMap) == 56,
               "MsMap layout");

typedef struct MsBuf {
  uint8_t *ptr;
  uint64_t len, cap;
} MsBuf;
_Static_assert(sizeof(MsBuf) == 24, "MsBuf layout");

typedef struct MsFsEvent {
  uint8_t *path;
  uint64_t path_len, path_cap;
  int64_t kind;
} MsFsEvent;
_Static_assert(offsetof(MsFsEvent, kind) == 24 && sizeof(MsFsEvent) == 32, "MsFsEvent layout");

typedef struct MsHostMetrics {
  uint64_t total_memory, free_memory, available_memory;
  int64_t uptime_nanos;
  double load_1, load_5, load_15;
  uint64_t available_parallelism;
} MsHostMetrics;
_Static_assert(offsetof(MsHostMetrics, uptime_nanos) == 24 && offsetof(MsHostMetrics, load_1) == 32 &&
                   offsetof(MsHostMetrics, available_parallelism) == 56 && sizeof(MsHostMetrics) == 64,
               "MsHostMetrics layout");

typedef struct MsCpuRow {
  MsString model;
  int64_t speed_mhz, user, nice, system, idle, irq;
} MsCpuRow;
_Static_assert(offsetof(MsCpuRow, model) == 0 && offsetof(MsCpuRow, speed_mhz) == 16 &&
                   offsetof(MsCpuRow, user) == 24 && offsetof(MsCpuRow, nice) == 32 &&
                   offsetof(MsCpuRow, system) == 40 && offsetof(MsCpuRow, idle) == 48 &&
                   offsetof(MsCpuRow, irq) == 56 && sizeof(MsCpuRow) == 64,
               "MsCpuRow layout");

typedef struct MsIfRow {
  MsString name, address, netmask;
  int64_t family;
  MsString mac;
  uint8_t internal;
  int64_t scope_id;
} MsIfRow;
_Static_assert(offsetof(MsIfRow, name) == 0 && offsetof(MsIfRow, address) == 16 && offsetof(MsIfRow, netmask) == 32 &&
                   offsetof(MsIfRow, family) == 48 && offsetof(MsIfRow, mac) == 56 &&
                   offsetof(MsIfRow, internal) == 72 && offsetof(MsIfRow, scope_id) == 80 && sizeof(MsIfRow) == 88,
               "MsIfRow layout");

typedef struct MsFsDirEntry {
  MsBytes name;
  int64_t kind;
} MsFsDirEntry;
_Static_assert(offsetof(MsFsDirEntry, name) == 0 && offsetof(MsFsDirEntry, kind) == 24 && sizeof(MsFsDirEntry) == 32,
               "MsFsDirEntry layout");

typedef struct MsUserRow {
  MsString username;
  int64_t uid, gid;
  MsString home, shell;
} MsUserRow;
_Static_assert(offsetof(MsUserRow, uid) == 16 && offsetof(MsUserRow, gid) == 24 && offsetof(MsUserRow, home) == 32 &&
                   offsetof(MsUserRow, shell) == 48 && sizeof(MsUserRow) == 64,
               "MsUserRow layout");

typedef struct MsFsStatRaw {
  int64_t size, mode, block_size, blocks, rdev, device, inode, links, uid, gid, m_sec, m_ns, a_sec, a_ns, c_sec, c_ns,
      b_sec, b_ns, created_present;
} MsFsStatRaw;
_Static_assert(sizeof(MsFsStatRaw) == 152, "MsFsStatRaw layout");

typedef struct MsRegexFailure {
  int64_t code, offset;
  MsString message;
} MsRegexFailure;
_Static_assert(offsetof(MsRegexFailure, offset) == 8 && offsetof(MsRegexFailure, message) == 16 &&
                   sizeof(MsRegexFailure) == 32,
               "MsRegexFailure layout");

/* The zlib shim (runtime/std/zlib.c). An encoder and a decoder are opaque handles: `extern type ZlibEncoder` and
 * `ZlibDecoder` in stdlib/internal/abi.ms, each an MsObj the shim allocates and drops. Formats and flush modes cross
 * as plain integers with these values, which abi.ms repeats as ZLIB_*. */
typedef MsObj MsNativeUrl;    /* `NativeUrl` in abi.ms: a parsed http(s) URL (runtime/std/url.c) */
typedef MsObj MsRegexScratch; /* `RegexScratch` in abi.ms: the match buffer of one regex (runtime/std/regex.c) */
typedef MsObj MsZlibEncoder;
typedef MsObj MsZlibDecoder;

typedef enum MsZlibFormat { MS_ZLIB_GZIP = 0, MS_ZLIB_ZLIB = 1, MS_ZLIB_DEFLATE = 2 } MsZlibFormat;

/* PUSH keeps the stream open, SYNC flushes to a byte boundary, FINISH ends the stream. */
typedef enum MsZlibFlush { MS_ZLIB_PUSH = 0, MS_ZLIB_SYNC = 1, MS_ZLIB_FINISH = 2 } MsZlibFlush;

typedef struct MsH2Event {
  int64_t kind, stream_id, end_stream, oversized, error_code;
} MsH2Event;
_Static_assert(offsetof(MsH2Event, stream_id) == 8 && offsetof(MsH2Event, end_stream) == 16 &&
                   offsetof(MsH2Event, oversized) == 24 && offsetof(MsH2Event, error_code) == 32 &&
                   sizeof(MsH2Event) == 40,
               "MsH2Event layout");

typedef struct MsH2Field {
  MsBytes name, value;
} MsH2Field;
_Static_assert(offsetof(MsH2Field, value) == 24 && sizeof(MsH2Field) == 48, "MsH2Field layout");

/* The crypto shim (runtime/std/crypto.c). A streaming hasher is an opaque handle (`CryptoHasher` in abi.ms). Hash
 * algorithms and AES modes cross as plain integers with these values, which abi.ms repeats as HASH_* and AES_*. */
typedef MsObj MsCryptoHasher;

typedef enum MsHashAlg {
  MS_HASH_MD5 = 0,
  MS_HASH_SHA1 = 1,
  MS_HASH_SHA224 = 2,
  MS_HASH_SHA256 = 3,
  MS_HASH_SHA384 = 4,
  MS_HASH_SHA512 = 5,
  MS_HASH_SHA3_256 = 6,
  MS_HASH_SHA3_384 = 7,
  MS_HASH_SHA3_512 = 8,
  MS_HASH_COUNT = 9
} MsHashAlg;

/* The public-key shim (runtime/std/crypto_pk.c): keys cross as DER Bytes, a signature scheme and a curve as integers
 * (abi.ms: PK_* and CURVE_*). */
typedef enum MsPkScheme { MS_PK_ECDSA = 0, MS_PK_RSA_PKCS1 = 1, MS_PK_RSA_PSS = 2 } MsPkScheme;

typedef enum MsCurve { MS_CURVE_P256 = 0, MS_CURVE_P384 = 1, MS_CURVE_P521 = 2, MS_CURVE_X25519 = 3 } MsCurve;

/* The TLS shim (runtime/std/tls.c). A context is a `Ptr[TlsCtx]` (abi.ms); the rows below are filled by the shim and
 * owned by the program afterwards. */
typedef struct MsTlsInfo {
  int64_t version, cipher_suite;
  MsString alpn;
  MsList certs; /* the peer's certificates, each an MsBytes of DER */
  int64_t verified;
} MsTlsInfo;
_Static_assert(offsetof(MsTlsInfo, alpn) == 16 && offsetof(MsTlsInfo, certs) == 32 &&
                   offsetof(MsTlsInfo, verified) == 56 && sizeof(MsTlsInfo) == 64,
               "MsTlsInfo layout");

typedef struct MsDnEntry {
  MsString oid; /* dotted text of the attribute type */
  MsBytes value; /* UTF-8 text of the value */
} MsDnEntry;
_Static_assert(offsetof(MsDnEntry, value) == 16 && sizeof(MsDnEntry) == 40, "MsDnEntry layout");

typedef struct MsCertInfo {
  MsList subject, issuer; /* MsDnEntry rows in the certificate's order */
  MsList dns_names; /* MsString */
  int64_t not_before, not_after; /* seconds since the epoch */
} MsCertInfo;
_Static_assert(offsetof(MsCertInfo, dns_names) == 48 && offsetof(MsCertInfo, not_before) == 72 &&
                   sizeof(MsCertInfo) == 88,
               "MsCertInfo layout");

typedef enum MsAesMode { MS_AES_GCM = 0, MS_AES_CTR = 1, MS_AES_CBC = 2 } MsAesMode;

#endif
