// ms: allow_effect std.clock.read
// ms: allow_effect std.process.run

// One child run under a deadline that keeps its evidence. `run` with a timeout kills
// the child and throws its output away, so a hang left nothing to read. This starts the
// child, reads its streams while it runs, and when the deadline passes dumps what every
// process of the child's group is doing (its state, its threads and, where the platform
// has a tool, their stacks) before it kills the group and returns the output written so
// far.
import (
	Bytes from "@std/bytes.ms",
	Promise, PromiseOptions, promise from "@std/concurrency/promise.ms",
	WriteStream from "@std/io/io.ms",
	read_all from "@std/io/streams.ms",
	RunOptions, SpawnOptions, run, spawn from "@std/os/process.ms",
	Os, os from "@std/os/system.ms",
	seconds from "@std/time.ms",
)

// What a watched child left.
export type Watched {
	code Int
	stdout, stderr Bytes
	timed_out Bool
	// What the processes of a timed-out child were doing; empty when it did not time
	// out.
	dump String
}

// The first line of a failure, for the dump of a tool that did not run.
fn failed(what &String, cause &Error) String {
	return f"{what}: {cause.message}\n"
}

// One diagnostic command's output, or why it did not run. Each is bounded so the dump
// itself cannot hang.
fn tool(program &String, arguments &List[String]) String {
	result := run(program, arguments, RunOptions(timeout: seconds(20))).wait()
	if out := result {
		return f"$ {program} {arguments.join(" ")}\n{(out.stdout.decode_utf8() or "")}{(out.stderr.decode_utf8() or "")}"
	}

	return failed(f"$ {program} {arguments.join(" ")}", result.err())
}

// The most processes whose stacks a dump takes: each tool call is bounded, so the dump
// is too.
STACKED UInt := 8

// The rows of a `ps` listing (the command line and the column header first) that belong
// to process group `group` or descend from it: a child that left the group (its own
// `setpgid`, or a detached process) still shows, by its parent. Columns: pid, ppid, pgid.
fn group_rows(listing &String, group Int) List[String] {
	var rows List[String] = []
	var members List[Int] = [group]

	for row in listing.lines() {
		fields := row.fields()

		if fields.length() < 3 {
			rows.append(row.clone())
			continue
		}

		pid := fields[0].parse_int()
		parent := fields[1].parse_int()
		mine := (
			pid != null and parent != null
			and (fields[2].parse_int() == group or members.contains(parent))
		)
		if pid != null and mine {
			members.append(pid)
		}
		if rows.length() < 2 or mine {
			rows.append(row.clone())
		}
	}

	return rows
}

// The process ids on `rows`, the first column of each row after the two heading lines.
fn row_pids(rows &List[String]) List[Int] {
	var pids List[Int] = []

	for at in 2..rows.length() {
		pid := rows[at].fields()[0].parse_int()
		if pid != null and not pids.contains(pid) {
			pids.append(pid)
		}
	}

	return pids
}

// Per process, its stacks: `sample` on macOS (with its open files, which show the pipes
// and the kernel queue it waits on), `gdb` on Linux when installed. A missing tool is
// named in the dump.
fn stacks(pid Int, family Os) String {
	if family == Os.Macos {
		return (
			tool("lsof", ["-p", pid.to_string()])
			+ tool("sample", [pid.to_string(), "2"])
		)
	}
	return tool("gdb", ["-p", pid.to_string(), "-batch", "-ex", "thread apply all bt"])
}

// The state of every process of group `group` (the child leads it): one `ps` row per
// process (per thread on Linux, with the kernel's wait channel), then each process's
// stacks. Best effort and bounded.
fn dump_group(group Int) String {
	family := os()
	if family == Os.Windows {
		return tool("tasklist", ["/v"])
	}

	listing := if family == Os.Linux {
		tool("ps", ["-eLo", "pid,ppid,pgid,lwp,stat,wchan:24,pcpu,etime,args"])
	} else {
		tool("ps", ["-axo", "pid,ppid,pgid,stat,pcpu,etime,command"])
	}
	rows := group_rows(listing, group)
	var text = f"{rows.join("\n")}\n"
	pids := row_pids(rows)
	for at in 0..pids.length().min(STACKED) {
		text += stacks(pids[at], family)
	}
	if pids.length() > STACKED {
		text += f"stacks of the other {pids.length() - STACKED} processes omitted\n"
	}
	return text
}

// Writes `input` to the child's standard input and closes it, so a program that reads
// input sees its end.
fn feed(stdin WriteStream[Bytes], input Bytes) Void! {
	var sink = stdin
	sink.write(input)?
	sink.close()?
}

// What to run: the program, its arguments, directory and environment, and the bytes for
// its standard input.
export type Job {
	program String
	arguments List[String]
	cwd String
	env Map[String, String]
	input Bytes
}

// How long a reader may take to see the end of its stream once the child has exited or
// been killed. A process outside the child's group that keeps the pipe open (a daemon a
// fixture left behind) holds it longer.
GRACE := 10

// The bytes a reader returned, or null when it did not finish within `GRACE` seconds.
fn finished(reader &Promise[Bytes]) Bytes? {
	result := reader.with(options: PromiseOptions(timeout: seconds(GRACE))).wait()
	if value := result {
		return value
	}

	return null
}

// Runs `job` for at most `limit` seconds. A child that outlives it, and a child that
// exits but leaves a process holding its output open, are both reported as timed out,
// with a dump of what the group was doing.
export fn watch(job &Job, limit Int) Watched! {
	child := spawn(
		job.program, job.arguments,
		SpawnOptions(cwd: job.cwd.clone(), env: job.env.clone())
	)?
	writing := promise(() => feed(child.stdin(), job.input.clone()))
	out := promise(() => read_all(child.stdout()))
	err := promise(() => read_all(child.stderr()))
	var code = 0
	var dump = ""
	var timed_out = false
	status := child.wait(seconds(limit))

	if value := status {
		code = value
	} else {
		timed_out = true
		dump = dump_group(child.pid())
		code = 137
		void child.kill()
		void child.wait(seconds(30))
	}

	var stdout = finished(out)
	var stderr = finished(err)

	if stdout == null or stderr == null {
		if not timed_out {
			timed_out = true
			dump = f"the child exited with {code} but a process outside it still holds its output open\n{dump_group(child.pid())}"
			code = 137
		}

		void child.kill()
		if stdout == null {
			stdout = finished(out)
		}
		if stderr == null {
			stderr = finished(err)
		}
	}

	void writing.with(options: PromiseOptions(timeout: seconds(GRACE))).wait()
	return ok(Watched(
		code: code, stdout: stdout or "".to_bytes(), stderr: stderr or "".to_bytes(),
		timed_out: timed_out, dump: dump
	))
}
