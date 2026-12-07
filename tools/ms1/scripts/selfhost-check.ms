// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.env.write
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// The self-hosted compiler (ms1) against the conformance corpus
// (`ms run tools/ms1/scripts/selfhost-check.ms`). It builds ms1 with the C ms into an unpacked copy
// of the distribution archive, so ms1 finds the runtime, the LLVM and Cranelift
// libraries and lld beside it, replays the
// `parse`, `check`, `run` and `test` phases and the command fixtures with it, `run` and `test` once for the LLVM
// backend (Release) and once for the Cranelift backend (Debug), through
// tools/conform-run.ms, and compares the fixtures that
// fail with tools/ms1/scripts/selfhost-baseline.txt, which lists, one `<phase> <fixture id>` per
// line, the fixtures ms1 does not pass yet.
//
// A fixture that fails and is not in the baseline is a regression: the tool lists it
// and exits 1. A fixture in the baseline that passes now is progress: the tool lists it
// and exits 0, because some failures depend on timing and the gate must not flake.
// Remove progress from the baseline with `--update`, which rewrites it from this run;
// do that only for fixtures that pass on every run. MS names the C ms (default
// .artifacts/build/ci/src/cli/ms). Usage: ms run tools/ms1/scripts/selfhost-check.ms [-- --update]
import (
	arguments, set_environment, working_directory from "@std/os/env.ms",
	read_file, write_file from "@std/os/fs.ms",
	run from "@std/os/process.ms",

	env, note, run_program, tool_ms from "../../lib.ms",
	build_ms1 from "./selfhost.ms",
)

BASELINE String := "tools/ms1/scripts/selfhost-baseline.txt"

// One replay of the corpus: the phase, and the build type it runs programs with. A
// Release build generates code with LLVM and a Debug build with Cranelift, so `run` and
// `test` are replayed with both and a backend cannot fall behind unseen. `parse` and
// `check` never generate code. The baseline names a Debug replay `<phase>-debug`.
type Pass {
	phase, build_type String
}

fn passes() List[Pass] {
	return [
		Pass(phase: "parse", build_type: "Release"),
		Pass(phase: "check", build_type: "Release"),
		Pass(phase: "run", build_type: "Release"),
		Pass(phase: "run", build_type: "Debug"),
		Pass(phase: "test", build_type: "Release"),
		Pass(phase: "test", build_type: "Debug"),
	]
}

fn Pass.label() String {
	if self.build_type == "Debug" { return f"{self.phase}-debug" }
	return self.phase.clone()
}

// The ids of the fixtures `phase` fails with `ms1`, and the line that counts them.
fn failures(ms, ms1 String, pass Pass) List[String] {
	void set_environment("MS", ms1.clone())
	void set_environment("CONFORM_BUILD_TYPE", pass.build_type.clone())

	phase := pass.phase
	label := pass.label()
	out := run(ms, ["run", "tools/conform-run.ms", "--", "--phase", phase.clone()]).wait()
	if out.is_error() { return [] }

	text := (out.get().stdout.decode_utf8() or "")
	lines := text.split("\n")
	for line in lines {
		if line.starts_with(
			f"{phase}: "
		) { print(f"{label} {line}") }
	}
	return lines.filter(line => line.starts_with("FAIL ")).map(
		line => f"{label} {line.slice(5, line.length())}"
	)
}

// The ids of the command fixtures (tests/commands) ms1 fails, as
// `commands <command>/<name>`.
fn command_failures(ms, ms1 String) List[String] {
	void set_environment("MS", ms1.clone())

	out := run(ms, ["run", "tools/command-fixtures.ms", "--", "check"]).wait()
	if out.is_error() { return [] }

	lines := (out.get().stdout.decode_utf8() or "").split("\n")
	for line in lines {
		if line.starts_with("commands: ") { print(line) }
	}
	return lines.filter(line => line.starts_with("FAIL tests/commands/")).map(
		line => "commands " + line.slice(
			20,
			line.index_of(":") or line.length(),
		)
	)
}

// Whether ms1 passes C structs by value as C does, with both backends: the
// tests/checks/c-abi program against its C file, as `c_abi_run` checks the C ms.
fn c_abi_passes(root, ms1 String) Bool {
	status := run_program(
		"cmake",
		[
			f"-DMS_C={ms1}", f"-DCC={env("CC", "cc")}",
			f"-DSOURCE={root}/tests/checks/c-abi",
			f"-DWORK={root}/.artifacts/selfhost/c-abi", "-P",
			f"{root}/cmake/CAbiRun.cmake"
		],
	)
	return status == 0
}

fn main() Int {
	root := working_directory().get()
	ms := tool_ms(root)
	ms1 := build_ms1(root)
	if ms1.is_empty() { return 1 }

	if not c_abi_passes(root, ms1) {
		note("ms1 passes C structs differently from C: see tests/checks/c-abi")
		return 1
	}

	var failing = List[String]()
	for pass in passes() {
		failing.extend(failures(ms, ms1, pass))
	}
	failing.extend(command_failures(ms, ms1))
	failing = failing.sorted()

	if arguments().contains("--update") {
		void write_file(BASELINE, f"{failing.join("\n")}\n", replace: true).wait().get()
		print(f"wrote {failing.length()} fixtures to {BASELINE}")
		return 0
	}

	known := (read_file(BASELINE).wait().get_or("".to_bytes()).decode_utf8() or "").split(
		"\n"
	)
	regressions := failing.filter(f => not known.contains(f))
	progress := known.filter(k => not k.is_empty() and not failing.contains(k))
	for f in progress {
		print(f"now passing: {f}")
	}
	for f in regressions {
		print(f"REGRESSION: {f}")
	}
	print(
		f"{failing.length()} failing, {regressions.length()} not in the baseline, {progress.length()} now passing"
	)
	if regressions.is_empty() { return 0 }

	note(
		f"ms1 fails fixtures that {BASELINE} does not list: fix the change, or record the failure with a reason"
	)
	return 1
}
