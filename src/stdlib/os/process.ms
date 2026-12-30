// ms: allow_effect ffi
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read

import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	Placement, Promise, PromiseOptions, promise from "@std/concurrency/promise.ms",
	PathLike from "@std/core.ms",
	ReadStream, WriteStream from "@std/io/io.ms",
	env from "@std/os/env.ms",
	access, stat from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	Os, os from "@std/os/system.ms",
	Duration from "@std/time.ms",

	msstd_fs_stat_raw from "@std/internal/abi/fs.ms",
	* as proc_abi from "@std/internal/abi/process.ms",
	SignalWatcher, SubprocessHandle from "@std/internal/abi/types.ms",
	descriptor_read_stream, descriptor_write_stream from "@std/internal/io.ms",
	architecture_of, msstd_system_is_windows,
	os_name_of from "@std/internal/process.ms",
	invalid_input from "@std/internal/runtime/errors.ms",
	has_nul from "@std/internal/text/ascii.ms",
)

// Captured exit status and standard output/error from a completed command.
export type CommandOutput {
	// The child's exit status; 0 conventionally means success. A nonzero status is
	// still an Ok result, and a child ended by a signal reports -1 on Unix.
	exit_code Int
	// Everything the child wrote to standard output, as raw bytes that may not be valid
	// UTF-8.
	stdout Bytes
	// Everything the child wrote to standard error, as raw bytes that may not be valid
	// UTF-8.
	stderr Bytes
	// The child's peak resident set size in bytes, or 0 when the host cannot report it.
	max_resident_bytes UInt
}

// Where a child's standard input, output, or error goes, chosen per stream.
// `spawn("make", [], SpawnOptions(stdout: Stdio.Inherit, stderr: Stdio.Inherit))` lets the
// child's output reach the parent's terminal while stdin stays piped.
export enum Stdio {
	// An OS pipe to the parent, read or written through the Subprocess's stream.
	Pipe
	Inherit  // The parent's own stream, so the child reads or writes it directly.
	Null  // The null device: input is at end of file, output is discarded.
}

// Settings for `run`. Every field has a default, so `RunOptions()` runs the program
// with no input, no output cap, no deadline, the caller's directory and the inherited
// environment.
export type RunOptions {
	// Bytes written to the child's standard input.
	input Bytes = "".to_bytes()
	// Largest total output of both streams in bytes; null sets no cap. More returns
	// EOVERFLOW.
	max_output_bytes UInt?
	// How long the child may run; null waits without limit. Expiry returns ETIMEDOUT.
	timeout Duration?
	// The child's working directory; null inherits the caller's.
	cwd String?
	// Variables added to or replaced in the inherited environment.
	env Map[String, String] = Map[String, String]()
}

// Settings for `spawn`. Every field has a default, so `SpawnOptions()` pipes all three
// streams and inherits the caller's directory and environment.
export type SpawnOptions {
	// Where the child reads standard input.
	stdin Stdio = Stdio.Pipe
	// Where the child writes standard output.
	stdout Stdio = Stdio.Pipe
	// Where the child writes standard error.
	stderr Stdio = Stdio.Pipe
	// The child's working directory; null inherits the caller's.
	cwd String?
	// Variables added to or replaced in the inherited environment.
	env Map[String, String] = Map[String, String]()
}

// The shape of `run` and `spawn`, for code that takes child-process operations as a
// parameter so a test can pass a fake. Programs call the module functions `run` and
// `spawn` directly.
export interface Commands {
	/*
    Starts `program` directly, without a shell, searching the PATH, and waits for it to finish. `arguments` are passed after the program name, `options.input` is written to its standard input, and its output is captured.
    Output beyond `options.max_output_bytes` in total across both streams returns EOVERFLOW, `options.timeout` returns ETIMEDOUT, and in both cases the child's process group is killed. Cancelling the calling task also kills it.
    `options.cwd` is the child's working directory (null inherits the caller's); `options.env` adds or replaces variables on top of the inherited environment, and a name that is empty or holds `=`, or a NUL byte anywhere, returns EINVAL. A `cwd` that does not exist returns ENOENT. Neither touches the caller's own directory or environment, so concurrent tasks can run children in different directories.
    */
	fn run(
		program &String, arguments &List[String], options &RunOptions = RunOptions()
	) CommandOutput!
	// Starts `program` directly, without a shell, searching the PATH, and returns a
	// live Subprocess that its scope closes. `arguments` follow the program name;
	// `options.stdin`, `options.stdout`, and `options.stderr` each choose a pipe (the
	// default), the parent's own stream, or the null device. Returns EINVAL, ENOENT (no
	// such program or working directory), EACCES (not executable), or EIO when it
	// cannot start. Closing the Subprocess, or cancelling the acquiring execution,
	// kills the child's process group.
	// `options.cwd` and `options.env` behave as in `run`.
	fn spawn(
		program &String, arguments &List[String], options &SpawnOptions = SpawnOptions()
	) Subprocess!
}

/*
A long-lived child process with live stdin, stdout, and stderr streams. Closing it
kills the child's process group, joins it, and closes all three streams.
A stream spawned as Stdio.Inherit or Stdio.Null has no pipe: it is already closed, so a read returns end of stream (`null`) and a write returns EBADF.
*/
export opaque type Subprocess {
	// The runtime handle; it is released by `close` and owned by this value.
	raw Ptr[SubprocessHandle]?
}

// Kills the process group, joins the child, kills leftover group members, and
// closes all three streams. Idempotent; scope exit calls it.
fn move Subprocess.close() Void! {
	proc_abi.ms_process_subprocess_free(self.raw)
}

// The child's standard input as a WriteStream; writes block when the pipe is full.
// Closing the stream delivers end-of-input to the child.
fn Subprocess.stdin() WriteStream[Bytes] {
	return descriptor_write_stream(proc_abi.msstd_process_subprocess_get(self.raw, 0))
}

// The child's standard output as a ReadStream over the OS pipe; reads block until
// output or end-of-file, and nothing is buffered without bound.
fn Subprocess.stdout() ReadStream[Bytes] {
	return descriptor_read_stream(proc_abi.msstd_process_subprocess_get(self.raw, 1))
}

// The child's standard error as a ReadStream over the OS pipe, with the same
// blocking and backpressure behavior as stdout.
fn Subprocess.stderr() ReadStream[Bytes] {
	return descriptor_read_stream(proc_abi.msstd_process_subprocess_get(self.raw, 2))
}

// Waits for the child to exit and returns its exit status, or -1 for a child ended by a
// signal on Unix. Returns ETIMEDOUT if `timeout` elapses first, leaving the child
// running.
fn Subprocess.wait(timeout &Duration?) Int! {
	return proc_abi.msstd_process_subprocess_wait(self.raw, timeout)
}

// The child's peak resident set size in bytes, known once `wait` has returned its
// exit status; 0 before that or when the host cannot report it.
fn Subprocess.max_resident_bytes() UInt {
	return proc_abi.msstd_process_subprocess_get(self.raw, 4).to_uint64() or 0
}

// The operating system id of the child, which `kill` and `send_signal` accept.
fn Subprocess.pid() Int {
	return proc_abi.msstd_process_subprocess_get(self.raw, 3)
}

// Sends `signal` to the child's process group, or its job object on Windows, and does
// not wait. The default `Signal.Kill` ends the child at once. Once the child has
// exited it does nothing. A signal the host has no equivalent for returns ENOTSUP;
// see `Signal` for what each one does on each platform.
fn Subprocess.kill(signal Signal = Signal.Kill) Void! {
	return proc_abi.msstd_process_subprocess_signal(self.raw, signal_code(signal))
}

/*
A signal to send to a process with `kill` or `Subprocess.kill`. The names are portable;
each maps to the host's own signal number, which differs between systems.

Linux and macOS deliver the matching POSIX signal. Windows has no signals, so it uses
the closest equivalent, or returns ENOTSUP where there is none:

| Signal | Linux and macOS | Windows |
| --- | --- | --- |
| `Hangup` | SIGHUP | ENOTSUP |
| `Interrupt` | SIGINT | ends the process (Ctrl-Break cannot be aimed at one process, so there is no gentler form) |
| `Quit` | SIGQUIT | ENOTSUP |
| `Terminate` | SIGTERM | ends the process (TerminateProcess) |
| `Kill` | SIGKILL | ends the process (TerminateProcess) |
| `Stop` | SIGSTOP | suspends the process |
| `Continue` | SIGCONT | resumes the process |
| `User1` | SIGUSR1 | ENOTSUP |
| `User2` | SIGUSR2 | ENOTSUP |

`Subprocess.kill` sends to the child's whole process group (POSIX) or job object (Windows)
for the signals that end it. Windows suspends and resumes only the child itself.
*/
export enum Signal {
	Hangup  // The controlling terminal closed; programs often reload their configuration.
	Interrupt  // The user's interrupt request, as Ctrl-C sends.
	Quit  // A request to quit, which may leave a core dump on Unix.
	Terminate  // A polite request to end, which the process may handle or ignore.
	Kill  // Ends the process at once; it cannot be handled or ignored.
	Stop  // Pauses the process until `Continue`; it cannot be handled or ignored.
	Continue  // Resumes a process paused by `Stop`.
	User1  // The first signal whose meaning the receiving program defines.
	User2  // The second signal whose meaning the receiving program defines.
}

// Identity and invocation details for the current process.
export type ProcessInfo {
	// Operating system id of this process.
	pid Int
	// Operating system id of the parent process at the time of the call.
	parent_pid Int
	// Absolute path of the running program file.
	executable String
	// The native argv including argv[0]. `args()` returns the startup arguments without
	// it.
	arguments List[String]
	// Operating system name, such as `linux`, `darwin`, or `windows`.
	os String
	// Processor architecture name, such as `amd64` or `arm64`.
	architecture String
	// Real user id; absent on Windows, where ids are not numeric.
	uid UInt?
	// Real group id; absent on Windows, where ids are not numeric.
	gid UInt?
	// Effective user id used for permission checks; absent on Windows.
	effective_uid UInt?
	// Effective group id used for permission checks; absent on Windows.
	effective_gid UInt?
}

// Which of the process identities `set_identity` changes.
export enum IdentityKind {
	Uid  // The real user id.
	Gid  // The real group id.
	Euid  // The effective user id.
	Egid  // The effective group id.
}

/*
Kernel resource counters for the current process. CPU times are integer microseconds;
max_resident_bytes is bytes; other fields are counts, not durations or byte totals.
Filesystem reads/writes count native block I/O on Unix and I/O operations on Windows.
Unavailable Windows fault/context-switch counters are zero.
*/
export type ResourceUsage {
	// Cumulative CPU time spent running this process's own code, in microseconds.
	user_microseconds UInt
	// Cumulative CPU time the kernel spent on behalf of this process, in microseconds.
	system_microseconds UInt
	// Peak physical memory the process has held at once, in bytes.
	max_resident_bytes UInt
	// Page faults served without disk I/O, as a count.
	minor_faults UInt
	// Page faults that required disk I/O, as a count.
	major_faults UInt
	// Block input operations charged to the process, as a count.
	filesystem_reads UInt
	// Block output operations charged to the process, as a count.
	filesystem_writes UInt
	// Context switches where the process gave up the CPU, such as to wait for I/O, as a
	// count.
	voluntary_switches UInt
	// Context switches where the scheduler preempted the process, as a count.
	involuntary_switches UInt
}

type SignalSource {
	raw Ptr[SignalWatcher]?
}

fn var SignalSource.next() Int?! {
	return ok(proc_abi.msstd_process_signal_next(self.raw)?)
}

// Stops observing signals and wakes a pending read with EBADF.
fn move SignalSource.close() Void! {
	proc_abi.ms_process_signal_free(self.raw)
}

/*
Starts `program` directly, without a shell, searching the PATH, and returns a promise that finishes when it does. `arguments` are passed after the program name, `options.input` is written to its standard input, and its output is captured.
Output beyond `options.max_output_bytes` in total across both streams returns EOVERFLOW, `options.timeout` returns ETIMEDOUT, and in both cases the child's process group is killed. Cancelling the calling task also kills it.
`options.cwd` is the child's working directory (null inherits the caller's); `options.env` adds or replaces variables on top of the inherited environment, and a name that is empty or holds `=`, or a NUL byte anywhere, returns EINVAL. A `cwd` that does not exist returns ENOENT. Neither touches the caller's own directory or environment, so concurrent tasks can run children in different directories.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import run from "@std/os/process.ms"

output := run("echo", ["hi"]).wait()?
print(output.stdout.decode_utf8() or "")
print(output.exit_code)
```
*/
// ms: effect std.process.run
export fn run(
	program &String, arguments &List[String] = [], options &RunOptions = RunOptions()
) Promise[CommandOutput] {
	spec := CommandSpec(
		program: program.clone(), arguments: arguments.clone(),
		cwd: options.cwd.clone(), env: options.env.clone()
	)
	input := options.input.clone()
	max_output := options.max_output_bytes
	timeout := options.timeout.clone()
	return promise(
		() => command_run(spec, input, max_output, timeout),
		options: PromiseOptions(placement: Placement.Here)
	)
}

// Starts `program` directly, without a shell, searching the PATH, and returns a live
// Subprocess that its scope closes. `arguments` follow the program name;
// `options.stdin`, `options.stdout`, and `options.stderr` each choose a pipe (the
// default), the parent's own stream, or the null device. Returns EINVAL, ENOENT (no
// such program or working directory), EACCES (not executable), or EIO when it cannot
// start. Closing the Subprocess, or cancelling the acquiring execution, kills the
// child's process group.
// `options.cwd` and `options.env` behave as in `run`.
// ms: effect std.process.run
export fn spawn(
	program &String, arguments &List[String] = [],
	options &SpawnOptions = SpawnOptions()
) Subprocess! {
	if not command_inputs_valid(program, arguments, options.cwd, options.env) {
		return error(invalid_input())
	}

	raw := enrich_start_error(
		proc_abi.msstd_process_command_spawn_raw(
			program,
			arguments,
			options.stdin,
			options.stdout,
			options.stderr,
			options.cwd,
			not options.env.is_empty(),
			if options.env.is_empty() {
				List[String]()
			} else {
				build_command_env(options.env, true)
			}
		),
		program,
		options.cwd,
	)?
	return ok(Subprocess(raw: raw))
}

/*
Observes the native signal numbers in `signals`: a nonempty list of numbers from 1 through 64, excluding SIGKILL and
SIGSTOP. Other lists return EINVAL. `capacity` is how many signals are buffered while no read waits, from 1 through
1048576; null uses 128. A number in range may still be unsupported by the OS. Observing a signal does not suppress
host cancellation.
Each read yields the next signal number; the stream never ends on its own. Dropping it unregisters the observer.
Use scope-owned `Closeable` resources for shutdown cleanup, since cancellation may prevent code after a read from running.
*/
// ms: effect std.process.signal
export fn watch_signals(signals &List[Int], capacity Int?) ReadStream[Int]! {
	return ok(
		ReadStream[Int](
			SignalSource(
				raw: proc_abi.msstd_process_watch_signals(
					signals, capacity
				)?
			)
		)
	)
}

// Returns the current process title.
// Platforms that cannot read it return ENOTSUP.
// ms: effect std.process.read
export fn title() String! {
	return proc_abi.ms_host_title()
}

// Sets the process title shown by tools such as `ps`. A title with NUL or newline
// returns EINVAL, and platforms that cannot rename a process return ENOTSUP. On Linux
// and macOS a title longer than the program's original command line is cut to fit.
// ms: effect std.process.write
export fn set_title(title &String) Void! {
	if has_nul(title) or title.contains("\n") { return error(invalid_input()) }
	return proc_abi.ms_host_set_title(title)
}

// Replaces the supplementary group list with the groups of `username` from the account
// database plus `gid` first. Requires privilege. A failed user lookup returns EIO, a
// `gid` outside 0 through 2147483647 returns EINVAL, and a lack of privilege returns
// EACCES.
// ms: effect std.process.write
export fn initialize_groups(username &String, gid UInt) Void! {
	if gid > 2147483647 or username.is_empty() or has_nul(username) {
		return error(invalid_input())
	}

	res := proc_abi.ms_os_user_groups(username)
	if res.is_error() and res.err().kind == "ENOENT" {
		return error(Error(f"user: unknown user {username}"))
	}

	var groups = [gid]
	for g in res? {
		if not groups.contains(g) { groups.append(g) }
	}
	return set_groups(groups)
}

// Replaces the running process image with `program` using exactly the given `arguments`
// as argv, where `arguments[0]` is the program name, and exactly the given
// `environment`. On success it never returns.
// `program` is a path, not a PATH lookup. An empty program, an empty argument list, or NUL
// bytes return EINVAL, and exec failures return ENOENT, EACCES, or EIO. ENOTSUP on
// Windows.
// ms: effect std.process.run
export fn replace(
	program &String, arguments &List[String], environment &Map[String, String]
) Void! {
	if msstd_system_is_windows() {
		return proc_abi.msstd_process_replace_raw(program, arguments, List[String]())
	}
	if not command_inputs_valid(program, arguments, null, environment) {
		return error(invalid_input())
	}

	env_pairs := build_command_env(environment, false)
	return enrich_start_error(
		proc_abi.msstd_process_replace_raw(program, arguments, env_pairs), program, null
	)
}

// Returns the process id, parent id, executable path, arguments, platform, and real and
// effective user and group ids. Text that is not valid UTF-8 returns ENOTSUP.
// ms: effect std.process.read
export fn process_info() ProcessInfo! {
	var pid = 0
	var parent_pid = 0
	exe := proc_abi.ms_host_executable_and_pids(pid, parent_pid)?
	bits := proc_abi.msstd_sys_platform_bits()
	arguments := proc_abi.ms_host_args(0)
	var uid = 0
	var gid = 0
	var effective_uid = 0
	var effective_gid = 0
	proc_abi.ms_os_credentials(uid, gid, effective_uid, effective_gid)
	return ok(ProcessInfo(
		pid: pid, parent_pid: parent_pid, executable: exe, arguments: arguments,
		os: os_name_of(bits), architecture: architecture_of(bits), uid: uid.to_uint64(),
		gid: gid.to_uint64(), effective_uid: effective_uid.to_uint64(),
		effective_gid: effective_gid.to_uint64()
	))
}

// Sends `signal`, from 0 through 64, to process `pid`, a signed 32-bit id; other values
// return EINVAL, and the OS decides which signals and permissions are supported.
// Signal 0 only checks that the process exists. On Windows, a positive PID supports
// signal 0 and forced termination with INT, KILL, or TERM. A pid that names no process
// returns ENOENT.
// ms: effect std.process.signal
export fn send_signal(pid, signal Int) Void! {
	return proc_abi.msstd_process_send_signal(pid, signal)
}

// Sends `signal` to process `pid` and does not wait. The default `Signal.Kill` ends the
// process. A positive `pid` names one process; on Linux and macOS a negative one names
// the process group `-pid`. A pid outside the signed 32-bit range returns EINVAL, a pid
// that names no process returns ENOENT, a lack of permission returns EACCES, and a
// signal the host has no equivalent for returns ENOTSUP (see `Signal`). Use
// `send_signal` for a raw signal number, or signal 0 to test that a process exists.
// ms: effect std.process.signal
export fn kill(pid Int, signal Signal = Signal.Kill) Void! {
	return proc_abi.msstd_process_kill(pid, signal_code(signal))
}

// Returns the numeric ids of the supplementary groups of the process.
// Windows returns ENOTSUP.
// ms: effect std.process.read
export fn groups() List[UInt]! {
	return proc_abi.ms_os_groups()
}

// Returns kernel resource counters for this process: CPU times, peak resident size,
// page faults, block I/O, and context switches. Platforms without them return ENOTSUP.
// ms: effect std.process.read
export fn resource_usage() ResourceUsage! {
	return proc_abi.msstd_process_resource_usage()
}

// Sets the real or effective user or group id to `id`, 0..2147483647; other ids return
// EINVAL. Identity changes require OS permission and are ENOTSUP on Windows.
// ms: effect std.process.write
export fn set_identity(kind IdentityKind, id UInt) Void! {
	if id > 2147483647 { return error(invalid_input()) }

	code := match kind {
		Uid => 0
		Gid => 1
		Euid => 2
		Egid => 3
	}

	return proc_abi.ms_os_set_identity(code, id.to_uint32_wrapping())
}

// Replaces the supplementary group list with the given numeric ids, each 0 through
// 2147483647. Requires privilege. Invalid ids return EINVAL, a lack of privilege
// returns EACCES, and Windows returns ENOTSUP.
// ms: effect std.process.write
export fn set_groups(groups &List[UInt]) Void! {
	for g in groups {
		if g > 2147483647 { return error(invalid_input()) }
	}
	return proc_abi.ms_os_set_groups(groups)
}

// Returns the scheduling priority of process `pid` (0 means the calling process) as a
// nice-style value, from -20 for highest to 19 for lowest. Windows maps its priority
// classes onto this range. A pid outside 0 through 2147483647 returns EINVAL, and
// platforms without priorities return ENOTSUP.
// ms: effect std.process.read
export fn get_priority(pid Int) Int! {
	if pid < 0 or pid > 2147483647 { return error(invalid_input()) }
	return proc_abi.ms_host_priority(pid)
}

// Sets the scheduling priority of process `pid` (0 means the calling process) to a
// nice-style value from -20 (highest) through 19 (lowest). A pid outside 0 through
// 2147483647 or a priority outside that range returns EINVAL. Unix uses nice values;
// Windows maps the range to native priority classes.
// ms: effect std.process.write
export fn set_priority(pid, priority Int) Void! {
	if pid < 0 or pid > 2147483647 or priority < -20 or priority > 19 {
		return error(invalid_input())
	}
	return proc_abi.ms_host_set_priority(pid, priority)
}

// The portable number the natives take for `signal`.
fn signal_code(signal Signal) Int {
	return match signal {
		Hangup => 0
		Interrupt => 1
		Quit => 2
		Terminate => 3
		Kill => 4
		Stop => 5
		Continue => 6
		User1 => 7
		User2 => 8
	}
}

// Returns the startup arguments the host supplied, excluding the executable path.
// Each call returns a new list, so changing it affects neither later calls nor the
// native argv.
// ms: effect std.process.read
export fn args() List[String] {
	return proc_abi.ms_host_args(1)
}

// Returns the process's current working directory. An OS failure is returned as an
// `Error`.
// ms: effect std.process.read
export fn working_directory() String! {
	return proc_abi.ms_host_cwd()
}

// Changes the working directory of the whole process, affecting relative paths
// everywhere. A missing path returns ENOENT, a path containing NUL returns EINVAL, and
// a denied path returns EACCES.
// ms: effect std.process.write
export fn change_directory(path &PathLike) Void! {
	text := path.path_text()
	if text.is_empty() or has_nul(text) { return error(invalid_input()) }

	return proc_abi.ms_host_chdir(text)
}

/*
Finds the executable that running `name` would start, or null.
A name containing a path separator is checked without searching PATH. Otherwise each directory of `PATH` is searched in order, skipping empty entries.
Candidates are tried as given, then on Windows with each `PATHEXT` extension (`.COM;.EXE;.BAT;.CMD` when unset); environment variable names are case-insensitive there.
The result is a regular file the process may execute (any regular file on Windows). It is not made absolute or canonical.
Example: `if path := which("git"): print(path)` prints the executable found on this host.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import which from "@std/os/process.ms"

path := which("sh")
if path != null {
    print(path)
}
```
*/
// ms: effect std.env.read
// ms: effect std.fs.read
export fn which(name &String) String? {
	if name == "" { return null }

	windows := os() == Os.Windows
	has_path := name.contains("/") or (windows and name.contains("\\"))
	directories := if has_path { [""] } else { env_list("PATH", windows) }
	extensions := path_extensions(windows)

	for directory in directories {
		if directory == "" and not has_path { continue }

		candidate := if directory == "" {
			name.clone()
		} else {
			lexical_path(directory).join([name.clone()]).text.clone()
		}
		found := runnable_candidate(candidate, extensions, windows)
		if found != null { return found }
	}

	return null
}

// The entries of the path-list variable `key` (`:`-separated, `;` on Windows), looked
// up case-insensitively on Windows; empty when it is unset.
fn env_list(key &String, windows Bool) List[String] {
	val := env(key)
	if val == null { return [] }

	sep := if windows { ";" } else { ":" }
	return val.split(sep).clone()
}

// The extensions tried after the bare name: none off Windows, else `PATHEXT` or its
// default.
fn path_extensions(windows Bool) List[String] {
	if not windows { return [] }

	listed := env_list("PATHEXT", true)
	if listed.is_empty() { return [".COM", ".EXE", ".BAT", ".CMD"] }

	return listed
}

// `candidate` itself, or with an extension, whichever is runnable; null when none is.
fn runnable_candidate(
	candidate &String, extensions &List[String], windows Bool
) String? {
	if runnable(candidate, windows) { return candidate.clone() }

	for extension in extensions {
		if extension == "" { continue }

		full := f"{candidate}{extension}"
		if runnable(full, windows) { return full }
	}

	return null
}

fn runnable(path &String, windows Bool) Bool {
	info := stat(path)
	if info.is_error() or not info.get().is_file() { return false }
	if windows { return true }

	return access(path, 1).is_ok()
}

type CommandSpec {
	program String
	arguments List[String]
	env Map[String, String]
	cwd String?
}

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

fn inherited_pairs(env &Map[String, String]) List[String] {
	var pairs List[String] = []
	win := msstd_system_is_windows()
	var overridden = Map[String, Bool]()
	overridden.reserve(env.length())

	for entry in env {
		key := if win { entry.key.upper() } else { entry.key.clone() }
		overridden[key] = true
	}

	inherited := proc_abi.msstd_process_environment_map()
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

fn command_run(
	spec &CommandSpec, input &Bytes, max_output_bytes UInt?, timeout &Duration?
) CommandOutput! {
	if not command_inputs_valid(spec.program, spec.arguments, spec.cwd, spec.env) {
		return error(invalid_input())
	}

	limit := max_output_bytes or 9223372036854775807
	var timeout_ns = -1
	t := timeout

	if t != null {
		timeout_ns = t.nanos
		if timeout_ns < 0 { return error(invalid_input()) }
	}

	return enrich_start_error(
		proc_abi.msstd_process_command_run_raw(
			spec.program,
			spec.arguments,
			input,
			limit,
			timeout_ns,
			spec.cwd,
			not spec.env.is_empty(),
			if spec.env.is_empty() {
				List[String]()
			} else {
				build_command_env(spec.env, true)
			}
		),
		spec.program,
		spec.cwd,
	)
}
