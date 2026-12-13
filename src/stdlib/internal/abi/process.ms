// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CChar, CInt, CLastError, CSize, ConstPtr, Ptr from "@std/c.ms",
	CommandOutput, ResourceUsage, Stdio from "@std/os/process.ms",
	Duration from "@std/time.ms",

	MsCpuRow, MsHostMetrics, MsIfRow, MsUserRow from "@std/internal/abi/types.ms",
	NativeSignalsRaw, NativeSubprocessRaw from "@std/internal/process/process.ms",
)

// The `ms_os_*` natives (runtime/std/os.c): wall clock, identity, groups, environment
// text, symlinks, whole-file reads and float parsing. Declared once here, so no other
// module names a libc function.
export extern fn ms_os_wall_clock(sec, nsec Ptr[Int]) Void

export extern fn ms_os_env_bytes(name String) Bytes!

export extern fn ms_os_readlink(path String) Bytes!

export extern fn ms_os_read_file(path String) Bytes!

export extern fn ms_os_parse_f64(text String) Float

export extern fn ms_os_parse_f32(text String) Float32

export extern fn ms_os_identity(which Int) Int

export extern fn ms_os_set_identity(which Int, id UInt32) Void!

export extern fn ms_os_groups() List[UInt]!

export extern fn ms_os_set_groups(ids List[UInt]) Void!

// The monotonic clock: the same source the scheduler uses for its deadlines. A reading
// is an unsigned count of nanoseconds from an arbitrary origin.
export extern fn ms_host_hrtime() UInt

// The nanosecond count of the process start, on the same clock; 0 before it is set.
export extern fn msrt_start_nanos() Int

export extern fn msrt_tzdata_bytes() Bytes

// Windows only: the time zone and environment.
export extern fn SetLastError(err_code UInt32) Void

export extern fn GetEnvironmentVariableW(
	name ConstPtr[UInt16], buf Ptr[UInt16], size UInt32
) CLastError[UInt32]

export extern fn GetDynamicTimeZoneInformation(out Ptr[UInt8]) UInt32

// Every native of the test domain that Manuscript code calls: the one place these C
// functions are declared.

export extern fn msstd_test_repr[T](value T) String

// Stores a byte of `value` where the compiler cannot see it.
export extern fn msstd_bench_sink[T](value T) Void

// A new, empty capture of standard output for the test runner.
export extern fn msrt_test_capture_new() Int

// Sends the standard output of the running task, and of the tasks and promises it
// starts from now on, to capture `id` (0: standard output).
export extern fn msrt_test_capture_set(id Int) Void

// Returns and clears what capture `id` has collected, or, with `fault`, the encoded
// fault record of the last task under it that faulted ("" when none); taking either
// clears it.
export extern fn msrt_test_capture_read(id Int, fault Bool) String

// Ends capture `id`; later output of its tasks goes to standard output.
export extern fn msrt_test_capture_free(id Int) Void

// The capture the running task's standard output goes to, or 0.
export extern fn msrt_test_capture_current() Int

// Bounds the running task's waits for one test (`on`), or lifts the bound: from
// `MS_TEST_TIMEOUT_NS` from now (unset or 0: no bound) each fails with ETIMEDOUT, as a
// promise timeout does.
export extern fn msrt_test_deadline(on Bool) Void

// A borrowed copy of `text` whose last byte is the last byte of readable memory; the
// next page is unreadable, so a read past the end faults every time.
export extern fn msrt_test_edge_string(text String) String

// Appends `text` to the file at `path` (the test runner's results file), whole.
export extern fn msrt_test_record(path, text String) Void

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
) Ptr[NativeSubprocessRaw]?!

export extern fn ms_process_subprocess_free(handle Ptr[NativeSubprocessRaw]?) Void

export extern fn msstd_process_replace_raw(
	program String, arguments, env_pairs List[String]
) Void!

// A property of the child: `which` is 0, 1 or 2 for a stream id (taken from the child,
// so ask once), SUBPROCESS_PID, or SUBPROCESS_MAX_RESIDENT (0 until the child has
// exited).
export extern fn msstd_process_subprocess_get(
	handle Ptr[NativeSubprocessRaw]?, which Int
) Int

export extern fn msstd_process_subprocess_wait(
	handle Ptr[NativeSubprocessRaw]?, timeout Duration?
) Int!

export extern fn msstd_process_subprocess_signal(
	handle Ptr[NativeSubprocessRaw]?, signal Int
) Void!

export extern fn msstd_process_subprocess_close(handle Ptr[NativeSubprocessRaw]?) Void

export extern fn msstd_process_resource_usage() ResourceUsage!

export extern fn msstd_process_send_signal(pid, signal Int) Void!

export extern fn msstd_process_kill(pid, signal Int) Void!

export extern fn msstd_process_watch_signals(
	signals List[Int], capacity Int?
) Ptr[NativeSignalsRaw]?!

export extern fn ms_process_signal_free(signals Ptr[NativeSignalsRaw]?) Void

export extern fn msstd_process_signal_next(signals Ptr[NativeSignalsRaw]?) Int!

export extern fn msstd_process_signal_close(signals Ptr[NativeSignalsRaw]?) Void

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
