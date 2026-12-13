// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run

// Instruction-count gate (`make perf-counts`): builds the small suite and guard
// programs, runs each under callgrind and compares the instructions it executed with
// the committed numbers in bench/perf/counts.txt. Instruction counts do not depend on
// machine load, so a few percent is a real change, unlike a wall-clock time on a shared
// runner. A count more than BOUND percent above the committed one fails (default 3); a
// count that fell by more than BOUND percent is reported so the file can be refreshed.
// `-- --update` rewrites the file with the measured counts. MS names the ms to measure
// (default .artifacts/build/ci/src/cli/ms); PERF_COUNTS_BOUND overrides the bound;
// PERF_COUNTS_OUT names a file that receives the measured counts, gate or no gate.
// The numbers depend on the build and the machine, so the committed file is refreshed
// from the nightly job's `perf-counts` artifact, never from a developer machine.
// Needs valgrind on the PATH. Usage: ms run tools/perf-counts.ms [-- --update]
import (
	stdout from "@std/io/io.ms",
	read_file, temporary, write_file from "@std/os/fs.ms",
	RunOptions, args, run, working_directory from "@std/os/process.ms",
	seconds from "@std/time.ms",

	env, tool_ms from "./lib.ms",
)

// Programs of bench/perf/suite measured, one per area that a change to generated code,
// the runtime or the strings library would move.
PROGRAMS := ["interp", "strings", "lz", "graph"]
// Small programs of bench/perf/guards, one per recent speed fix (signature tables,
// regex prefilter, image codecs, fused chains, map probes, scope-end close, string
// append, a string appended in a loop after a split, a search loop behind a wrapper).
// Each is counted as `guard-<name>`.
GUARDS := [
	"crypto", "regex", "image", "chains", "maps", "cleanup", "resultvar", "csvcells",
	"mapinsert", "http-request", "splitfirst", "splitbuf", "findshort", "append",
	"strcmp", "iterchain", "append-lines", "wrapped-loop"
]
// Guards built with ReleaseFast: the loop shape they hold only exists without the
// checks.
RELEASE_FAST := ["guard-wrapped-loop"]
// Guards that take their own path as the argument (they start themselves as a child,
// which valgrind does not follow, so only the part under test is counted).
SELF_PATH := ["guard-http-request", "guard-http-request-small"]
// Guards that are another shape of a guard above: name, source directory, argument
// naming the shape.
SHAPES := [["http-request-small", "http-request", "small"]]
// Counts held to 1 percent instead of the default: most of their instructions are the
// per-request path itself, which a few hundred more instructions per request would
// otherwise hide.
TIGHT := ["guard-http-request", "guard-http-request-small"]
COUNTS := "bench/perf/counts.txt"

fn say(text &String) Void {
	void stdout().write(text.clone()).get()
}

// The count callgrind printed for the process it started, or -1. Valgrind prefixes each
// line with `==pid==`. A program that forks a child (the http-request guards) also
// reports the child's count, and the child exits first: the count wanted is the one of
// the process valgrind started, the first to print.
fn collected(report &String) Int {
	lines := report.split("\n")
	var prefix = ""

	for line in lines {
		if line.contains("Callgrind, a call-graph") {
			prefix = line.slice(0, line.index_of("== ") or 0)
			break
		}
	}

	for line in lines {
		at := line.index_of("Collected : ")

		if at != null and line.starts_with(prefix) {
			digits := line.slice(at + 12, line.length()).trim()
			return digits.parse_int() or (-1)
		}
	}

	return -1
}

// Instructions `program` executed under callgrind, or -1 when it did not run.
fn count(program, out_file &String, own_path Bool, shape &String) Int {
	var command = [
		"--tool=callgrind", f"--callgrind-out-file={out_file}", program.clone()
	]
	if own_path { command.append(program.clone()) }
	if shape != "" { command.append(shape.clone()) }

	// The HTTP request guards serve with one worker.
	var options = RunOptions(timeout: seconds(600))
	if own_path { options.env = {"MS_THREADS": "1"} }

	out := run("valgrind", command, options).wait()
	if out.is_error() or out.get().exit_code != 0 { return -1 }

	return collected(out.get().stderr.decode_utf8() or "")
}

// The committed counts: one `name instructions` pair per line.
fn committed(path &String) Map[String, Int] {
	var known = Map[String, Int]()
	text := read_file(path).wait().get_or("".to_bytes()).decode_utf8() or ""

	for line in text.split("\n") {
		parts := line.trim().split(" ")
		if parts.length() != 2 or parts[0].starts_with("#") { continue }

		known[parts[0].clone()] = parts[1].parse_int() or 0
	}

	return known
}

// Every program to count: name, source file, shape argument.
fn targets(root &String) List[List[String]] {
	var all List[List[String]] = PROGRAMS.map(
		name => [name.clone(), f"{root}/bench/perf/suite/{name}/main.ms", ""]
	)
	all.extend(GUARDS.map(
		name => [
			f"guard-{name}", f"{root}/bench/perf/guards/{name}/main.ms", ""
		]
	))
	all.extend(SHAPES.map(
		shape => [
			f"guard-{shape[0]}", f"{root}/bench/perf/guards/{shape[1]}/main.ms",
			shape[2].clone()
		]
	))
	return all
}

// What the run has found so far.
type Gate {
	failures Int
	report String
	update Bool
	bound Int
}

// Compares `now` with the committed count of `name`, printing the verdict.
fn compare(var gate &Gate, name &String, now, before Int) Void {
	if before == 0 {
		say(f"{name}: {now} (no committed count)\n")
		if not gate.update { gate.failures += 1 }
		return
	}

	limit := if TIGHT.contains(name) { 1 } else { gate.bound }
	tenths := (now - before) * 1000 / before
	say(f"{name}: {now} against {before} ({tenths / 10}.{tenths.abs() % 10}%)\n")

	if tenths > limit * 10 {
		gate.failures += 1
		say(
			f"fail: {name} executes more than {limit}% more instructions than the committed count; find the change that made it slower, or refresh {COUNTS} when the cost is deliberate\n"
		)
	} else if tenths < -limit * 10 {
		say(f"note: {name} got faster; refresh {COUNTS} with --update\n")
	}
}

// Builds and counts one target, then compares it.
fn check_target(
	var gate &Gate, ms, scratch &String, target &List[String], known &Map[String, Int]
) Void {
	name := target[0].clone()
	binary := f"{scratch}/{name}"
	var build_args = ["build", target[1].clone(), "-o", binary.clone()]
	if RELEASE_FAST.contains(name) {
		build_args.extend(["--build-type", "ReleaseFast"])
	}

	built := run(ms.clone(), build_args, RunOptions(timeout: seconds(600))).wait()

	if built.is_error() or built.get().exit_code != 0 {
		say(f"fail: {name} did not build\n")
		gate.failures += 1
		return
	}

	now := count(
		binary.clone(), f"{scratch}/{name}.out", SELF_PATH.contains(name),
		target[2].clone()
	)

	if now < 0 {
		say(f"fail: {name} did not run under valgrind\n")
		gate.failures += 1
		return
	}

	gate.report += f"{name} {now}\n"
	compare(gate, name, now, known.get_or(name, 0))
}

fn main() Int {
	root := working_directory().get()
	ms := tool_ms(root.clone())
	update := args().contains("--update")
	path := f"{root}/{COUNTS}"
	known := committed(path.clone())
	scratch := temporary("ms-perf-counts-").get()
	var gate = Gate(
		failures: 0,
		report: "# Instructions executed under callgrind by `make perf-counts`; refresh with `ms run tools/perf-counts.ms -- --update`.\n",
		update: update,
		bound: env("PERF_COUNTS_BOUND", "3").parse_int() or 3,
	)
	for target in targets(root.clone()) {
		check_target(gate, ms.clone(), scratch.path(), target, known)
	}

	// The CI nightly keeps what it measured, whether or not the gate passed, as the
	// canonical numbers to refresh the committed file from.
	measured := env("PERF_COUNTS_OUT", "")
	if measured != "" {
		void write_file(measured, gate.report.clone(), true).wait().get()
	}

	if update {
		void write_file(path, gate.report.clone(), true).wait().get()
		say(f"wrote {COUNTS}\n")
		return 0
	}

	if gate.failures > 0 { return 1 }

	return 0
}
