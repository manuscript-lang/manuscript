// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.process.run

// Copy sweep (`make copy-check`): builds the programs and runs the test fixtures of the
// corpus with
// `MS_COPY_PROBE=1`, which makes the compiler print every copy of a value that owns memory
// (a string, list, record, closure or runtime object) that no written `.clone()` asked
// for. Such a value has one owner and a program duplicates it only through a written
// `.clone()`, which the probe leaves out, so each line is a lowering site to fix; the
// sweep fails while any remain. Arguments name the files to sweep instead. MS names the
// ms that builds the programs (default .artifacts/build/ci/src/cli/ms). Usage: ms run
// tools/copy-check.ms [-- files]
import (
	arguments, working_directory from "@std/os/env.ms",
	GlobOptions, glob, read_file, temporary from "@std/os/fs.ms",
	RunOptions, run from "@std/os/process.ms",
	seconds from "@std/time.ms",

	tool_ms from "./lib.ms",
)

// The probe lines the compiler printed on standard error, without their prefix.
fn copies(text String) List[String] {
	sites := text.split("\n").filter(
		line => line.starts_with("copy-probe\t")
	).map(line => (line.slice(11, line.length()).clone()))
	return sites
}

// The files to sweep: the arguments, else the corpus the sweep covers.
fn files_to_sweep() List[String] {
	var files = arguments().map(f => f.clone())
	if not files.is_empty() { return files }

	for dir in ["tests/lang", "tests/checks/ownership-counts"] {
		for f in glob(dir, GlobOptions(patterns: ["**/*.ms"])).get_or([]) {
			files.append(f"{dir}/{f.path}")
		}
	}
	return files
}

// The ms command that exercises `source`: a build for a program, a test run for a test
// file, none (empty) for anything else.
fn command_for(source, absolute, binary String) List[String] {
	if source.contains("fn main(") {
		return [
			"build",
			absolute.clone(),
			"-o",
			binary.clone(),
			"--build-type",
			"Debug",
		]
	}
	if source.contains("\ntest ") { return ["test", absolute.clone()] }

	return []
}

// What the sweep counted so far.
type Tally {
	swept, total, failing Int
}

// Runs `command` for the file `f` with the probe on and counts what it printed.
fn sweep(
	var tally Tally,
	ms,
	f String,
	command List[String],
	env Map[String, String],
) Void {
	out := run(ms.clone(), command, RunOptions(timeout: seconds(120), env: env.clone())).wait()

	if out.is_error() {
		tally.failing += 1
		print(f"spawn failed: {f}")
		return
	}

	child := out.get()
	tally.swept += 1

	var build_failed = false

	if child.exit_code != 0 {
		build_failed = true
		print(f"build failed: {f} (exit {child.exit_code})")
	}

	sites := copies(child.stderr.decode_utf8() or "")

	if not sites.is_empty() {
		tally.failing += 1
		tally.total += sites.length()
		for site in sites { print(f"copy: {f}\t{site}") }
	} else if build_failed {
		tally.failing += 1
	}
}

fn main() Int {
	root := working_directory().get()
	ms := tool_ms(root.clone())
	scratch := temporary("ms-copy-").get()
	binary := f"{scratch.path()}/program"
	var env = Map[String, String]()
	env.add("MS_COPY_PROBE", "1")

	var tally = Tally(swept: 0, total: 0, failing: 0)

	for f in files_to_sweep() {
		absolute := f"{root}/{f}"
		source := read_file(absolute.clone()).wait().get().decode_utf8() or ""
		command := command_for(source, absolute, binary)
		if command.is_empty() { continue }

		sweep(tally, ms, f, command, env)
	}

	print(
		f"swept {tally.swept} programs, {tally.total} object copies in {tally.failing}"
	)

	if tally.swept == 0 {
		print("no program was built")
		return 1
	}

	if tally.total != 0 or tally.failing != 0 { return 1 }

	return 0
}
