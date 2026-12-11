// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CChar, CInt, CSize, ConstPtr, Ptr, c_str, pointer_to from "@std/c.ms",
	CommandOutput,
	CpuUsage,
	ProcessInfo,
	ResourceUsage,
	Stdio,
	Subprocess from "@std/os/process.ms",
	Duration from "@std/time.ms",

	ms_free from "@std/internal/c/memory.ms",
	msstd_fs_stat_raw from "@std/internal/fs/fs.ms",
	msrt_argv, msstd_process_environment_map from "@std/internal/process/env.ms",
	sys_groups,
	sys_identity,
	sys_set_groups,
	sys_set_identity from "@std/internal/process/sys.ms",
	ms_host_error_is,
	ms_host_fail,
	msstd_system_info,
	msstd_system_os from "@std/internal/process/system.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
)

// The runtime handle behind a `Subprocess`.
export extern type NativeSubprocess

// The runtime handle behind a signal watcher.
export extern type NativeSignals

extern fn ms_host_priority(pid Int) Int!

extern fn ms_host_set_priority(pid, priority Int) Void!

extern fn ms_host_title() String!

extern fn ms_host_set_title(title String) Void!

extern fn ms_host_executable() String!

extern fn ms_host_pid() Int

extern fn ms_host_ppid() Int

extern fn ms_sys_process_user_groups(
	name ConstPtr[CChar], out Ptr[Ptr[UInt]?], count Ptr[CSize]
) CInt

extern fn msstd_process_command_run_raw(
	program String, arguments List[String], input Bytes, limit UInt, timeout_ns Int,
	cwd String?, has_env Bool, env_pairs List[String]
) CommandOutput!

extern fn msstd_process_command_spawn_raw(
	program String, arguments List[String], stdin, stdout, stderr Stdio, cwd String?,
	has_env Bool, env_pairs List[String]
) Subprocess!

extern fn msstd_process_replace_raw(
	program String, arguments, env_pairs List[String]
) Void!

fn einval[T]() T! {
	return error(invalid_input())
}

fn has_nul(s &String) Bool {
	return s.contains("\u{0}")
}

// Whether any of `items` holds a NUL byte.
fn any_nul(items &List[String]) Bool {
	for item in items {
		if has_nul(item) { return true }
	}
	return false
}

// Whether the environment names and values pair up and are usable: a name is nonempty,
// has no `=`, and neither names nor values hold a NUL byte.
fn env_valid(names, values &List[String]) Bool {
	if names.length() != values.length() { return false }

	for name in names {
		if name.is_empty() or name.contains("=") { return false }
	}
	return not any_nul(names) and not any_nul(values)
}

fn command_inputs_valid(
	program &String, arguments &List[String], cwd &String?, env_names,
	env_values &List[String]
) Bool {
	if program.is_empty() or has_nul(program) or any_nul(arguments) { return false }
	if not env_valid(env_names, env_values) { return false }

	dir := cwd
	return dir == null or not (dir.is_empty() or has_nul(dir))
}

// The `NAME=value` pairs of the inherited environment that `names` do not override.
fn inherited_pairs(names &List[String]) List[String] {
	var pairs List[String] = []
	win := msstd_system_os() == 2
	var overridden = Map[String, Bool]()

	for name in names {
		key := if win { name.upper() } else { name.clone() }
		overridden[key] = true
	}

	env := msstd_process_environment_map()
	if env.is_error() { return pairs }

	for entry in env.get() {
		k := if win { entry.key.upper() } else { entry.key.clone() }
		if not overridden.contains(k) { pairs.append(f"{entry.key}={entry.value}") }
	}

	return pairs
}

fn build_command_env(names, values &List[String], inherit Bool) List[String] {
	var pairs List[String] = if inherit { inherited_pairs(names) } else { [] }
	for i in 0..names.length() {
		pairs.append(f"{names[i]}={values[i]}")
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
	env_names List[String]
	env_values List[String]
	cwd String?
}

// The environment of `spec` as `NAME=value` pairs on top of the inherited one, or an
// empty list when `spec` sets none.
fn spec_env(spec &CommandSpec) List[String] {
	if spec.env_names.is_empty() { return List[String]() }
	return build_command_env(spec.env_names, spec.env_values, true)
}

fn spec_valid(spec &CommandSpec) Bool {
	return command_inputs_valid(
		spec.program, spec.arguments, spec.cwd, spec.env_names, spec.env_values
	)
}

export fn msstd_process_command_run(
	spec &CommandSpec, input &Bytes, max_output_bytes UInt?, timeout &Duration?
) CommandOutput! {
	if not spec_valid(spec) { return einval() }

	limit := max_output_bytes or 9223372036854775807
	var timeout_ns = -1
	t := timeout

	if t != null {
		timeout_ns = t.to_nanoseconds()
		if timeout_ns < 0 { return einval() }
	}

	return enrich_start_error(
		msstd_process_command_run_raw(
			spec.program, spec.arguments, input, limit, timeout_ns, spec.cwd,
			not spec.env_names.is_empty(), spec_env(spec)
		),
		spec.program,
		spec.cwd,
	)
}

export fn msstd_process_command_spawn(
	spec &CommandSpec, stdin, stdout, stderr Stdio
) Subprocess! {
	if not spec_valid(spec) { return einval() }
	return enrich_start_error(
		msstd_process_command_spawn_raw(
			spec.program, spec.arguments, stdin, stdout, stderr, spec.cwd,
			not spec.env_names.is_empty(), spec_env(spec)
		),
		spec.program,
		spec.cwd,
	)
}

// The runtime stream-table id of the child's pipe: 0 stdin, 1 stdout, 2 stderr; -1 when
// there is no pipe.
export fn msstd_process_subprocess_stream_id(handle &NativeSubprocess, which Int) Int {
	return msstd_process_subprocess_get(handle, which)
}

// A property of the child: `which` is 0, 1 or 2 for a stream id (taken from the child,
// so ask once), SUBPROCESS_PID, or SUBPROCESS_MAX_RESIDENT (0 until the child has
// exited).
extern fn msstd_process_subprocess_get(handle NativeSubprocess, which Int) Int

export SUBPROCESS_PID Int := 3
export SUBPROCESS_MAX_RESIDENT Int := 4

export extern fn msstd_process_subprocess_wait(
	handle NativeSubprocess, timeout Duration?
) Int!

export fn msstd_process_subprocess_max_resident(handle &NativeSubprocess) UInt {
	return (
		msstd_process_subprocess_get(handle, SUBPROCESS_MAX_RESIDENT).to_uint64() or 0
	)
}

export fn msstd_process_subprocess_pid(handle &NativeSubprocess) Int {
	return msstd_process_subprocess_get(handle, SUBPROCESS_PID)
}

export extern fn msstd_process_subprocess_signal(
	handle NativeSubprocess, signal Int
) Void!

export extern fn msstd_process_subprocess_close(handle NativeSubprocess) Void

export fn msstd_process_cpu_usage() CpuUsage! {
	usage := msstd_process_resource_usage()?
	return ok(CpuUsage(
		user_microseconds: usage.user_microseconds,
		system_microseconds: usage.system_microseconds
	))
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

export fn msstd_process_groups() List[UInt]! {
	return sys_groups()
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
		var seen = false

		for existing in groups {
			if existing == g {
				seen = true
				break
			}
		}

		if not seen { groups.append(g) }
	}

	return msstd_process_set_groups(groups)
}

export extern fn msstd_process_resource_usage() ResourceUsage!

export extern fn msstd_process_send_signal(pid, signal Int) Void!

export extern fn msstd_process_kill(pid, signal Int) Void!

export fn msstd_process_set_groups(groups &List[UInt]) Void! {
	for g in groups {
		if g > 2147483647 { return einval() }
	}
	return sys_set_groups(groups)
}

export fn msstd_process_set_identity(kind Int, id UInt) Void! {
	if id > 2147483647 or kind < 0 or kind > 3 { return einval() }
	return sys_set_identity(kind, id.to_uint32() or 0)
}

export fn msstd_process_set_title(title &String) Void! {
	if has_nul(title) or title.contains("\n") { return einval() }
	return ms_host_set_title(title)
}

export fn msstd_process_title() String! {
	return ms_host_title()
}

export extern fn msstd_process_watch_signals(
	signals List[Int], capacity Int?
) NativeSignals!

export extern fn msstd_process_signal_next(signals NativeSignals) Int!

export extern fn msstd_process_signal_close(signals NativeSignals) Void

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
	program &String, arguments, env_names, env_values &List[String]
) Void! {
	if msstd_system_os() == 2 {
		return msstd_process_replace_raw(program, arguments, List[String]())
	}
	if not command_inputs_valid(program, arguments, null, env_names, env_values) {
		return einval()
	}

	env_pairs := build_command_env(env_names, env_values, false)
	return enrich_start_error(
		msstd_process_replace_raw(program, arguments, env_pairs), program, null
	)
}

export fn msstd_process_info() ProcessInfo! {
	exe := ms_host_executable()?
	sys := msstd_system_info()
	return ok(ProcessInfo(
		pid: ms_host_pid(), parent_pid: ms_host_ppid(), executable: exe,
		arguments: msrt_argv(), os: sys.os.clone(), architecture: sys.architecture,
		uid: sys_identity(0), gid: sys_identity(1), effective_uid: sys_identity(2),
		effective_gid: sys_identity(3)
	))
}
