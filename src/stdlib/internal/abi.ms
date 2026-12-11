// Every type that crosses the native boundary as a value, in Manuscript. src/abi/abi.h
// defines the same types in C, field for field and in the same order, and its
// `_Static_assert`s pin each offset. A change here is a change there. Two boundary
// types are the public records themselves and stay beside them: `CpuInfo` and
// `NetworkInterface` in
// `@std/os/system.ms` (C: `MsCpuRow`, `MsIfRow`).

import Bytes from "@std/bytes.ms"

// A buffer a native hands over (C: `MsBuf`): `ptr` is the address of `cap` bytes of
// runtime memory with `len` in use.
// `msrt_bytes_adopt` takes it as `Bytes` without a copy.
export type RawBuf {
	ptr, len, cap UInt
}

// One file watch event as C hands it over (C: `MsFsEvent`): the path bytes and the kind
// (0 change, 1 rename, 2 rescan).
export type RawWatchEvent {
	path_ptr, path_len, path_cap UInt
	kind Int
}

// A directory entry's name and kind (C: `MsFsDirEntry`).
export type NativeDirEntry {
	name Bytes
	kind Int
}

// The fields of a file's status as the host reports them (C: `MsFsStatRaw`).
export type NativeStat {
	size, mode, block_size, blocks, rdev, device, inode, links, uid, gid UInt
	m_sec, m_ns, a_sec, a_ns, c_sec, c_ns, b_sec, b_ns, created_present Int
}

// The host's memory, uptime, load, and parallelism numbers in one flat record (C:
// `MsHostMetrics`); `metrics` shapes it into `SystemMetrics`.
export type HostMetrics {
	total_memory, free_memory, available_memory UInt
	uptime_nanos Int
	load_1, load_5, load_15 Float
	available_parallelism UInt
}
