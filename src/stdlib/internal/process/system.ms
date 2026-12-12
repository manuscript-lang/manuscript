// ms: allow_effect ffi

import (
	pointer_to from "@std/c.ms",
	IpFamily from "@std/net/ip.ms",
	CpuInfo,
	MemoryUsage,
	NetworkInterface,
	RuntimeCounts,
	SystemInfo from "@std/os/system.ms",
	Duration from "@std/time.ms",

	ms_alloc_counts,
	ms_core_operations,
	ms_host_cpu_count,
	ms_host_metrics,
	ms_host_resident_memory,
	ms_host_uname,
	ms_process_heap_stats,
	ms_system_constant,
	ms_system_cpu_rows,
	msstd_sys_platform_bits,
	msstd_system_network_interfaces_raw from "@std/internal/abi/process.ms",
	MsHostMetrics from "@std/internal/abi/types.ms",
	clamp_int, process_nanos from "@std/internal/time/clock.ms",
)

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

export fn msstd_system_metrics() MsHostMetrics! {
	return ms_host_metrics()
}

export fn msstd_system_cpus() List[CpuInfo]! {
	rows := ms_system_cpu_rows()?
	out := rows.map(
		row => CpuInfo(
			model: row.model.clone(), speed_mhz: row.speed_mhz.to_uint64_wrapping(),
			user: row.user.to_uint64_wrapping(), nice: row.nice.to_uint64_wrapping(),
			system: row.system.to_uint64_wrapping(),
			idle: row.idle.to_uint64_wrapping(), irq: row.irq.to_uint64_wrapping()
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
			internal: row.internal, scope_id: row.scope_id.to_uint64_wrapping()
		))
	}

	out.sort((a, b) => a.scope_id.compare(b.scope_id))
	return ok(out)
}

export fn msstd_system_os() Int {
	return msstd_sys_platform_bits() & 3
}

export fn msstd_system_is_big_endian() Bool {
	return (msstd_sys_platform_bits() & 8) != 0
}

export fn msstd_system_is_windows() Bool {
	return msstd_system_os() == 2
}

export fn msstd_system_end_of_line() String {
	if msstd_system_is_windows() { return "\r\n" }
	return "\n"
}

export fn msstd_system_dev_null() String {
	if msstd_system_is_windows() { return "\\\\.\\nul" }
	return "/dev/null"
}

fn os_name_of(code Int) String {
	return match code {
		2 => "windows"
		1 => "darwin"
		_ => "linux"
	}
}

export fn msstd_system_info() SystemInfo {
	bits := msstd_sys_platform_bits()
	arch := if (bits & 4) != 0 { "arm64".clone() } else { "amd64".clone() }
	return SystemInfo(
		os: os_name_of(bits & 3), architecture: arch, cpu_count: ms_host_cpu_count()
	)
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
		allocations: allocs, allocated_bytes: bytes, operations: ms_core_operations()
	))
}
