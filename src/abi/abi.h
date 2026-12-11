/* abi/abi.h: every type that crosses the native boundary as a value, defined here in C and in src/stdlib/internal/abi.ms in
 * Manuscript, field for field and in the same order. The `_Static_assert`s pin each field's offset, so a reordered or retyped
 * field is a build error on this side; the Manuscript side is the record of the same name listed in the comment on each type.
 * A dependency's struct never appears in either file: the shim copies what it needs into these (owner, 2026-12-10). */
#ifndef MS_ABI_ABI_H
#define MS_ABI_ABI_H

#include <stddef.h>
#include <stdint.h>
#include "base/bytes.h"
#include "base/string.h"

/* abi.ms `RawBuf`: a buffer a native hands to Manuscript. The memory comes from ms_alloc, so Manuscript adopts it as the
 * storage of a `Bytes` (`msrt_bytes_adopt`) without a copy; the native keeps no claim on it afterwards. */
typedef struct MsBuf {
  uint8_t *ptr;
  uint64_t len, cap;
} MsBuf;
_Static_assert(sizeof(MsBuf) == 24, "RawBuf layout");

/* abi.ms `RawWatchEvent`: one file watch event, the path as a buffer Manuscript adopts and the kind (0 change, 1 rename,
 * 2 rescan). */
typedef struct MsFsEvent {
  uint8_t *path;
  uint64_t path_len, path_cap;
  int64_t kind;
} MsFsEvent;
_Static_assert(offsetof(MsFsEvent, kind) == 24 && sizeof(MsFsEvent) == 32, "RawWatchEvent layout");

/* abi.ms `HostMetrics`: the host's memory, uptime, load and parallelism numbers (ms_host_metrics). */
typedef struct MsHostMetrics {
  uint64_t total_memory, free_memory, available_memory;
  int64_t uptime_nanos;
  double load_1, load_5, load_15;
  uint64_t available_parallelism;
} MsHostMetrics;
_Static_assert(offsetof(MsHostMetrics, uptime_nanos) == 24 && offsetof(MsHostMetrics, load_1) == 32 &&
                   offsetof(MsHostMetrics, available_parallelism) == 56 && sizeof(MsHostMetrics) == 64,
               "HostMetrics layout");

typedef struct MsCpuRow {
  MsString model;
  int64_t speed_mhz, user, nice, system, idle, irq;
} MsCpuRow;
_Static_assert(offsetof(MsCpuRow, model) == 0 && offsetof(MsCpuRow, speed_mhz) == 16 &&
                   offsetof(MsCpuRow, user) == 24 && offsetof(MsCpuRow, nice) == 32 &&
                   offsetof(MsCpuRow, system) == 40 && offsetof(MsCpuRow, idle) == 48 &&
                   offsetof(MsCpuRow, irq) == 56 && sizeof(MsCpuRow) == 64,
               "CpuInfo layout");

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
               "NetworkInterface layout");

typedef struct MsFsDirEntry {
  MsBytes name;
  int64_t kind;
} MsFsDirEntry;
_Static_assert(offsetof(MsFsDirEntry, name) == 0 && offsetof(MsFsDirEntry, kind) == 24 && sizeof(MsFsDirEntry) == 32,
               "NativeDirEntry layout");

#endif
