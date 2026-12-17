// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	CommandOutput, ProcessInfo, Stdio from "@std/os/process.ms",
	SystemInfo from "@std/os/system.ms",
	Duration from "@std/time.ms",

	msstd_fs_stat_raw from "@std/internal/abi/fs.ms",
	ms_arg_count, ms_arg_text, ms_host_chdir, ms_host_cpu_count,
	ms_host_executable_and_pids, ms_host_priority, ms_host_set_env,
	ms_host_set_priority, ms_host_set_title, ms_host_unset_env, ms_os_credentials,
	ms_os_env_bytes, ms_os_set_groups, ms_os_set_identity, ms_os_user_groups,
	ms_process_signal_free, ms_process_subprocess_free, msstd_process_command_run_raw,
	msstd_process_command_spawn_raw, msstd_process_environment_map,
	msstd_process_replace_raw,
	msstd_sys_platform_bits from "@std/internal/abi/process.ms",
	bytes_to_text from "@std/internal/c/memory.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
	has_nul from "@std/internal/text/ascii.ms",
)

// The startup arguments from `first` on (0 includes the executable path), each a new
// `String`.
// ms: allow_effect ffi
export fn arguments_from(first UInt) List[String] {
	var out = List[String]()
	var i = first
	count := ms_arg_count()

	while i < count {
		out.append(bytes_to_text(ms_arg_text(i)))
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

fn valid_env_name(name &String) Bool {
	return not name.is_empty() and not name.contains_any("=\u{0}")
}

export fn msstd_process_environment_is_set(name &String) Bool {
	if name.contains_any("=\u{0}") { return false }
	return ms_os_env_bytes(name).is_ok()
}

export fn msstd_process_set_env(name, value &String) Void! {
	if not valid_env_name(name) or value.contains("\u{0}") {
		return error(invalid_input())
	}
	return ms_host_set_env(name, value)
}

export fn msstd_process_unset_env(name &String) Void! {
	if not valid_env_name(name) { return error(invalid_input()) }
	return ms_host_unset_env(name)
}

// The value of variable `name`, or null when it is unset or not valid UTF-8.
export fn msstd_process_env(name &String) String? {
	if not valid_env_name(name) { return null }
	if raw := ms_os_env_bytes(name) { return raw.decode_utf8() }

	return null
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

fn os_name_of(bits Int) String {
	return match bits & 3 {
		2 => "windows"
		1 => "darwin"
		_ => "linux"
	}
}

fn architecture_of(bits Int) String {
	return if (bits & 4) != 0 { "arm64" } else { "amd64" }
}

export fn msstd_system_info() SystemInfo {
	bits := msstd_sys_platform_bits()
	return SystemInfo(
		os: os_name_of(bits), architecture: architecture_of(bits),
		cpu_count: ms_host_cpu_count()
	)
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

export SUBPROCESS_PID Int := 3
export SUBPROCESS_MAX_RESIDENT Int := 4

fn msstd_process_user_groups(username &String) List[UInt]! {
	if username.is_empty() or has_nul(username) { return einval() }

	res := ms_os_user_groups(username)
	if res.is_error() and res.err().kind == "ENOENT" {
		return error(Error(f"user: unknown user {username}"))
	}

	return res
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
	return ms_os_set_groups(groups)
}

export fn msstd_process_set_identity(kind Int, id UInt) Void! {
	if id > 2147483647 or kind < 0 or kind > 3 { return einval() }
	return ms_os_set_identity(kind, id.to_uint32_wrapping())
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
	var pid = 0
	var parent_pid = 0
	exe := ms_host_executable_and_pids(pid, parent_pid)?
	bits := msstd_sys_platform_bits()
	arguments := arguments_from(0)
	var uid = 0
	var gid = 0
	var effective_uid = 0
	var effective_gid = 0
	ms_os_credentials(uid, gid, effective_uid, effective_gid)
	return ok(ProcessInfo(
		pid: pid, parent_pid: parent_pid, executable: exe, arguments: arguments,
		os: os_name_of(bits), architecture: architecture_of(bits), uid: uid.to_uint64(),
		gid: gid.to_uint64(), effective_uid: effective_uid.to_uint64(),
		effective_gid: effective_gid.to_uint64()
	))
}
