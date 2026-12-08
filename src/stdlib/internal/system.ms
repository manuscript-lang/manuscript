import (
	CpuInfo,
	MemoryUsage,
	NetworkInterface,
	RuntimeCounts,
	SystemInfo,
	UserInfo from "@std/os/system.ms",
	Duration from "@std/time.ms",
)

// The host's memory, uptime, load, and parallelism numbers in one flat record;
// `metrics` shapes it into `SystemMetrics`.
export type MetricsSnapshot {
	total_memory, free_memory, available_memory, uptime_nanos Int
	load_1, load_5, load_15 Float
	available_parallelism Int
}

extern fn msstd_sys_platform_bits() Int

extern fn msstd_sys_cpu_count() Int

extern fn msstd_sys_query_text(kind Int) String!

extern fn msstd_system_network_interfaces_raw() List[NetworkInterface]!

extern fn msstd_process_memory_stat(constrained Int) Int

extern fn msstd_process_uptime() Int

export extern fn msstd_system_constants() Map[String, Int]

export extern fn msstd_system_user_info() UserInfo!

export extern fn msstd_system_cpus() List[CpuInfo]!

export extern fn msstd_system_metrics() MetricsSnapshot!

export fn msstd_system_network_interfaces() List[NetworkInterface]! {
	var items = msstd_system_network_interfaces_raw()?
	var i = 1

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
		os: os_name_of(bits & 3),
		architecture: arch,
		cpu_count: msstd_sys_cpu_count(),
	)
}

export fn msstd_system_hostname() String! {
	return msstd_sys_query_text(0)
}

export fn msstd_system_home_directory() String! {
	return msstd_sys_query_text(1)
}

export fn msstd_system_os_release() String! {
	return msstd_sys_query_text(2)
}

export fn msstd_system_os_version() String! {
	return msstd_sys_query_text(3)
}

export fn msstd_system_machine() String! {
	return msstd_sys_query_text(4)
}

export fn msstd_process_available_memory() Int! {
	return ok(msstd_process_memory_stat(0))
}

export fn msstd_process_constrained_memory() Int! {
	return ok(msstd_process_memory_stat(1))
}

export fn msstd_process_elapsed() Duration! {
	return ok(Duration(nanos: msstd_process_uptime()))
}

export extern fn msstd_process_memory_usage() MemoryUsage!

export extern fn msstd_process_runtime_counts() RuntimeCounts!
