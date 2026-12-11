// ms: allow_effect ffi

import (
	Ptr, pointer_to from "@std/c.ms",
	IpFamily from "@std/net/ip.ms",
	CpuInfo,
	MemoryUsage,
	NetworkInterface,
	RuntimeCounts,
	SystemInfo from "@std/os/system.ms",
	Duration from "@std/time.ms",

	MsCpuRow, MsHostMetrics, MsIfRow, MsUserRow from "@std/internal/abi.ms",
	clamp_int, process_nanos from "@std/internal/time/clock.ms",
)

extern fn msstd_sys_platform_bits() Int

extern fn msstd_system_network_interfaces_raw() List[MsIfRow]!

extern fn ms_host_hostname() String!

extern fn ms_host_home_dir() String!

extern fn ms_host_uname(kind Int) String!

extern fn ms_host_metrics() MsHostMetrics!

extern fn ms_host_available_memory() UInt

extern fn ms_host_constrained_memory() UInt

extern fn ms_host_resident_memory() UInt!

extern fn ms_host_cpu_count() UInt

// Whether the host error number `rc` has the name `name` (`ENOENT`).
export extern fn ms_host_error_is(rc Int, name String) Bool

extern fn ms_process_heap_stats(used, committed Ptr[UInt]) Void

extern fn ms_core_operations() UInt

extern fn ms_alloc_counts(allocs, bytes Ptr[UInt]) Void

export extern fn ms_host_fail(rc Int, op, name String) Void!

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

export extern fn msstd_system_user_info() MsUserRow!

extern fn ms_system_cpu_rows() List[MsCpuRow]!

export fn msstd_system_metrics() MsHostMetrics! {
	return ms_host_metrics()
}

export fn msstd_system_cpus() List[CpuInfo]! {
	rows := ms_system_cpu_rows()?
	out := rows.map(
		row => CpuInfo(
			model: row.model.clone(), speed_mhz: row.speed_mhz.to_uint64() or 0,
			user: row.user.to_uint64() or 0, nice: row.nice.to_uint64() or 0,
			system: row.system.to_uint64() or 0, idle: row.idle.to_uint64() or 0,
			irq: row.irq.to_uint64() or 0
		)
	)
	return ok(out)
}

// The interface addresses ordered by scope id, so an address with a scope follows the
// unscoped ones.
export fn msstd_system_network_interfaces() List[NetworkInterface]! {
	rows := msstd_system_network_interfaces_raw()?
	var out = List[NetworkInterface]()

	for row in rows {
		family := if row.family == 1 { IpFamily.IPv6 } else { IpFamily.IPv4 }
		out.append(NetworkInterface(
			name: row.name.clone(), address: row.address.clone(),
			netmask: row.netmask.clone(), family: family, mac: row.mac.clone(),
			internal: row.internal, scope_id: row.scope_id.to_uint64() or 0
		))
	}

	var i UInt = 1

	while i < out.length() {
		var j = i

		while j > 0 and out[j - 1].scope_id > out[j].scope_id {
			out.swap(j - 1, j)
			j -= 1
		}

		i += 1
	}

	return ok(out)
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
		os: os_name_of(bits & 3), architecture: arch, cpu_count: ms_host_cpu_count()
	)
}

export fn msstd_system_hostname() String! {
	return ms_host_hostname()
}

export fn msstd_system_home_directory() String! {
	return ms_host_home_dir()
}

export fn msstd_system_os_release() String! {
	return ms_host_uname(2)
}

export fn msstd_system_os_version() String! {
	return ms_host_uname(3)
}

export fn msstd_system_machine() String! {
	return ms_host_uname(4)
}

export fn msstd_process_available_memory() UInt! {
	return ok(ms_host_available_memory())
}

export fn msstd_process_constrained_memory() UInt! {
	return ok(ms_host_constrained_memory())
}

export fn msstd_process_elapsed() Duration! {
	return ok(Duration(nanos: clamp_int(process_nanos())))
}

export fn msstd_process_memory_usage() MemoryUsage! {
	resident := ms_host_resident_memory()?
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
