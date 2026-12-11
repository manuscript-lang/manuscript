// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.console.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// Ownership count gate (`make count-check`): runs the programs of
// tests/checks/ownership-counts in Debug and Release against the counting runtime
// (`cmake --preset stats`) and compares what they report with the `// expect-debug:`
// and
// `// expect-release:` headers (`key=value` pairs from the runtime's "ms-rt counts:" line; absent keys are not checked)
// and `// expect-stdout:` lines (the program's stdout, in order, on both). Cleanup
// order is the stdout lines. A fixture must exit successfully before its counts or
// output can satisfy the gate. The counts start when the program's `main` begins, so
// the runtime's own start-up records are not in them. A change may not raise a count
// without a stated reason; update the header in the same change. MS names the ms that
// runs the programs (default .artifacts/build/ci/src/cli/ms). Usage: ms run
// tools/count-check.ms [-- files]
import (
	Promise, promise from "@std/concurrency/promise.ms",
	stdout from "@std/io/io.ms",
	arguments,
	change_directory,
	set_environment,
	working_directory from "@std/os/env.ms",
	GlobOptions, glob, read_file, temporary from "@std/os/fs.ms",
	CommandOutput, run from "@std/os/process.ms",
	system_info from "@std/os/system.ms",

	tool_ms, use_stats_runtime from "./lib.ms",
)

// The text after `prefix` on every line that starts with it.
fn after(text, prefix &String) List[String] {
	found := text.split("\n").filter(line => line.starts_with(prefix)).map(
		line => (line.slice(prefix.length(), line.length()).clone())
	)
	return found
}

// What the gate counted so far.
type Tally {
	checked, failures Int
}

fn say(text String) Void {
	void stdout().write(text)
}

// The fixtures to check: the arguments, else every program of the counts directory.
fn fixtures() List[String] {
	var files = arguments().map(f => f.clone())
	if not files.is_empty() { return files }

	for f in glob("tests/checks/ownership-counts", GlobOptions(patterns: ["*.ms"])).get_or(
		[]
	) {
		files.append(f"tests/checks/ownership-counts/{f.path}")
	}
	return files
}

// The `key=value` pairs of the `// expect-<build>:` headers of `source` that the
// runtime's counts line `counts` lacks.
fn check_counts(var tally &Tally, f, build, source, counts &String) Void {
	have := counts.split(" ")

	for header in after(source, f"// expect-{build}: ") {
		for pair in header.split(" ") {
			if pair == "" { continue }

			tally.checked += 1
			if have.contains(pair) { continue }

			tally.failures += 1
			say(f"count: {f} ({build}) wants {pair}; runtime reported: {counts}\n")
		}
	}
}

// One fixture to run: the ms, the file `f` below the repository and its text.
type Case {
	ms, path, f, source String
}

// The problem of a fixture run that is not a clean exit, or empty: the run did not
// start, or it exited nonzero.
fn failed_run(case &Case, build &String, ran &CommandOutput!) String {
	if ran.is_error() {
		cause := ran.err().message.clone()
		return f"run: {case.f} ({build}) could not run {case.ms}: {cause}; check MS and the fixture's process/output limits\n"
	}

	child := ran.get()
	if child.exit_code == 0 { return "" }

	err := child.stderr.decode_utf8() or ""
	return f"exit: {case.f} ({build}) exited {child.exit_code}; fix the fixture failure\n{err}"
}

// The checks on what a clean run printed: no live blocks, the expected counts and
// stdout.
fn check_output(
	var tally &Tally, case &Case, build &String, child &CommandOutput
) Void {
	out := child.stdout.decode_utf8() or ""
	err := child.stderr.decode_utf8() or ""
	counts := after(err, "ms-rt counts: ")
	live := after(err, "ms-rt live blocks at exit: ")

	if live.is_empty() or live[0] != "0" {
		tally.failures += 1

		shown := if not live.is_empty() { live[0].clone() } else { "an unreported number of" }
		print(f"leak: {case.f} ({build}) left {shown} live blocks")
	}

	check_counts(
		tally, case.f, build, case.source,
		if counts.is_empty() { "" } else { counts[0].clone() }
	)

	expected_out := after(case.source, "// expect-stdout: ")
	if expected_out.is_empty() { return }

	tally.checked += 1

	if out.trim_end() != expected_out.join("\n") {
		tally.failures += 1
		print(f"stdout: {case.f} ({build}) differs:\n{out}")
	}
}

// One fixture in one build: it must exit zero, leak nothing and meet its headers.
fn check_build(var tally &Tally, case &Case, build &String) Void {
	ran := run(
		case.ms.clone(), ["run", case.path.clone(), "--build-type", build.clone()]
	).wait()
	tally.checked += 1

	why := failed_run(case, build, ran)

	if why != "" {
		tally.failures += 1
		say(why)
		return
	}

	check_output(tally, case, build, ran.get())
}

// Runs `cases[at]` in build `builds[at]`, in order; returns how many expectations it
// checked and how many failed.
fn run_cases(cases &List[Case], builds &List[String]) List[Int] {
	var tally = Tally(checked: 0, failures: 0)
	for at in 0..cases.length() {
		check_build(tally, cases[at], builds[at])
	}
	return [tally.checked, tally.failures]
}

// Runs every fixture in both builds on as many workers as there are processors; the
// totals.
fn run_all(root &String, files &List[String], ms &String) Tally {
	// The fixtures are independent programs, so as many run at once as there are
	// logical processors (at most 8): one worker takes every `jobs`th case. A promise
	// reads its captures until it is dropped, so each worker's cases outlive the loop
	// that starts it.
	var jobs = system_info().cpu_count
	if jobs > 8 { jobs = 8 }
	if jobs < 1 { jobs = 1 }

	var cases = List[Case]()
	var builds = List[String]()

	for f in files {
		source := read_file(f"{root}/{f}").wait().get().decode_utf8() or ""

		for build in ["debug", "release"] {
			cases.append(Case(
				ms: ms.clone(), path: f"{root}/{f}", f: f.clone(),
				source: source.clone()
			))
			builds.append(build.clone())
		}
	}

	var workers = List[Promise[List[Int]]]()

	for worker in 0..jobs {
		mine := (0..cases.length()).filter(at => at % jobs == worker).map(
			at => cases[at].clone()
		)
		kinds := (0..cases.length()).filter(at => at % jobs == worker).map(
			at => builds[at].clone()
		)
		workers.append(promise(() => ok(run_cases(mine, kinds))))
	}

	var tally = Tally(checked: 0, failures: 0)

	for worker in workers {
		counted := worker.wait().get_or([0, 1])
		tally.checked += counted[0]
		tally.failures += counted[1]
	}

	return tally
}

fn main() Int {
	code := use_stats_runtime()
	if code != 0 { return code }

	// The runtime keeps per-worker tables, and a worker starts only when no isolate is
	// idle, so with more than one isolate the block count depends on thread timing (30
	// or 32 for promise_wrapper_closure on 4 cores). One isolate runs every promise on
	// the main one: the same counts on every machine and every run.
	void set_environment("MS_THREADS", "1").get()

	root := working_directory().get()
	files := fixtures()
	ms := tool_ms(root.clone())
	scratch := temporary("ms-counts-").get()
	void change_directory(scratch.path()).get()

	tally := run_all(root, files, ms)
	void change_directory(root).get()
	print(f"checked {tally.checked} expectations, {tally.failures} failing")

	if tally.checked == 0 {
		print("no expectations ran")
		return 1
	}

	if tally.failures > 0 { return 1 }

	return 0
}
