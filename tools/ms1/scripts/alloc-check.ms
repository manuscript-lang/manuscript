// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// Double-free sweep (`ms run tools/ms1/scripts/alloc-check.ms`): runs the plain `test`
// fixtures of tests/lang with the self-hosted compiler (ms1) from a counting-runtime
// distribution (`cmake --preset stats`, target `dist`, unpacked into ALLOC_PREFIX,
// default .artifacts/alloc-check). With MS_ALLOC_LIBC=1 that runtime allocates through
// libc, so a block freed twice aborts at once ("double free", "invalid pointer"), where
// the release allocator corrupts its free list and a test program hangs at exit.
// Fixtures run in groups of 12 like tools/conform/batch.ms. Only a memory-corruption
// report fails the sweep: a fixture ms1 does not compile yet is the conformance check's
// business. Usage: ms run tools/ms1/scripts/alloc-check.ms
import (
	Promise, promise from "@std/concurrency/promise.ms",
	GlobOptions, glob, read_file from "@std/os/fs.ms",
	RunOptions, run, working_directory from "@std/os/process.ms",
	system_info from "@std/os/system.ms",
	seconds from "@std/time.ms",

	env, exe, note from "./lib.ms",
)

group := 12
// Modules whose tests depend on the process, the clock or the network.
solitary := ["@std/os/", "@std/net/", "@std/process", "@std/time", "@std/concurrency/"]
reports := ["double free", "free(): ", "corrupted", "invalid pointer", "malloc(): "]

// Whether `source` is a fixture that records a plain passing `test` run.
fn plain_test(source &String) Bool {
	if not source.contains("conform: phase=test") { return false }
	if not source.contains("expect-exit: 0") { return false }

	for module in solitary {
		if source.contains(module) { return false }
	}
	return true
}

// The fixtures of `dir` (paths relative to the working directory).
fn fixtures(dir &String) List[String] {
	var files = List[String]()

	for f in glob(dir.clone(), GlobOptions(patterns: ["**/*.ms"])).get_or([]) {
		path := f"{dir}/{f.path}"
		bytes := read_file(path.clone()).wait()
		if bytes.is_error() { continue }

		if plain_test(bytes.get().decode_utf8() or "") {
			files.append(path)
		}
	}

	return files
}

// The memory-corruption lines `ms1 test files` printed, or one line for a run that
// timed out (a program hung at exit).
fn sweep(ms1 &String, files &List[String]) List[String] {
	var found = List[String]()
	names := files.join(" ")
	var args = ["test"]
	args.extend(files)

	if out := run(
		ms1.clone(), args,
		RunOptions(timeout: seconds(900), env: {"MS_ALLOC_LIBC": "1"})
	).wait() {
		text := (out.stderr.decode_utf8() or "") + (out.stdout.decode_utf8() or "")
		for line in text.split("\n") {
			for report in reports {
				if line.contains(report) { found.append(f"{names}: {line}") }
			}
		}
	} else {
		found.append(f"{names}: did not finish in 900 seconds")
	}

	return found
}

fn main() Int {
	root := working_directory().get()
	ms1 := env("ALLOC_MS1", f"{root}/.artifacts/alloc-check/bin/ms1{exe()}")
	files := fixtures("tests/lang")
	var groups = List[List[String]]()
	var at = 0

	while at < files.length().to_int_wrapping() {
		end := if at + group < files.length().to_int_wrapping() { at + group } else { files.length().to_int_wrapping() }
		groups.append((at..end).map(i => files[i].clone()))
		at = end
	}

	jobs := system_info().cpu_count
	var failures = List[String]()
	var next = 0

	while next < groups.length().to_int_wrapping() {
		var tasks = List[Promise[List[String]]]()

		for _k in 0..jobs {
			if next >= groups.length().to_int_wrapping() { break }

			ms1_copy := ms1.clone()
			chunk := groups[next].clone()
			tasks.append(promise(() => ok(sweep(ms1_copy, chunk))))
			next += 1
		}

		for task in tasks {
			failures.extend(task.wait().get_or(List[String]()))
		}
	}

	for line in failures {
		note(line)
	}
	note(
		f"alloc-check: {files.length()} fixtures in {groups.length()} groups, {failures.length()} reports"
	)
	return if failures.is_empty() { 0 } else { 1 }
}
