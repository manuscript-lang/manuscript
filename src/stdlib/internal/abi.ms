import Bytes from "@std/bytes.ms"

export type MsString {
	low, tagged UInt
}

export type MsList {
	ptr, len, cap UInt
}

export type MsMap {
	slots, index, len, used, cap, mask, desc UInt
}

export type MsBuf {
	ptr, len, cap UInt
}

export type MsFsEvent {
	path_ptr, path_len, path_cap UInt
	kind Int
}

export type MsFsDirEntry {
	name Bytes
	kind Int
}

export type MsFsStatRaw {
	size, mode, block_size, blocks, rdev, device, inode, links, uid, gid UInt
	m_sec, m_ns, a_sec, a_ns, c_sec, c_ns, b_sec, b_ns, created_present Int
}

export type MsHostMetrics {
	total_memory, free_memory, available_memory UInt
	uptime_nanos Int
	load_1, load_5, load_15 Float
	available_parallelism UInt
}

export type MsCpuRow {
	model String
	speed_mhz, user, nice, system, idle, irq Int
}

export type MsIfRow {
	name, address, netmask String
	family Int
	mac String
	internal Bool
	scope_id Int
}

export type MsUserRow {
	username String
	uid, gid Int
	home, shell String
}

export type MsRegexFailure {
	code, offset Int
	message String
}

export type MsH2Event {
	kind, stream_id, end_stream, oversized, error_code Int
}

export type MsH2Field {
	name, value Bytes
}

export extern type H2Session

export extern type NativeUrl

export extern type RegexScratch
