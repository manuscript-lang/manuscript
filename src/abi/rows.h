/* abi/rows.h: the row structs a native fills in a list it hands to Manuscript. Each mirrors a Manuscript record of the
 * same field order (`CpuInfo`, `NetworkInterface`, `NativeDirEntry`); the asserts pin every field's offset, so a
 * reordered or retyped field is a build error on this side. */
#ifndef MS_ABI_ROWS_H
#define MS_ABI_ROWS_H

#include <stddef.h>
#include <stdint.h>
#include "base/bytes.h"
#include "base/string.h"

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
