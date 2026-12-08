// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CChar,
	CInt,
	CSize,
	ConstPtr,
	Ptr,
	c_memory,
	c_str,
	list_ptr,
	pointer_to from "@std/c.ms",
	CommandOutput,
	CpuUsage,
	ProcessInfo,
	ResourceUsage,
	Stdio,
	Subprocess from "@std/os/process.ms",
	Duration from "@std/time.ms",

	msrt_argv, msstd_process_environment_map from "@std/internal/env.ms",
	msstd_fs_stat_raw from "@std/internal/fs.ms",
	decode_utf8_or_enotsup,
	msstd_system_info,
	msstd_system_os,
	msstd_uv_fail,
	msstd_uv_is_err from "@std/internal/system.ms",
)

// The runtime handle behind a `Subprocess`.
export extern type NativeSubprocess

// The runtime handle behind a signal watcher.
export extern type NativeSignals

extern fn uv_os_getpriority(pid CInt, priority Ptr[CInt]) CInt

extern fn uv_os_setpriority(pid, priority CInt) CInt

extern fn uv_get_process_title(buf Ptr[UInt8], size CSize) CInt

extern fn uv_set_process_title(title ConstPtr[CChar]) CInt

extern fn uv_exepath(buf Ptr[UInt8], size Ptr[CSize]) CInt

extern fn uv_os_getpid() CInt

extern fn uv_os_getppid() CInt

extern fn ms_free(p Ptr[Void]) Void

extern fn ms_sys_process_identity(which CInt) Int

extern fn ms_sys_process_groups(out Ptr[Ptr[Int]?], count Ptr[CSize]) CInt

extern fn ms_sys_process_user_groups(
	name ConstPtr[CChar],
	out Ptr[Ptr[Int]?],
	count Ptr[CSize],
) CInt

extern fn ms_sys_process_set_groups(list Ptr[Int], count CSize) CInt

extern fn ms_sys_process_set_identity(which CInt, id UInt32) CInt

extern fn msstd_process_command_run_raw(
	program String,
	arguments List[String],
	input Bytes,
	limit,
	timeout_ns Int,
	cwd String?,
	has_env Bool,
	env_pairs List[String],
) CommandOutput!

extern fn msstd_process_command_spawn_raw(
	program String,
	arguments List[String],
	stdin,
	stdout,
	stderr Stdio,
	cwd String?,
	has_env Bool,
	env_pairs List[String],
) Subprocess!

extern fn msstd_process_replace_raw(
	program String,
	arguments,
	env_pairs List[String],
) Void!

fn einval[T]() T! {
	return error(Error("invalid input", kind: "EINVAL"))
}

fn has_nul(s String) Bool {
	return s.contains("\u{0}")
}

fn command_inputs_valid(
	program String,
	arguments List[String],
	cwd String?,
	env_names,
	env_values List[String],
) Bool {
	if (
		program.is_empty()
		or has_nul(program)
		or env_names.length() != env_values.length()
	) {
		return false
	}

	for a in arguments {
		if has_nul(a) { return false }
	}

	var i = 0

	while i < env_names.length() {
		name := env_names[i]
		if (
			name.is_empty()
			or has_nul(name)
			or name.contains("=")
			or has_nul(env_values[i])
		) {
			return false
		}

		i += 1
	}

	dir := cwd
	if dir != null and (dir.is_empty() or has_nul(dir)) { return false }

	return true
}

fn build_command_env(names, values List[String], inherit Bool) List[String] {
	var pairs List[String] = []

	if inherit {
		win := msstd_system_os() == 2
		var overridden = Map[String, Bool]()

		for name in names {
			key := if win { name.upper() } else { name.clone() }
			overridden[key] = true
		}

		env := msstd_process_environment_map()

		if env.is_ok() {
			for entry in env.get() {
				k := if win { entry.key.upper() } else { entry.key.clone() }
				if not overridden.contains(k) {
					pairs.append(f"{entry.key}={entry.value}")
				}
			}
		}
	}

	var i = 0

	while i < names.length() {
		pairs.append(f"{names[i]}={values[i]}")
		i += 1
	}

	return pairs
}

fn enrich_start_error[T](move res T!, program String, cwd String?) T! {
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

export fn msstd_process_command_run(
	program String,
	arguments List[String],
	input Bytes,
	max_output_bytes Int?,
	timeout Duration?,
	cwd String?,
	env_names,
	env_values List[String],
) CommandOutput! {
	if not command_inputs_valid(program, arguments, cwd, env_names, env_values) {
		return einval()
	}

	limit := max_output_bytes or 9223372036854775807
	if limit < 0 { return einval() }

	var timeout_ns = -1
	t := timeout

	if t != null {
		timeout_ns = t.to_nanoseconds()
		if timeout_ns < 0 { return einval() }
	}

	has_env := env_names.length() > 0
	env_pairs := if has_env {
		build_command_env(env_names, env_values, true)
	} else {
		List[String]()
	}
	return enrich_start_error(
		msstd_process_command_run_raw(
			program,
			arguments,
			input,
			limit,
			timeout_ns,
			cwd,
			has_env,
			env_pairs,
		),
		program,
		cwd,
	)
}

export fn msstd_process_command_spawn(
	program String,
	arguments List[String],
	stdin,
	stdout,
	stderr Stdio,
	cwd String?,
	env_names,
	env_values List[String],
) Subprocess! {
	if not command_inputs_valid(program, arguments, cwd, env_names, env_values) {
		return einval()
	}

	has_env := env_names.length() > 0
	env_pairs := if has_env {
		build_command_env(env_names, env_values, true)
	} else {
		List[String]()
	}
	return enrich_start_error(
		msstd_process_command_spawn_raw(
			program,
			arguments,
			stdin,
			stdout,
			stderr,
			cwd,
			has_env,
			env_pairs,
		),
		program,
		cwd,
	)
}

// The runtime stream-table id of the child's pipe: 0 stdin, 1 stdout, 2 stderr; -1 when
// there is no pipe.
export extern fn msstd_process_subprocess_stream_id(
	handle NativeSubprocess,
	which Int,
) Int

export extern fn msstd_process_subprocess_wait(
	handle NativeSubprocess,
	timeout Duration?,
) Int!

export extern fn msstd_process_subprocess_max_resident(handle NativeSubprocess) Int

export extern fn msstd_process_subprocess_pid(handle NativeSubprocess) Int

export extern fn msstd_process_subprocess_signal(
	handle NativeSubprocess,
	signal Int,
) Void!

export extern fn msstd_process_subprocess_close(handle NativeSubprocess) Void

export fn msstd_process_cpu_usage() CpuUsage! {
	usage := msstd_process_resource_usage()?
	return ok(
		CpuUsage(
			user_microseconds: usage.user_microseconds,
			system_microseconds: usage.system_microseconds,
		)
	)
}

fn finish_groups(rc CInt, raw Ptr[Int]?, count CSize, op String) List[Int]! {
	if rc != 0 {
		if raw != null { ms_free(raw) }
		msstd_uv_fail(rc.to_int(), op, "")?
	}

	if raw != null {
		n := count.to_int() or 0
		out := if n > 0 { raw.as_const().copy(n) } else { List[Int]() }
		ms_free(raw)
		return ok(out)
	}

	return ok(List[Int]())
}

export fn msstd_process_groups() List[Int]! {
	var raw Ptr[Int]? = null
	var count CSize = 0
	rc := ms_sys_process_groups(pointer_to(raw), pointer_to(count))
	return finish_groups(rc, raw, count, "getgroups")
}

fn msstd_process_user_groups(username String) List[Int]! {
	if username.is_empty() or has_nul(username) { return einval() }

	cname := c_str(username)?
	var raw Ptr[Int]? = null
	var count CSize = 0
	rc := ms_sys_process_user_groups(
		cname.pointer(),
		pointer_to(raw),
		pointer_to(count),
	)

	if msstd_uv_is_err(rc, "ENOENT") {
		p := raw
		if p != null { ms_free(p) }
		return error(Error(f"user: unknown user {username}"))
	}

	return finish_groups(rc, raw, count, "getgrouplist")
}

export fn msstd_process_initialize_groups(username String, gid Int) Void! {
	if gid < 0 or gid > 2147483647 { return einval() }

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

export fn msstd_process_set_groups(groups List[Int]) Void! {
	var copy List[Int] = []

	for g in groups {
		if g < 0 or g > 2147483647 { return einval() }

		copy.append(g)
	}

	rc := ms_sys_process_set_groups(list_ptr(copy), copy.length().to_uint64() or 0)
	return msstd_uv_fail(rc.to_int(), "setgroups", "")
}

export fn msstd_process_set_identity(kind, id Int) Void! {
	if id < 0 or id > 2147483647 or kind < 0 or kind > 3 { return einval() }

	rc := ms_sys_process_set_identity(kind.to_int32() or 0, id.to_uint32() or 0)
	return msstd_uv_fail(rc.to_int(), "set identity", "")
}

export fn msstd_process_set_title(title String) Void! {
	if has_nul(title) or title.contains(
		"\n"
	) { return einval() }

	ctitle := c_str(title)?
	return msstd_uv_fail(
		uv_set_process_title(ctitle.pointer()).to_int(),
		"set title",
		"",
	)
}

export fn msstd_process_title() String! {
	buf := c_memory[UInt8](4096)?
	rc := uv_get_process_title(buf.pointer(), 4096)
	msstd_uv_fail(rc.to_int(), "title", "")?

	raw := buf.to_bytes()
	end := raw.index_of_byte(0) or raw.length()
	return decode_utf8_or_enotsup(raw.slice(0, end)?)
}

export extern fn msstd_process_watch_signals(
	signals List[Int],
	capacity Int?,
) NativeSignals!

export extern fn msstd_process_signal_next(signals NativeSignals) Int!

export extern fn msstd_process_signal_close(signals NativeSignals) Void

export fn msstd_system_get_priority(pid Int) Int! {
	if pid < 0 or pid > 2147483647 { return einval() }

	var prio CInt = 0
	rc := uv_os_getpriority(pid.to_int32() or 0, pointer_to(prio))
	msstd_uv_fail(rc.to_int(), "getpriority", "")?
	return ok(prio.to_int())
}

export fn msstd_system_set_priority(pid, priority Int) Void! {
	if pid < 0 or pid > 2147483647 or priority < -20 or priority > 19 { return einval() }

	rc := uv_os_setpriority(pid.to_int32() or 0, priority.to_int32() or 0)
	return msstd_uv_fail(rc.to_int(), "setpriority", "")
}

export fn msstd_process_replace(
	program String,
	arguments,
	env_names,
	env_values List[String],
) Void! {
	if msstd_system_os() == 2 {
		return msstd_process_replace_raw(program, arguments, List[String]())
	}
	if not command_inputs_valid(program, arguments, null, env_names, env_values) {
		return einval()
	}

	env_pairs := build_command_env(env_names, env_values, false)
	return enrich_start_error(
		msstd_process_replace_raw(program, arguments, env_pairs),
		program,
		null,
	)
}

export fn msstd_process_info() ProcessInfo! {
	var cap = 1024
	var sz CSize = 0
	var buf = c_memory[UInt8](cap)?
	var rc CInt = 0

	while true {
		sz = cap.to_uint64() or 1024
		rc = uv_exepath(buf.pointer(), pointer_to(sz))
		if (
			not msstd_uv_is_err(rc, "ENOBUFS")
			and not (rc == 0 and (sz.to_int() or cap) >= cap - 1)
		) {
			break
		}

		cap *= 2
		buf = c_memory[UInt8](cap)?
	}

	msstd_uv_fail(rc.to_int(), "executable", "")?

	exe := decode_utf8_or_enotsup(buf.to_bytes().slice(0, sz.to_int() or 0)?)?
	sys := msstd_system_info()
	return ok(
		ProcessInfo(
			pid: uv_os_getpid().to_int(),
			parent_pid: uv_os_getppid().to_int(),
			executable: exe,
			arguments: msrt_argv(),
			os: sys.os.clone(),
			architecture: sys.architecture.clone(),
			uid: ms_sys_process_identity(0),
			gid: ms_sys_process_identity(1),
			effective_uid: ms_sys_process_identity(2),
			effective_gid: ms_sys_process_identity(3),
		)
	)
}
