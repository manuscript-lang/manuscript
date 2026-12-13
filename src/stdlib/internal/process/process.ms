// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CInt, CSize, Ptr, c_memory, c_str, pointer_to from "@std/c.ms",
	IpFamily from "@std/net/ip.ms",
	CommandOutput, ProcessInfo, Stdio from "@std/os/process.ms",
	CpuInfo, MemoryUsage, NetworkInterface, RuntimeCounts,
	SystemInfo from "@std/os/system.ms",
	Duration from "@std/time.ms",

	msstd_fs_stat_raw from "@std/internal/abi/fs.ms",
	ms_alloc_counts, ms_arg_count, ms_arg_text, ms_core_operations, ms_host_chdir,
	ms_host_cpu_count, ms_host_cwd, ms_host_env_is_set, ms_host_env_text,
	ms_host_error_is, ms_host_executable, ms_host_fail, ms_host_metrics, ms_host_pid,
	ms_host_ppid, ms_host_priority, ms_host_resident_memory, ms_host_set_env,
	ms_host_set_priority, ms_host_set_title, ms_host_uname, ms_host_unset_env,
	ms_process_heap_stats, ms_process_signal_free, ms_process_subprocess_free,
	ms_sys_process_user_groups, ms_system_constant, ms_system_cpu_rows,
	msstd_process_command_run_raw, msstd_process_command_spawn_raw,
	msstd_process_environment_map, msstd_process_replace_raw,
	msstd_process_subprocess_get, msstd_sys_platform_bits,
	msstd_system_network_interfaces_raw from "@std/internal/abi/process.ms",
	MsHostMetrics from "@std/internal/abi/types.ms",
	ms_free, text_from_c from "@std/internal/c/memory.ms",
	sys_identity, sys_set_groups, sys_set_identity from "@std/internal/process/sys.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
	has_nul from "@std/internal/text/ascii.ms",
	clamp_int, process_nanos from "@std/internal/time/clock.ms",
)

// The startup arguments from `first` on (0 includes the executable path), each a new
// `String`.
// ms: allow_effect ffi
export fn arguments_from(first UInt) List[String] {
	var out = List[String]()
	var i = first
	count := ms_arg_count()

	while i < count {
		index := i
		out.append(
			text_from_c(
				(buf) => ms_arg_text(index, buf.pointer(), buf.length())
			)
		)
		i += 1
	}

	return out
}

export fn msstd_process_change_directory(path &String) Void! {
	if path.is_empty() or path.contains("\u{0}") {
		return error(invalid_input())
	}
	return ms_host_chdir(path)
}

export fn msstd_process_environment_is_set(name &String) Bool {
	if name.contains("=") or name.contains("\u{0}") { return false }
	return ms_host_env_is_set(name)
}

export fn msstd_process_set_env(name, value &String) Void! {
	if name.is_empty() or name.contains("\u{0}") or name.contains("=") {
		return error(invalid_input())
	}
	if value.contains("\u{0}") { return error(invalid_input()) }

	return ms_host_set_env(name, value)
}

export fn msstd_process_unset_env(name &String) Void! {
	if name.is_empty() or name.contains("\u{0}") or name.contains("=") {
		return error(invalid_input())
	}
	return ms_host_unset_env(name)
}

// The value of variable `name`, or null when it is unset or not valid UTF-8.
export fn msstd_process_env(name &String) String? {
	if name.is_empty() or name.contains("=") or name.contains("\u{0}") { return null }

	var buffer = c_memory[UInt8](256).get()
	var length = ms_host_env_text(name, buffer.pointer(), buffer.length())
	if length == 0 { return null }

	if length - 1 > buffer.length() {
		buffer = c_memory[UInt8](length - 1).get()
		length = ms_host_env_text(name, buffer.pointer(), buffer.length())
		if length == 0 { return null }
	}

	if raw := buffer.to_bytes().slice(0, length - 1) { return raw.decode_utf8() }

	return null
}

export fn msstd_process_working_directory() String! {
	return ms_host_cwd()
}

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
	var out = List[NetworkInterface](reserve: rows.length())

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

// The runtime handle behind a `Subprocess`.
export extern type NativeSubprocessRaw

export type NativeSubprocess {
	raw Ptr[NativeSubprocessRaw]?
}

fn move NativeSubprocess.drop() Void {
	ms_process_subprocess_free(self.raw)
}

// The runtime handle behind a signal watcher.
export extern type NativeSignalsRaw

export type NativeSignals {
	raw Ptr[NativeSignalsRaw]?
}

fn move NativeSignals.drop() Void {
	ms_process_signal_free(self.raw)
}

fn einval[T]() T! {
	return error(invalid_input())
}

// Whether the environment is usable: a name is nonempty, has no `=`, and neither names
// nor values hold a NUL byte.
fn env_valid(env &Map[String, String]) Bool {
	for entry in env {
		if entry.key.is_empty() or entry.key.contains("=") { return false }
		if has_nul(entry.key) or has_nul(entry.value) { return false }
	}

	return true
}

fn command_inputs_valid(
	program &String, arguments &List[String], cwd &String?, env &Map[String, String]
) Bool {
	if (
		program.is_empty() or has_nul(program)
		or arguments.any(argument => has_nul(argument))
	) {
		return false
	}
	if not env_valid(env) { return false }

	dir := cwd
	return dir == null or not (dir.is_empty() or has_nul(dir))
}

// The `NAME=value` pairs of the inherited environment that `names` do not override.
fn inherited_pairs(env &Map[String, String]) List[String] {
	var pairs List[String] = []
	win := msstd_system_is_windows()
	var overridden = Map[String, Bool]()
	overridden.reserve(env.length())

	for entry in env {
		key := if win { entry.key.upper() } else { entry.key.clone() }
		overridden[key] = true
	}

	inherited := msstd_process_environment_map()
	if inherited.is_error() { return pairs }

	for entry in inherited.get() {
		k := if win { entry.key.upper() } else { entry.key.clone() }
		if not overridden.contains(k) { pairs.append(f"{entry.key}={entry.value}") }
	}

	return pairs
}

fn build_command_env(env &Map[String, String], inherit Bool) List[String] {
	var pairs List[String] = if inherit { inherited_pairs(env) } else { [] }
	for entry in env {
		pairs.append(f"{entry.key}={entry.value}")
	}
	return pairs
}

fn enrich_start_error[T](res T!, program &String, cwd &String?) T! {
	if res.is_ok() { return res }

	err := res.err()
	kind := err.kind.clone() or ""
	if kind != "ENOENT" and kind != "EACCES" { return res }

	prefix := if kind == "ENOENT" { "not found" } else { "permission denied" }
	dir := cwd
	if dir != null and msstd_fs_stat_raw(dir.view_bytes(), true).is_error() {
		return error(Error(f"{prefix}: working directory {dir}", kind: kind))
	}

	return error(Error(f"{prefix}: {program}", kind: kind))
}

// The program to start: its arguments, working directory (null inherits) and the
// environment variables to add or replace.
export type CommandSpec {
	program String
	arguments List[String]
	env Map[String, String]
	cwd String?
}

// The environment of `spec` as `NAME=value` pairs on top of the inherited one, or an
// empty list when `spec` sets none.
fn spec_env(spec &CommandSpec) List[String] {
	if spec.env.is_empty() { return List[String]() }
	return build_command_env(spec.env, true)
}

fn spec_valid(spec &CommandSpec) Bool {
	return command_inputs_valid(spec.program, spec.arguments, spec.cwd, spec.env)
}

export fn msstd_process_command_run(
	spec &CommandSpec, input &Bytes, max_output_bytes UInt?, timeout &Duration?
) CommandOutput! {
	if not spec_valid(spec) { return einval() }

	limit := max_output_bytes or 9223372036854775807
	var timeout_ns = -1
	t := timeout

	if t != null {
		timeout_ns = t.nanos
		if timeout_ns < 0 { return einval() }
	}

	return enrich_start_error(
		msstd_process_command_run_raw(
			spec.program, spec.arguments, input, limit, timeout_ns, spec.cwd,
			not spec.env.is_empty(), spec_env(spec)
		),
		spec.program,
		spec.cwd,
	)
}

export fn msstd_process_command_spawn(
	spec &CommandSpec, stdin, stdout, stderr Stdio
) NativeSubprocess! {
	if not spec_valid(spec) { return einval() }

	raw := enrich_start_error(
		msstd_process_command_spawn_raw(
			spec.program, spec.arguments, stdin, stdout, stderr, spec.cwd,
			not spec.env.is_empty(), spec_env(spec)
		),
		spec.program,
		spec.cwd,
	)?
	return ok(NativeSubprocess(raw: raw))
}

// The runtime stream-table id of the child's pipe: 0 stdin, 1 stdout, 2 stderr; -1 when
// there is no pipe.
export fn msstd_process_subprocess_stream_id(handle &NativeSubprocess, which Int) Int {
	return msstd_process_subprocess_get(handle.raw, which)
}

export SUBPROCESS_PID Int := 3
export SUBPROCESS_MAX_RESIDENT Int := 4

export fn msstd_process_subprocess_max_resident(handle &NativeSubprocess) UInt {
	return (
		msstd_process_subprocess_get(handle.raw, SUBPROCESS_MAX_RESIDENT).to_uint64()
		or 0
	)
}

export fn msstd_process_subprocess_pid(handle &NativeSubprocess) Int {
	return msstd_process_subprocess_get(handle.raw, SUBPROCESS_PID)
}

fn finish_groups(rc CInt, raw Ptr[UInt]?, count CSize, op &String) List[UInt]! {
	if rc != 0 {
		if raw != null { ms_free(raw) }
		ms_host_fail(rc.to_int(), op, "")?
	}

	if raw != null {
		out := if count > 0 { raw.as_const().copy(count) } else { List[UInt]() }
		ms_free(raw)
		return ok(out)
	}

	return ok(List[UInt]())
}

fn msstd_process_user_groups(username &String) List[UInt]! {
	if username.is_empty() or has_nul(username) { return einval() }

	cname := c_str(username)?
	var raw Ptr[UInt]? = null
	var count CSize = 0
	rc := ms_sys_process_user_groups(
		cname.pointer(), pointer_to(raw), pointer_to(count)
	)

	if ms_host_error_is(rc.to_int(), "ENOENT") {
		p := raw
		if p != null { ms_free(p) }
		return error(Error(f"user: unknown user {username}"))
	}

	return finish_groups(rc, raw, count, "getgrouplist")
}

export fn msstd_process_initialize_groups(username &String, gid UInt) Void! {
	if gid > 2147483647 { return einval() }

	found := msstd_process_user_groups(username)?
	var groups = [gid]
	for g in found {
		if not groups.contains(g) { groups.append(g) }
	}
	return msstd_process_set_groups(groups)
}

export fn msstd_process_set_groups(groups &List[UInt]) Void! {
	for g in groups {
		if g > 2147483647 { return einval() }
	}
	return sys_set_groups(groups)
}

export fn msstd_process_set_identity(kind Int, id UInt) Void! {
	if id > 2147483647 or kind < 0 or kind > 3 { return einval() }
	return sys_set_identity(kind, id.to_uint32_wrapping())
}

export fn msstd_process_set_title(title &String) Void! {
	if has_nul(title) or title.contains("\n") { return einval() }
	return ms_host_set_title(title)
}

export fn msstd_system_get_priority(pid Int) Int! {
	if pid < 0 or pid > 2147483647 { return einval() }
	return ms_host_priority(pid)
}

export fn msstd_system_set_priority(pid, priority Int) Void! {
	if pid < 0 or pid > 2147483647 or priority < -20 or priority > 19 {
		return einval()
	}
	return ms_host_set_priority(pid, priority)
}

export fn msstd_process_replace(
	program &String, arguments &List[String], env &Map[String, String]
) Void! {
	if msstd_system_is_windows() {
		return msstd_process_replace_raw(program, arguments, List[String]())
	}
	if not command_inputs_valid(program, arguments, null, env) {
		return einval()
	}

	env_pairs := build_command_env(env, false)
	return enrich_start_error(
		msstd_process_replace_raw(program, arguments, env_pairs), program, null
	)
}

export fn msstd_process_info() ProcessInfo! {
	exe := ms_host_executable()?
	sys := msstd_system_info()
	return ok(ProcessInfo(
		pid: ms_host_pid(), parent_pid: ms_host_ppid(), executable: exe,
		arguments: arguments_from(0), os: sys.os.clone(),
		architecture: sys.architecture, uid: sys_identity(0), gid: sys_identity(1),
		effective_uid: sys_identity(2), effective_gid: sys_identity(3)
	))
}
