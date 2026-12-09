// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.env.write
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// Leak sweep (`make leak-check`): runs the programs of the conformance corpus that
// finish normally against the counting runtime (`cmake --preset stats`), which prints
// the count of live heap blocks at exit. A correct program frees everything it
// allocated, so any nonzero count is a leak. Faulting and rejected programs print no
// count and are skipped. The `test` blocks of tests/lang run the same way, one count
// per test. Positional arguments name the files to sweep instead; a file with test
// blocks is run with `ms test`. MS names the ms that runs the programs (default
// .artifacts/build/ci/src/cli/ms). --build-type (or LEAK_BUILD_TYPE, default Debug)
// selects Debug, Release, or both.
// Usage: ms run tools/leak-check.ms -- [--build-type Debug|Release|both] [files...]
import (
	Arg, Flag, FlagKind, command from "@std/cli/command.ms",
	Promise, promise from "@std/concurrency/promise.ms",
	arguments, change_directory, working_directory from "@std/os/env.ms",
	GlobOptions, glob, read_file, temporary, write_file from "@std/os/fs.ms",
	RunOptions, run from "@std/os/process.ms",
	system_info from "@std/os/system.ms",
	expect_equal, expect_true from "@std/test/test.ms",
	seconds from "@std/time.ms",

	env, tool_ms, use_stats_runtime from "./lib.ms",
)

type LeakCheckOptions {
	files List[String]
	build_type String?
}

// The live block counts the runtime printed on standard error; a program that starts
// child processes prints one per process, and their sum is what leaked. Empty when none
// was printed.
fn live_blocks(text String) List[Int] {
	var counts = List[Int]()

	for line in text.split("\n") {
		if line.starts_with("ms-rt live blocks at exit: ") {
			n := line.slice(27, line.length()).trim().parse_int()
			if n != null { counts.append(n) }
		}
	}

	return counts
}

// The tests of one `ms test` run that left live blocks, as "name: count" lines: each
// test prints RUN before it starts, and the runtime prints its count as the process
// exits or after the test.
fn leaking_tests(text String) List[String] {
	var leaks = List[String]()
	var current = ""

	for line in text.split("\n") {
		if line.starts_with("RUN ") {
			current = line.slice(4, line.length())
		} else if line.starts_with("ms-rt live blocks at exit: ") {
			n := line.slice(27, line.length()).trim().parse_int() or 0
			if n != 0 { leaks.append(f"{current}: {n}") }
		}
	}

	return leaks
}

fn has_tests(source String) Bool {
	return source.starts_with("test \"") or source.contains("\ntest \"")
}

fn discover_files(dir String) List[String] {
	var files = List[String]()
	var seen = Set[String]()

	for f in glob(dir.clone(), GlobOptions(patterns: ["**/*.ms"])).get_or([]) {
		path := f"{dir}/{f.path}"
		if seen.contains(path) { continue }

		raw_bytes := read_file(path.clone()).wait()
		if raw_bytes.is_error() { continue }

		source := raw_bytes.get().decode_utf8() or ""

		if has_tests(source) or source.contains("fn main") {
			seen.add(path.clone())
			files.append(path)
		}
	}

	return files
}

fn resolve_build_types(explicit String?) List[String]! {
	var raw = (explicit or env("LEAK_BUILD_TYPE", "Debug")).clone()
	if raw.is_empty() { raw = "Debug" }

	return match raw {
		"Debug" => ok(["Debug"])
		"Release" => ok(["Release"])
		"both" => ok(["Debug", "Release"])
		_ => error(
			Error(
				f"invalid build type '{raw}': expected Debug, Release, or both"
			)
		)
	}
}

fn classify_test_output(absolute, build_type, stderr String) List[String] {
	if live_blocks(stderr).is_empty() { return List[String]() }

	var lines = List[String]()
	lines.append("swept")

	found := leaking_tests(stderr)
	if not found.is_empty() {
		lines.append(f"leak: {absolute} ({build_type})\n  {found.join("\n  ")}")
	}
	return lines
}

// A path as an absolute one: those that already are (a leading `/`, or a drive colon)
// stay.
fn absolute_path(root, f String) String {
	if f.starts_with("/") or f.contains(":") { return f.clone() }
	return f"{root}/{f}"
}

// The lines for a file with tests: the leaking tests of one `ms test --verbose` run.
fn sweep_tests(ms, absolute, build_type String) List[String] {
	out := run(
		ms.clone(),
		[
			"test",
			absolute.clone(),
			"--verbose",
			"--build-type",
			build_type.clone(),
		],
		RunOptions(timeout: seconds(600), env: {"MS_UNDER_TEST": ms.clone()}),
	).wait()
	if out.is_error() { return [] }

	stderr := out.get().stderr.decode_utf8() or ""
	return classify_test_output(absolute, build_type, stderr)
}

// The lines for a program: `swept` once it reported its live blocks, then a leak
// report.
fn sweep_program(ms, absolute, build_type String) List[String] {
	out := run(
		ms.clone(),
		["run", absolute.clone(), "--build-type", build_type.clone()],
		RunOptions(timeout: seconds(60)),
	).wait()
	if out.is_error() { return [] }

	counts := live_blocks(out.get().stderr.decode_utf8() or "")
	if counts.is_empty() { return [] }

	var lines = ["swept"]
	total := counts.fold(0, fn(a, b Int) Int => a + b)
	if total != 0 {
		lines.append(f"leak: {absolute} ({build_type}) left {total} live blocks")
	}
	return lines
}

// Sweeps `files` for one `build_type` and returns one line per swept program (`swept`),
// followed by one report per leak that starts with `leak:`.
fn sweep(ms, root, build_type String, files List[String]) List[String] {
	var lines = List[String]()

	for f in files {
		absolute := absolute_path(root, f)
		raw_bytes := read_file(absolute.clone()).wait()
		if raw_bytes.is_error() { continue }

		source := raw_bytes.get().decode_utf8() or ""
		found := if has_tests(source) {
			sweep_tests(ms, absolute, build_type)
		} else {
			sweep_program(ms, absolute, build_type)
		}
		lines.extend(found)
	}

	return lines
}

fn sweep_build_type(ms, root, build_type String, files List[String], jobs Int) Bool {
	// A promise reads its captures until it is dropped, so the chunks outlive the loop
	// that starts them.
	var chunks = List[List[String]]()

	for worker in 0..jobs {
		mine := (0..files.length()).filter(
			i => i % jobs == worker
		).map(i => files[i].clone())
		chunks.append(mine)
	}

	var tasks = List[Promise[List[String]]]()

	for worker in 0..jobs {
		ms_copy := ms.clone()
		root_copy := root.clone()
		bt_copy := build_type.clone()
		chunk := chunks[worker].clone()
		tasks.append(promise(() => ok(sweep(ms_copy, root_copy, bt_copy, chunk))))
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

	print(f"[{build_type}] swept {swept} programs, {leaks} leaking")

	if swept == 0 {
		print(f"[{build_type}] no program reported a live block count")
		return false
	}

	return leaks == 0
}

fn run_leak_check(options LeakCheckOptions) Int! {
	build_types := resolve_build_types(options.build_type)?
	code := use_stats_runtime()
	if code != 0 { return ok(code) }

	root := working_directory().get()
	files := if options.files.is_empty() {
		discover_files("tests/lang")
	} else {
		options.files.clone()
	}
	ms := tool_ms(root.clone())
	scratch := temporary("ms-leak-").get()
	void change_directory(scratch.path()).get()

	// Each program runs in its own process, so the sweep splits across one worker per
	// CPU (LEAK_JOBS overrides). Workers share the scratch directory, which is only the
	// working directory of the child processes.
	var jobs = system_info().cpu_count
	n := env("LEAK_JOBS", "").parse_int()
	if n != null { jobs = n }
	if jobs < 1 { jobs = 1 }

	var all_ok = true
	for build_type in build_types {
		if not sweep_build_type(ms, root, build_type, files, jobs) {
			all_ok = false
		}
	}
	void change_directory(root).get()
	return ok(if all_ok { 0 } else { 1 })
}

fn main() Int {
	cmd := command[LeakCheckOptions](
		name: "leak-check",
		about: "Sweep conformance programs and tests against the counting runtime",
		flags: [
			Flag(
				"build-type",
				FlagKind.String,
				choices: ["Debug", "Release", "both"],
				help: "Build profile to sweep (default: LEAK_BUILD_TYPE or Debug)",
			)
		],
		args: [
			Arg(
				"files",
				required: false,
				rest: true,
				help: "Files to sweep (defaults to all tests/lang/**/*.ms with fn main or test blocks)",
			)
		],
		run: options => run_leak_check(options),
	)
	return cmd.execute(arguments())
}

test "resolve_build_types accepts Debug, Release, both, and rejects invalid" {
	expect_equal(resolve_build_types("Debug").get(), ["Debug"])?
	expect_equal(resolve_build_types("Release").get(), ["Release"])?
	expect_equal(resolve_build_types("both").get(), ["Debug", "Release"])?
	expect_true(resolve_build_types("bogus").is_error())?
}

test "live_blocks and leaking_tests distinguish empty output from leaks" {
	expect_true(live_blocks("").is_empty())?
	expect_true(live_blocks("compile error\n").is_empty())?
	expect_equal(live_blocks("RUN a\nms-rt live blocks at exit: 0\n"), [0])?
	expect_true(leaking_tests("RUN a\nms-rt live blocks at exit: 0\n").is_empty())?
	expect_equal(leaking_tests("RUN a\nms-rt live blocks at exit: 3\n"), ["a: 3"])?
}

test "classify_test_output skips uncounted runs and reports leaks" {
	expect_true(classify_test_output("a.ms", "Debug", "").is_empty())?
	expect_true(classify_test_output("a.ms", "Debug", "compile error\n").is_empty())?
	(
		expect_equal(
			classify_test_output(
				"a.ms",
				"Debug",
				"RUN t\nms-rt live blocks at exit: 0\n",
			),
			["swept"],
		)?
	)
	(
		expect_equal(
			classify_test_output(
				"a.ms",
				"Release",
				"RUN t\nms-rt live blocks at exit: 3\n",
			),
			["swept", "leak: a.ms (Release)\n  t: 3"],
		)?
	)
}

test "discover_files collects both fn main and test files without duplicates" {
	dir := temporary("ms-leak-discover-").get()
	root := dir.path()
	void write_file(f"{root}/main_only.ms", "fn main() {}\n", replace: true).wait().get()
	void write_file(f"{root}/test_only.ms", "test \"a\" {}\n", replace: true).wait().get()
	void write_file(f"{root}/both.ms", "fn main() {}\ntest \"b\" {}\n", replace: true).wait().get()
	void write_file(
		f"{root}/lib_only.ms",
		"fn helper() Int { return 1 }\n",
		replace: true,
	)
		.wait()
		.get()

	files := discover_files(root)
	expect_equal(files.length(), 3)?

	var seen = Set[String]()

	for path in files {
		expect_true(not seen.contains(path))?
		seen.add(path.clone())
	}

	expect_true(seen.contains(f"{root}/main_only.ms"))?
	expect_true(seen.contains(f"{root}/test_only.ms"))?
	expect_true(seen.contains(f"{root}/both.ms"))?
	expect_true(not seen.contains(f"{root}/lib_only.ms"))?
}
