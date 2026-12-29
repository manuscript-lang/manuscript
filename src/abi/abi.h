/* Generated from src/abi/abi.def by `ms run tools/abi-gen.ms`. Do not edit by hand. */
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
                   sizeof(MsMap) == 48,
               "MsMap layout");

typedef struct MsFsEvent {
  MsBytes path;
  int64_t kind;
} MsFsEvent;
_Static_assert(sizeof(MsFsEvent) == 32, "MsFsEvent size");
_Static_assert(offsetof(MsFsEvent, path) == 0, "MsFsEvent layout");
_Static_assert(offsetof(MsFsEvent, kind) == 24, "MsFsEvent layout");

typedef struct MsHostMetrics {
  uint64_t total_memory;
  uint64_t free_memory;
  uint64_t available_memory;
  int64_t uptime_nanos;
  double load_1;
  double load_5;
  double load_15;
  uint64_t available_parallelism;
} MsHostMetrics;
_Static_assert(sizeof(MsHostMetrics) == 64, "MsHostMetrics size");
_Static_assert(offsetof(MsHostMetrics, total_memory) == 0, "MsHostMetrics layout");
_Static_assert(offsetof(MsHostMetrics, free_memory) == 8, "MsHostMetrics layout");
_Static_assert(offsetof(MsHostMetrics, available_memory) == 16, "MsHostMetrics layout");
_Static_assert(offsetof(MsHostMetrics, uptime_nanos) == 24, "MsHostMetrics layout");
_Static_assert(offsetof(MsHostMetrics, load_1) == 32, "MsHostMetrics layout");
_Static_assert(offsetof(MsHostMetrics, load_5) == 40, "MsHostMetrics layout");
_Static_assert(offsetof(MsHostMetrics, load_15) == 48, "MsHostMetrics layout");
_Static_assert(offsetof(MsHostMetrics, available_parallelism) == 56, "MsHostMetrics layout");

typedef struct MsIfRow {
  MsString name;
  MsString address;
  MsString netmask;
  int64_t family;
  MsString mac;
  uint8_t internal;
  int64_t scope_id;
} MsIfRow;
_Static_assert(sizeof(MsIfRow) == 88, "MsIfRow size");
_Static_assert(offsetof(MsIfRow, name) == 0, "MsIfRow layout");
_Static_assert(offsetof(MsIfRow, address) == 16, "MsIfRow layout");
_Static_assert(offsetof(MsIfRow, netmask) == 32, "MsIfRow layout");
_Static_assert(offsetof(MsIfRow, family) == 48, "MsIfRow layout");
_Static_assert(offsetof(MsIfRow, mac) == 56, "MsIfRow layout");
_Static_assert(offsetof(MsIfRow, internal) == 72, "MsIfRow layout");
_Static_assert(offsetof(MsIfRow, scope_id) == 80, "MsIfRow layout");

typedef struct MsFsDirEntry {
  MsBytes name;
  int64_t kind;
} MsFsDirEntry;
_Static_assert(sizeof(MsFsDirEntry) == 32, "MsFsDirEntry size");
_Static_assert(offsetof(MsFsDirEntry, name) == 0, "MsFsDirEntry layout");
_Static_assert(offsetof(MsFsDirEntry, kind) == 24, "MsFsDirEntry layout");

typedef struct MsUserRow {
  MsString username;
  int64_t uid;
  int64_t gid;
  MsString home;
  MsString shell;
} MsUserRow;
_Static_assert(sizeof(MsUserRow) == 64, "MsUserRow size");
_Static_assert(offsetof(MsUserRow, username) == 0, "MsUserRow layout");
_Static_assert(offsetof(MsUserRow, uid) == 16, "MsUserRow layout");
_Static_assert(offsetof(MsUserRow, gid) == 24, "MsUserRow layout");
_Static_assert(offsetof(MsUserRow, home) == 32, "MsUserRow layout");
_Static_assert(offsetof(MsUserRow, shell) == 48, "MsUserRow layout");

typedef struct MsFsStatRaw {
  int64_t size;
  int64_t mode;
  int64_t block_size;
  int64_t blocks;
  int64_t rdev;
  int64_t device;
  int64_t inode;
  int64_t links;
  int64_t uid;
  int64_t gid;
  int64_t m_sec;
  int64_t m_ns;
  int64_t a_sec;
  int64_t a_ns;
  int64_t c_sec;
  int64_t c_ns;
  int64_t b_sec;
  int64_t b_ns;
  int64_t created_present;
} MsFsStatRaw;
_Static_assert(sizeof(MsFsStatRaw) == 152, "MsFsStatRaw size");
_Static_assert(offsetof(MsFsStatRaw, size) == 0, "MsFsStatRaw layout");
_Static_assert(offsetof(MsFsStatRaw, mode) == 8, "MsFsStatRaw layout");
_Static_assert(offsetof(MsFsStatRaw, block_size) == 16, "MsFsStatRaw layout");
_Static_assert(offsetof(MsFsStatRaw, blocks) == 24, "MsFsStatRaw layout");
_Static_assert(offsetof(MsFsStatRaw, rdev) == 32, "MsFsStatRaw layout");
_Static_assert(offsetof(MsFsStatRaw, device) == 40, "MsFsStatRaw layout");
_Static_assert(offsetof(MsFsStatRaw, inode) == 48, "MsFsStatRaw layout");
_Static_assert(offsetof(MsFsStatRaw, links) == 56, "MsFsStatRaw layout");
_Static_assert(offsetof(MsFsStatRaw, uid) == 64, "MsFsStatRaw layout");
_Static_assert(offsetof(MsFsStatRaw, gid) == 72, "MsFsStatRaw layout");
_Static_assert(offsetof(MsFsStatRaw, m_sec) == 80, "MsFsStatRaw layout");
_Static_assert(offsetof(MsFsStatRaw, m_ns) == 88, "MsFsStatRaw layout");
_Static_assert(offsetof(MsFsStatRaw, a_sec) == 96, "MsFsStatRaw layout");
_Static_assert(offsetof(MsFsStatRaw, a_ns) == 104, "MsFsStatRaw layout");
_Static_assert(offsetof(MsFsStatRaw, c_sec) == 112, "MsFsStatRaw layout");
_Static_assert(offsetof(MsFsStatRaw, c_ns) == 120, "MsFsStatRaw layout");
_Static_assert(offsetof(MsFsStatRaw, b_sec) == 128, "MsFsStatRaw layout");
_Static_assert(offsetof(MsFsStatRaw, b_ns) == 136, "MsFsStatRaw layout");
_Static_assert(offsetof(MsFsStatRaw, created_present) == 144, "MsFsStatRaw layout");

typedef struct MsRegexFailure {
  int64_t code;
  int64_t offset;
  MsString message;
} MsRegexFailure;
_Static_assert(sizeof(MsRegexFailure) == 32, "MsRegexFailure size");
_Static_assert(offsetof(MsRegexFailure, code) == 0, "MsRegexFailure layout");
_Static_assert(offsetof(MsRegexFailure, offset) == 8, "MsRegexFailure layout");
_Static_assert(offsetof(MsRegexFailure, message) == 16, "MsRegexFailure layout");

typedef struct MsH2Event {
  int64_t kind;
  int64_t stream_id;
  int64_t end_stream;
  int64_t oversized;
  int64_t error_code;
} MsH2Event;
_Static_assert(sizeof(MsH2Event) == 40, "MsH2Event size");
_Static_assert(offsetof(MsH2Event, kind) == 0, "MsH2Event layout");
_Static_assert(offsetof(MsH2Event, stream_id) == 8, "MsH2Event layout");
_Static_assert(offsetof(MsH2Event, end_stream) == 16, "MsH2Event layout");
_Static_assert(offsetof(MsH2Event, oversized) == 24, "MsH2Event layout");
_Static_assert(offsetof(MsH2Event, error_code) == 32, "MsH2Event layout");

typedef struct MsH2Field {
  MsBytes name;
  MsBytes value;
} MsH2Field;
_Static_assert(sizeof(MsH2Field) == 48, "MsH2Field size");
_Static_assert(offsetof(MsH2Field, name) == 0, "MsH2Field layout");
_Static_assert(offsetof(MsH2Field, value) == 24, "MsH2Field layout");

typedef struct MsTlsInfo {
  int64_t version;
  int64_t cipher_suite;
  MsString alpn;
  MsList certs;
  int64_t verified;
} MsTlsInfo;
_Static_assert(sizeof(MsTlsInfo) == 64, "MsTlsInfo size");
_Static_assert(offsetof(MsTlsInfo, version) == 0, "MsTlsInfo layout");
_Static_assert(offsetof(MsTlsInfo, cipher_suite) == 8, "MsTlsInfo layout");
_Static_assert(offsetof(MsTlsInfo, alpn) == 16, "MsTlsInfo layout");
_Static_assert(offsetof(MsTlsInfo, certs) == 32, "MsTlsInfo layout");
_Static_assert(offsetof(MsTlsInfo, verified) == 56, "MsTlsInfo layout");

typedef struct MsDnEntry {
  MsString oid;
  MsBytes value;
} MsDnEntry;
_Static_assert(sizeof(MsDnEntry) == 40, "MsDnEntry size");
_Static_assert(offsetof(MsDnEntry, oid) == 0, "MsDnEntry layout");
_Static_assert(offsetof(MsDnEntry, value) == 16, "MsDnEntry layout");

typedef struct MsCertInfo {
  MsList subject;
  MsList issuer;
  MsList dns_names;
  int64_t not_before;
  int64_t not_after;
} MsCertInfo;
_Static_assert(sizeof(MsCertInfo) == 88, "MsCertInfo size");
_Static_assert(offsetof(MsCertInfo, subject) == 0, "MsCertInfo layout");
_Static_assert(offsetof(MsCertInfo, issuer) == 24, "MsCertInfo layout");
_Static_assert(offsetof(MsCertInfo, dns_names) == 48, "MsCertInfo layout");
_Static_assert(offsetof(MsCertInfo, not_before) == 72, "MsCertInfo layout");
_Static_assert(offsetof(MsCertInfo, not_after) == 80, "MsCertInfo layout");

typedef struct MsSqliteCheckpoint {
  int64_t log_frames;
  int64_t checkpointed_frames;
  int64_t busy;
} MsSqliteCheckpoint;
_Static_assert(sizeof(MsSqliteCheckpoint) == 24, "MsSqliteCheckpoint size");
_Static_assert(offsetof(MsSqliteCheckpoint, log_frames) == 0, "MsSqliteCheckpoint layout");
_Static_assert(offsetof(MsSqliteCheckpoint, checkpointed_frames) == 8, "MsSqliteCheckpoint layout");
_Static_assert(offsetof(MsSqliteCheckpoint, busy) == 16, "MsSqliteCheckpoint layout");

typedef enum MsZlibFormat {
  MS_ZLIB_GZIP = 0,
  MS_ZLIB_ZLIB = 1,
  MS_ZLIB_DEFLATE = 2,
  MS_ZLIB_DEFLATE_WS = 3
} MsZlibFormat;

typedef enum MsZlibFlush { MS_ZLIB_PUSH = 0, MS_ZLIB_SYNC = 1, MS_ZLIB_FINISH = 2 } MsZlibFlush;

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

typedef enum MsPkScheme { MS_PK_ECDSA = 0, MS_PK_RSA_PKCS1 = 1, MS_PK_RSA_PSS = 2 } MsPkScheme;

typedef enum MsCurve { MS_CURVE_P256 = 0, MS_CURVE_P384 = 1, MS_CURVE_P521 = 2, MS_CURVE_X25519 = 3 } MsCurve;

typedef enum MsAesMode { MS_AES_GCM = 0, MS_AES_CTR = 1, MS_AES_CBC = 2 } MsAesMode;

typedef enum MsSqliteOpen {
  MS_SQLITE_OPEN_READONLY = 0,
  MS_SQLITE_OPEN_READWRITE = 1,
  MS_SQLITE_OPEN_READWRITE_CREATE = 2
} MsSqliteOpen;

typedef enum MsSqliteType {
  MS_SQLITE_TYPE_NULL = 0,
  MS_SQLITE_TYPE_INTEGER = 1,
  MS_SQLITE_TYPE_FLOAT = 2,
  MS_SQLITE_TYPE_TEXT = 3,
  MS_SQLITE_TYPE_BLOB = 4
} MsSqliteType;

typedef enum MsSqliteCheckpointMode {
  MS_SQLITE_CKPT_PASSIVE = 0,
  MS_SQLITE_CKPT_FULL = 1,
  MS_SQLITE_CKPT_RESTART = 2,
  MS_SQLITE_CKPT_TRUNCATE = 3
} MsSqliteCheckpointMode;

typedef enum MsSqliteLimit {
  MS_SQLITE_LIMIT_LENGTH = 0,
  MS_SQLITE_LIMIT_SQL_LENGTH = 1,
  MS_SQLITE_LIMIT_COLUMN = 2,
  MS_SQLITE_LIMIT_EXPR_DEPTH = 3,
  MS_SQLITE_LIMIT_COMPOUND_SELECT = 4,
  MS_SQLITE_LIMIT_VDBE_OP = 5,
  MS_SQLITE_LIMIT_FUNCTION_ARG = 6,
  MS_SQLITE_LIMIT_ATTACHED = 7,
  MS_SQLITE_LIMIT_LIKE_PATTERN_LENGTH = 8,
  MS_SQLITE_LIMIT_VARIABLE_NUMBER = 9,
  MS_SQLITE_LIMIT_TRIGGER_DEPTH = 10,
  MS_SQLITE_LIMIT_WORKER_THREADS = 11,
  MS_SQLITE_LIMIT_CTES = 12
} MsSqliteLimit;

typedef struct H2Session H2Session;

#endif
