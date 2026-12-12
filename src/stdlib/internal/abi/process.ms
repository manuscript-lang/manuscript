// ms: allow_effect ffi

// Every native of the process domain that Manuscript code calls: the one place these C
// functions are declared.

import (
	Bytes from "@std/bytes.ms",
	CChar, CInt, CSize, ConstPtr, Ptr from "@std/c.ms",
	CommandOutput, ResourceUsage, Stdio, Subprocess from "@std/os/process.ms",
	Duration from "@std/time.ms",

	MsCpuRow, MsHostMetrics, MsIfRow, MsUserRow from "@std/internal/abi/types.ms",
	NativeSignals, NativeSubprocess from "@std/internal/process/process.ms",
)

export extern fn ms_host_cwd() String!

export extern fn ms_host_chdir(path String) Void!

export extern fn ms_host_env_is_set(name String) Bool

export extern fn ms_host_env_text(name String, dst Ptr[UInt8], cap UInt) UInt

export extern fn ms_host_set_env(name, value String) Void!

export extern fn ms_host_unset_env(name String) Void!

export extern fn ms_arg_count() UInt

export extern fn ms_arg_text(index UInt, dst Ptr[UInt8], cap UInt) UInt

export extern fn msstd_process_environment_map() Map[String, String]!

export extern fn ms_host_priority(pid Int) Int!

export extern fn ms_host_set_priority(pid, priority Int) Void!

export extern fn ms_host_title() String!

export extern fn ms_host_set_title(title String) Void!

export extern fn ms_host_executable() String!

export extern fn ms_host_pid() Int

export extern fn ms_host_ppid() Int

export extern fn ms_sys_process_user_groups(
	name ConstPtr[CChar], out Ptr[Ptr[UInt]?], count Ptr[CSize]
) CInt

export extern fn msstd_process_command_run_raw(
	program String, arguments List[String], input Bytes, limit UInt, timeout_ns Int,
	cwd String?, has_env Bool, env_pairs List[String]
) CommandOutput!

export extern fn msstd_process_command_spawn_raw(
	program String, arguments List[String], stdin, stdout, stderr Stdio, cwd String?,
	has_env Bool, env_pairs List[String]
) Subprocess!

export extern fn msstd_process_replace_raw(
	program String, arguments, env_pairs List[String]
) Void!

// A property of the child: `which` is 0, 1 or 2 for a stream id (taken from the child,
// so ask once), SUBPROCESS_PID, or SUBPROCESS_MAX_RESIDENT (0 until the child has
// exited).
export extern fn msstd_process_subprocess_get(handle NativeSubprocess, which Int) Int

export extern fn msstd_process_subprocess_wait(
	handle NativeSubprocess, timeout Duration?
) Int!

export extern fn msstd_process_subprocess_signal(
	handle NativeSubprocess, signal Int
) Void!

export extern fn msstd_process_subprocess_close(handle NativeSubprocess) Void

export extern fn msstd_process_resource_usage() ResourceUsage!

export extern fn msstd_process_send_signal(pid, signal Int) Void!

export extern fn msstd_process_kill(pid, signal Int) Void!

export extern fn msstd_process_watch_signals(
	signals List[Int], capacity Int?
) NativeSignals!

export extern fn msstd_process_signal_next(signals NativeSignals) Int!

export extern fn msstd_process_signal_close(signals NativeSignals) Void

export extern fn msstd_sys_platform_bits() Int

export extern fn msstd_system_network_interfaces_raw() List[MsIfRow]!

export extern fn ms_host_hostname() String!

export extern fn ms_host_home_dir() String!

export extern fn ms_host_uname(kind Int) String!

export extern fn ms_host_metrics() MsHostMetrics!

export extern fn ms_host_available_memory() UInt

export extern fn ms_host_constrained_memory() UInt

export extern fn ms_host_resident_memory() UInt!

export extern fn ms_host_cpu_count() UInt

// Whether the host error number `rc` has the name `name` (`ENOENT`).
export extern fn ms_host_error_is(rc Int, name String) Bool

export extern fn ms_process_heap_stats(used, committed Ptr[UInt]) Void

export extern fn ms_core_operations() UInt

export extern fn ms_alloc_counts(allocs, bytes Ptr[UInt]) Void

export extern fn ms_host_fail(rc Int, op, name String) Void!

// The host's constant number `index` (1 when it has one, written through `value`).
export extern fn ms_system_constant(index UInt, value Ptr[Int]) UInt8

export extern fn msstd_system_user_info() MsUserRow!

export extern fn ms_system_cpu_rows() List[MsCpuRow]!
