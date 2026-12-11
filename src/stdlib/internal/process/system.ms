// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CChar,
	CInt,
	CMemory,
	CSize,
	CUInt,
	ConstPtr,
	Ptr,
	c_memory,
	const_pointer_to,
	pointer_to from "@std/c.ms",
	IpFamily from "@std/net/ip.ms",
	CpuInfo,
	MemoryUsage,
	NetworkInterface,
	RuntimeCounts,
	SystemInfo from "@std/os/system.ms",
	Duration from "@std/time.ms",

	clamp_int, process_nanos from "@std/internal/time/clock.ms",
)

// The host's memory, uptime, load, and parallelism numbers in one flat record;
// `metrics` shapes it into `SystemMetrics`.
export type MetricsSnapshot {
	total_memory, free_memory, available_memory UInt
	uptime_nanos Int
	load_1, load_5, load_15 Float
	available_parallelism UInt
}

extern fn msstd_sys_platform_bits() Int

extern fn uv_cpu_info(infos Ptr[Ptr[UvCpu]?], count Ptr[CInt]) CInt

extern fn uv_free_cpu_info(infos Ptr[UvCpu], count CInt) Void

extern fn uv_os_uname(buf Ptr[UInt8]) CInt

// The six bytes of a hardware address.
extern type UvMac {
	b0, b1, b2, b3, b4, b5 UInt8
}

// The 28 bytes of a `sockaddr_in6`, the largest member of libuv's address union.
extern type UvSockAddr {
	w0, w1, w2, w3, w4, w5, w6 UInt32
}

// libuv's `uv_interface_address_t`; each address union is the 28 bytes of a
// `sockaddr_in6`.
extern type UvIface {
	name ConstPtr[CChar]?
	phys_addr UvMac
	is_internal CInt
	address, netmask UvSockAddr
}

extern fn uv_interface_addresses(items Ptr[Ptr[UvIface]?], count Ptr[CInt]) CInt

extern fn uv_free_interface_addresses(items Ptr[UvIface], count CInt) Void

extern fn uv_ip_name(sa ConstPtr[UvSockAddr], dst Ptr[UInt8], size CSize) CInt

extern fn if_nametoindex(name ConstPtr[CChar]) CUInt

extern fn uv_err_name(err CInt) ConstPtr[CChar]

extern fn uv_uptime(uptime Ptr[Float]) CInt

extern fn uv_loadavg(avg Ptr[Float]) Void

extern fn uv_get_free_memory() UInt64

extern fn uv_get_total_memory() UInt64

extern fn uv_get_constrained_memory() UInt64

extern fn uv_get_available_memory() UInt64

extern fn uv_available_parallelism() CUInt

extern fn uv_resident_set_memory(rss Ptr[CSize]) CInt

extern fn uv_os_gethostname(buf Ptr[UInt8], size Ptr[CSize]) CInt

extern fn uv_os_homedir(buf Ptr[UInt8], size Ptr[CSize]) CInt

extern fn ms_process_heap_stats(used, committed Ptr[UInt]) Void

extern fn ms_core_operations() UInt

extern fn ms_alloc_counts(allocs, bytes Ptr[UInt]) Void

export extern fn msstd_uv_fail(rc Int, op, name String) Void!

// The host's constant number `index` (1 when it has one, written through `value`).
extern fn ms_system_constant(index UInt, value Ptr[Int]) UInt8

// The host's signal and priority constants, named in the order the runtime lists them.
CONSTANT_NAMES := [
	"SIGHUP", "SIGINT", "SIGQUIT", "SIGABRT", "SIGKILL", "SIGUSR1", "SIGSEGV",
	"SIGUSR2", "SIGPIPE", "SIGALRM", "SIGTERM", "SIGCHLD", "SIGCONT", "SIGSTOP",
	"PRIORITY_LOW", "PRIORITY_HIGH"
]

// ms: allow_effect ffi
export fn system_constants() Map[String, Int] {
	var out = Map[String, Int]()
	var index UInt = 0

	for name in CONSTANT_NAMES {
		var value = 0
		if ms_system_constant(index, pointer_to(value)) != 0 {
			out.add(name.clone(), value)
		}
		index += 1
	}

	return out
}

// The account row as the host reports it: ids are -1 where the host has none.
export type UserRow {
	username String
	uid, gid Int
	home, shell String
}

export extern fn msstd_system_user_info() UserRow!

// libuv's `uv_cpu_info_t`: the model text, the speed in MHz, and the times in ms.
extern type UvCpuTimes {
	user, nice, sys, idle, irq UInt64
}

extern type UvCpu {
	model ConstPtr[CChar]?
	speed CInt
	times UvCpuTimes
}

// The host's logical CPUs, one `CpuInfo` each.
export fn msstd_system_cpus() List[CpuInfo]! {
	var infos Ptr[UvCpu]? = null
	var count CInt = 0
	rc := uv_cpu_info(pointer_to(infos), pointer_to(count))
	if rc < 0 { msstd_uv_fail(rc.to_int(), "cpus", "")? }

	found := infos
	if found == null { return ok([]) }

	rows := found.as_const().copy(count.to_int().to_uint64() or 0)
	uv_free_cpu_info(found, count)

	var out = List[CpuInfo]()

	for row in rows {
		model := row.model
		if model == null { return error(Error("unsupported", kind: "ENOTSUP")) }

		out.append(CpuInfo(
			model: model.decode_utf8() or "",
			speed_mhz: row.speed.to_int().to_uint64() or 0, user: row.times.user,
			nice: row.times.nice, system: row.times.sys, idle: row.times.idle,
			irq: row.times.irq
		))
	}

	return ok(out)
}

export fn msstd_uv_is_err(rc CInt, name &String) Bool {
	return (uv_err_name(rc).decode_utf8() or "") == name
}

export fn decode_utf8_or_enotsup(raw &Bytes) String! {
	text := raw.decode_utf8()
	if text != null { return ok(text) }

	return error(Error("unsupported", kind: "ENOTSUP"))
}

// Fills `buf` with the home directory or the host name, `sz` holding its capacity in
// and the length out; returns libuv's status.
fn fill_uv_text(homedir Bool, buf &CMemory[UInt8], var sz &CSize) CInt {
	if homedir { return uv_os_homedir(buf.pointer(), pointer_to(sz)) }
	return uv_os_gethostname(buf.pointer(), pointer_to(sz))
}

fn query_uv_text(homedir Bool) String! {
	var sz CSize = 1024
	var buf = c_memory[UInt8](1024)?
	var rc = fill_uv_text(homedir, buf, sz)

	if rc < 0 and msstd_uv_is_err(rc, "ENOBUFS") {
		need := sz
		buf = c_memory[UInt8](need)?
		sz = need
		rc = fill_uv_text(homedir, buf, sz)
	}

	if rc < 0 { msstd_uv_fail(rc.to_int(), "sys", "")? }
	return decode_utf8_or_enotsup(until_nul(buf.to_bytes())?)
}

fn until_nul(raw &Bytes) Bytes! {
	end := raw.index_of_byte(0) or raw.length()
	return raw.slice(0, end)
}

export fn msstd_system_metrics() MetricsSnapshot! {
	var up = 0.0
	rc := uv_uptime(pointer_to(up))
	if rc < 0 { msstd_uv_fail(rc.to_int(), "uptime", "")? }

	loads := c_memory[Float](3)?
	uv_loadavg(loads.pointer())

	fm := uv_get_free_memory()
	return ok(MetricsSnapshot(
		total_memory: uv_get_total_memory(), free_memory: fm, available_memory: fm,
		uptime_nanos: (up * 1000000000.0).truncate_to_int() or 0, load_1: loads[0],
		load_5: loads[1], load_15: loads[2],
		available_parallelism: uv_available_parallelism().to_uint64()
	))
}

// The text of one address of a `uv_interface_address_t`, or null where libuv cannot
// name it.
fn ip_text(sa &UvSockAddr) String? {
	buf := c_memory[UInt8](64).get()
	if uv_ip_name(const_pointer_to(sa), buf.pointer(), 64) != 0 { return null }

	field := buf.to_bytes().slice(0, 64)
	if field.is_error() { return null }

	return until_nul(field.get()).get_or(Bytes()).decode_utf8()
}

// "aa:bb:cc:dd:ee:ff", or "" for an all-zero address.
fn mac_text(mac &UvMac) String {
	var bytes List[UInt8] = [mac.b0, mac.b1, mac.b2, mac.b3, mac.b4, mac.b5]
	if bytes.all(fn(b UInt8) Bool => b == 0) { return "" }

	return bytes.map(fn(b UInt8) String => b.to_hex().pad_start(2, "0")).join(":")
}

// One `NetworkInterface` from libuv's row `index` (1-based, the scope id when the host
// has no interface index), or null where libuv cannot name the interface or an address.
fn interface_row(row &UvIface, index UInt) NetworkInterface? {
	name_ptr := row.name
	if name_ptr == null { return null }

	name := name_ptr.decode_utf8()
	address := ip_text(row.address)
	netmask := ip_text(row.netmask)
	if name == null or address == null or netmask == null { return null }

	scope := if_nametoindex(name_ptr).to_uint64()
	v6 := address.contains(":")
	return NetworkInterface(
		name: name,
		address: address,
		netmask: netmask,
		family: if v6 { IpFamily.IPv6 } else { IpFamily.IPv4 },
		mac: mac_text(row.phys_addr),
		internal: row.is_internal != 0,
		scope_id: if scope != 0 {
			scope
		} else {
			index
		}
	)
}

// The interface addresses in the host's order, one `NetworkInterface` per address.
fn interface_rows() List[NetworkInterface]! {
	var items Ptr[UvIface]? = null
	var count CInt = 0
	rc := uv_interface_addresses(pointer_to(items), pointer_to(count))
	if rc < 0 { msstd_uv_fail(rc.to_int(), "interfaces", "")? }

	found := items
	if found == null { return ok([]) }

	rows := found.as_const().copy(count.to_int().to_uint64() or 0)
	uv_free_interface_addresses(found, count)

	var out = List[NetworkInterface]()
	var index UInt = 0

	for row in rows {
		index += 1

		item := interface_row(row, index)
		if item == null { return error(Error("unsupported", kind: "ENOTSUP")) }

		out.append(item)
	}

	return ok(out)
}

export fn msstd_system_network_interfaces() List[NetworkInterface]! {
	var items = interface_rows()?
	var i UInt = 1

	while i < items.length() {
		var j = i

		while j > 0 and items[j - 1].scope_id > items[j].scope_id {
			items.swap(j - 1, j)
			j -= 1
		}

		i += 1
	}

	return ok(items)
}

// The number of logical processors libuv lists, or 1 when it cannot list them.
fn cpu_count() UInt {
	var infos Ptr[UvCpu]? = null
	var count CInt = 0
	if uv_cpu_info(pointer_to(infos), pointer_to(count)) < 0 { return 1 }

	found := infos
	if found != null { uv_free_cpu_info(found, count) }
	return if count > 0 { count.to_int().to_uint64() or 1 } else { 1 }
}

// One text field of `uv_utsname_t`, four 256-byte NUL-terminated fields in the order
// sysname, release, version, machine: `kind` 1 to 4.
fn uname_field(kind Int) String! {
	buf := c_memory[UInt8](1024)?
	rc := uv_os_uname(buf.pointer())
	if rc < 0 { msstd_uv_fail(rc.to_int(), "uname", "")? }

	start := ((kind - 1) * 256).to_uint64() or 0
	field := until_nul(buf.to_bytes().slice(start, start + 256)?)?
	return ok(decode_utf8_or_enotsup(field)?.trim_end().clone())
}

export fn msstd_system_os() Int {
	return msstd_sys_platform_bits() & 3
}

export fn msstd_system_endianness() String {
	if (msstd_sys_platform_bits() & 8) != 0 { return "BE" }
	return "LE"
}

export fn msstd_system_end_of_line() String {
	if msstd_system_os() == 2 { return "\r\n" }
	return "\n"
}

export fn msstd_system_dev_null() String {
	if msstd_system_os() == 2 { return "\\\\.\\nul" }
	return "/dev/null"
}

fn os_name_of(code Int) String {
	if code == 2 { return "windows" }
	if code == 1 { return "darwin" }

	return "linux"
}

export fn msstd_system_info() SystemInfo {
	bits := msstd_sys_platform_bits()
	arch := if (bits & 4) != 0 { "arm64".clone() } else { "amd64".clone() }
	return SystemInfo(
		os: os_name_of(bits & 3), architecture: arch, cpu_count: cpu_count()
	)
}

export fn msstd_system_hostname() String! {
	return query_uv_text(false)
}

export fn msstd_system_home_directory() String! {
	return query_uv_text(true)
}

export fn msstd_system_os_release() String! {
	return uname_field(2)
}

export fn msstd_system_os_version() String! {
	return uname_field(3)
}

export fn msstd_system_machine() String! {
	return uname_field(4)
}

export fn msstd_process_available_memory() UInt! {
	return ok(uv_get_available_memory())
}

export fn msstd_process_constrained_memory() UInt! {
	return ok(uv_get_constrained_memory())
}

export fn msstd_process_elapsed() Duration! {
	return ok(Duration(nanos: clamp_int(process_nanos())))
}

export fn msstd_process_memory_usage() MemoryUsage! {
	var resident CSize = 0
	code := uv_resident_set_memory(pointer_to(resident))
	if code != 0 { msstd_uv_fail(code.to_int(), "resident memory", "")? }

	var used UInt = 0
	var committed UInt = 0
	ms_process_heap_stats(pointer_to(used), pointer_to(committed))

	total := resident
	ext := if total > committed { total - committed } else { 0 }
	return ok(MemoryUsage(
		heap_used: used, heap_total: committed, heap_system: committed, external: ext,
		resident: total
	))
}

export fn msstd_process_runtime_counts() RuntimeCounts! {
	var allocs UInt = 0
	var bytes UInt = 0
	ms_alloc_counts(pointer_to(allocs), pointer_to(bytes))
	return ok(RuntimeCounts(
		allocations: allocs, allocated_bytes: bytes, list_copies: 0, list_copy_bytes: 0,
		string_clones: 0, string_clone_bytes: 0, operations: ms_core_operations()
	))
}
