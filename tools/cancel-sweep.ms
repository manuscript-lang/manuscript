// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.process.run

// Cancellation sweep (`make cancel-sweep`): cancels each test of the e2e fixtures at
// every park (await point) in turn and checks that nothing leaks. It builds the
// counting runtime (`cmake --preset stats`,
// design/proposals/c-runtime-stats-variant.md): with
// `MS_PARK_COUNT=1` a process prints how many parks it made, and `MS_CANCEL_AT_PARK=k`
// makes the k-th one report a cancellation, as if the parking task had been cancelled
// there. Each test runs alone (`--test`), since a file's tests share a process. The
// cancelled test must end with the same live blocks as the uncancelled run (a test
// that leaks without cancellation belongs to `leak-check`). A live-block hit must
// reproduce: it is re-run twice, and live counts the uncancelled run itself shows over
// five runs are not hits. A cancel that ends the process (status 143) prints no counts
// and is not swept, but one killed by a signal is a hit. Arguments name the files to
// sweep, relative to the repository root (default:
// tests/lang/stdlib). SWEEP_MAX_PARKS bounds the parks tried per
// test (default 64). Usage: ms run tools/cancel-sweep.ms [-- files]
import (
	Promise, promise from "@std/concurrency/promise.ms",
	stdout from "@std/io/io.ms",
	arguments, change_directory, working_directory from "@std/os/env.ms",
	GlobOptions, glob, read_file, temporary from "@std/os/fs.ms",
	RunOptions, run from "@std/os/process.ms",
	system_info from "@std/os/system.ms",
	seconds from "@std/time.ms",

	env, tool_ms, use_stats_runtime from "./lib.ms",
)

// One test's counts as the runtime printed them.
type Counted {
	name String
	parks, live Int
	failed Bool
}

// The tests of one `ms test` run with the parks they made and the blocks left live:
// each test prints RUN before it starts, then the runtime prints both counts as it
// ends.
fn counted(text String) List[Counted] {
	var found = List[Counted]()
	var name = ""
	var parks = 0
	var failed = false

	for line in text.split("\n") {
		if line.starts_with("RUN ") {
			name = line.slice(4, line.length())
			parks = 0
			failed = false
		} else if line.starts_with("FAIL ") {
			failed = true

			// A crash prints no counts: report it as a run with no live count.
			if line.contains("terminated by signal") {
				found.append(
					Counted(
						name: name.clone(),
						parks: 0,
						live: -1,
						failed: true,
					)
				)
			}
		} else if line.starts_with("ms-rt parks: ") {
			parks = line.slice(13, line.length()).trim().parse_int() or 0
		} else if line.starts_with("ms-rt live blocks at exit: ") {
			live := line.slice(27, line.length()).trim().parse_int() or 0
			found.append(
				Counted(
					name: name.clone(),
					parks: parks,
					live: live,
					failed: failed,
				)
			)
		}
	}

	return found
}

fn has_tests(source String) Bool {
	return source.starts_with("test \"") or source.contains("\ntest \"")
}

fn test_run(ms, file, filter String, cancel_at, threads Int) List[Counted] {
	var settings = Map[String, String]()
	settings["MS_UNDER_TEST"] = ms.clone()
	settings["MS_PARK_COUNT"] = "1"
	if threads > 0 { settings["MS_THREADS"] = f"{threads}" }
	if cancel_at > 0 { settings["MS_CANCEL_AT_PARK"] = f"{cancel_at}" }

	var arguments = ["test", file.clone(), "--verbose"]
	if filter != "" {
		arguments = arguments.concat(["--test", filter.clone()])
	}
	if out := run(
		ms.clone(),
		arguments,
		RunOptions(timeout: seconds(120), env: settings),
	).wait() {
		return counted(
			(out.stdout.decode_utf8() or "") + (
				out.stderr.decode_utf8()
				or ""
			)
		)
	}

	return List[Counted]()
}

// The names of the tests in `file`, as `ms test --list` prints them.
fn test_names(ms, file String) List[String] {
	var names = List[String]()
	if out := run(
		ms.clone(),
		["test", file.clone(), "--list"],
		RunOptions(timeout: seconds(120)),
	).wait() {
		for line in (out.stdout.decode_utf8() or "").split("\n") {
			if line.contains("::") { names.append(line.clone()) }
		}
	}
	return names
}

// The live count `reproduce` returns for a run that is not a hit.
NORMAL := -2

// What one test's cancelled runs are compared with.
type Baseline {
	file, label, name String
	parks, reference Int
	normal_live List[Int]
}

// The live-block counts the uncancelled run shows on any of five runs: normal for the
// test.
fn normal_counts(ms, file String, base Counted) List[Int] {
	var normal_live = [base.live]
	for repeat in 0..4 {
		for r in test_run(ms.clone(), file.clone(), base.name.clone(), 0, 0) {
			if r.name == base.name { normal_live.append(r.live) }
		}
	}
	return normal_live
}

// Runs the test cancelled at park `k` again, up to twice, while its live count is a
// hit; returns the last live count and whether it is still not normal.
fn reproduce(ms String, base Baseline, k, first Int) Int {
	var live = first
	var bad_live = not base.normal_live.contains(live)
	var tries = 0

	while bad_live and tries < 2 {
		tries += 1

		again := test_run(ms.clone(), base.file.clone(), base.name.clone(), k, 0)
		if again.is_empty() { break }

		live = again[again.length() - 1].live
		bad_live = not base.normal_live.contains(live)
	}

	return if bad_live { live } else { NORMAL }
}

// The report lines of the test cancelled at park `k`: "swept" per run, `leak:` for a
// hit.
fn cancelled_at(ms String, base Baseline, k Int) List[String] {
	var lines = List[String]()

	for hit in test_run(ms.clone(), base.file.clone(), base.name.clone(), k, 0) {
		lines.append("swept")

		where := f"{base.label} \"{hit.name}\" cancelled at park {k} of {base.parks}"

		if hit.live < 0 {
			lines.append(f"leak: {where} crashed with a signal")
			continue
		}

		live := reproduce(ms, base, k, hit.live)
		if live == NORMAL { continue }

		lines.append(
			f"leak: {where} left {live} live blocks (uncancelled run: {base.reference})"
		)
	}

	return lines
}

// One test, cancelled at each of its first `most` parks.
fn sweep_test(ms, root, f, name String, most Int) List[String] {
	var lines = List[String]()
	file := f"{root}/{f}"
	found := test_run(ms.clone(), file.clone(), name.clone(), 0, 0)
	if found.is_empty() or found[0].name != name { return lines }

	first := found[0].clone()
	if first.parks == 0 { return lines }

	last := if first.parks < most { first.parks } else { most }
	base := Baseline(
		file: file.clone(),
		label: f.clone(),
		name: first.name.clone(),
		parks: first.parks,
		reference: first.live,
		normal_live: normal_counts(ms, file.clone(), first.clone()),
	)
	for k in 1..last + 1 { lines.extend(cancelled_at(ms, base, k)) }
	return lines
}

// Sweeps `files`: one line per cancelled run (`swept`), then one `leak:` report per run
// that left live blocks. A file's tests share one process, so each test is counted in a
// run of its own.
fn sweep(ms, root String, files List[String], most Int) List[String] {
	var lines = List[String]()
	for f in files {
		for name in test_names(ms.clone(), f"{root}/{f}") {
			lines.extend(sweep_test(ms, root, f, name, most))
		}
	}
	return lines
}

// The test files to sweep: the arguments, or every stdlib test file with tests.
fn sweep_files() List[String] {
	var files = arguments().map(f => f.clone())
	if not files.is_empty() { return files }

	for f in glob("tests/lang/stdlib", GlobOptions(patterns: ["*.ms"])).get_or([]) {
		path := f"tests/lang/stdlib/{f.path}"
		if has_tests(read_file(path.clone()).wait().get().decode_utf8() or "") {
			files.append(path.clone())
		}
	}

	return files
}

// The number in the environment variable `name`, or `fallback`.
fn env_int(name String, fallback Int) Int {
	return env(name, "").parse_int() or fallback
}

// `files` dealt to `jobs` workers round-robin.
fn deal(files List[String], jobs Int) List[List[String]] {
	return (0..jobs).map(
		worker => (0..files.length()).filter(
			i => i % jobs == worker
		).map(i => files[i].clone())
	)
}

fn main() Int {
	code := use_stats_runtime()
	if code != 0 { return code }

	root := working_directory().get()
	files := sweep_files()
	ms := tool_ms(root.clone())
	scratch := temporary("ms-cancel-").get()
	void change_directory(scratch.path()).get()

	cpus := system_info().cpu_count
	jobs := env_int("LEAK_JOBS", if cpus < 1 { 1 } else { cpus })
	most := env_int("SWEEP_MAX_PARKS", 64)
	var tasks = List[Promise[List[String]]]()

	for chunk in deal(files, if jobs < 1 { 1 } else { jobs }) {
		ms_copy := ms.clone()
		root_copy := root.clone()
		mine := chunk.clone()
		tasks.append(promise(() => ok(sweep(ms_copy, root_copy, mine, most))))
	}

	var swept = 0
	var leaks = 0

	for task in tasks {
		for line in task.wait().get_or(List[String]()) {
			if line == "swept" {
				swept += 1
			} else {
				leaks += 1
				print(f"{line}")
			}
		}
	}

	void change_directory(root).get()
	void (
		stdout()
		.write(f"cancel-sweep: {swept} cancelled runs, {leaks} leaking\n")
		.get()
	)
	if leaks > 0 { return 1 }

	return 0
}
