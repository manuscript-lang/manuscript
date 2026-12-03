// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.env.write
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// The self-hosted compiler (ms1) against the conformance corpus
// (`make selfhost-check`). It builds ms1 with the C ms into an unpacked copy of the
// distribution archive, so ms1 finds the runtime, the LLVM and Cranelift libraries and
// lld beside it, replays the
// `run` and `check` phases with it (tools/conform-run.ms) and compares the fixtures that
// fail with tests/selfhost-baseline.txt, which lists, one `<phase> <fixture id>` per
// line, the fixtures ms1 does not pass yet.
//
// A fixture that fails and is not in the baseline is a regression: the tool lists it
// and exits 1. A fixture in the baseline that passes now is progress: the tool lists it
// and exits 0, because some failures depend on timing and the gate must not flake.
// Remove progress from the baseline with `--update`, which rewrites it from this run;
// do that only for fixtures that pass on every run. MS names the C ms (default
// .artifacts/build/ci/src/cli/ms). Usage: ms run tools/selfhost-check.ms [-- --update]
import (
	arguments, set_environment, working_directory from "@std/os/env.ms",
	create_directory, read_file, write_file from "@std/os/fs.ms",
	run from "@std/os/process.ms",

	note, run_program, tool_ms from "./lib.ms",
)

BASELINE String := "tests/selfhost-baseline.txt"
PHASES List[String] := ["run", "check"]

// The first file whose name starts with `manuscript-` and ends with `.tar.gz` in `dir`.
fn archive_in(dir String) String? {
	out := run("ls", [dir.clone()]).wait()
	if out.is_error() { return null }

	names := (out.get().stdout.decode_utf8() or "").split("\n")
	for name in names {
		if name.starts_with("manuscript-") and name.ends_with(".tar.gz") {
			return f"{dir}/{name}"
		}
	}
	return null
}

// Unpacks the distribution archive and builds ms1 next to its `ms`; returns the path of
// ms1, or an empty string after saying why it could not.
fn build_ms1(root, ms String) String {
	dist := f"{root}/.artifacts/selfhost/dist"
	archive := archive_in(f"{root}/.artifacts/build/ci/dist")

	if archive == null {
		note(
			"no distribution archive: run `cmake --build --preset ci --target dist` first"
		)
		return ""
	}

	void create_directory(dist.clone(), recursive: true)

	unpack := run_program(
		"tar",
		["-xzf", archive.clone(), "-C", dist.clone(), "--strip-components=1"],
	)
	if unpack != 0 { return "" }

	ms1 := f"{dist}/bin/ms1"
	build := run_program(
		ms,
		[
			"build",
			"compiler/cli/ms.toml",
			"-o",
			ms1.clone(),
			"--build-type",
			"Release",
			"--link",
			f"{root}/.artifacts/build/ci/src/compiler/llvm/libms_llvm_shim.a",
			"--link",
			f"{root}/.artifacts/build/ci/src/compiler/emit_cl/libms_cranelift_shim.a",
		],
	)
	if build != 0 { return "" }

	return ms1
}

// The ids of the fixtures `phase` fails with `ms1`, and the line that counts them.
fn failures(ms, ms1, phase String) List[String] {
	void set_environment("MS", ms1.clone())

	out := run(ms, ["run", "tools/conform-run.ms", "--", "--phase", phase.clone()]).wait()
	if out.is_error() { return [] }

	text := (out.get().stdout.decode_utf8() or "")
	lines := text.split("\n")
	for line in lines {
		if line.starts_with(f"{phase}: ") { print(line) }
	}
	return lines.filter(line => line.starts_with("FAIL ")).map(
		line => f"{phase} {line.slice(5, line.length())}"
	)
}

fn main() Int {
	root := working_directory().get()
	ms := tool_ms(root)
	ms1 := build_ms1(root, ms)
	if ms1.is_empty() { return 1 }

	// A fixture that hangs under ms1 is killed with ms1, but the program ms1 started
	// runs in a group of its own and would stay, holding this tool's output open. Their
	// programs are built under one directory so the tool can end them.
	scratch := f"{root}/.artifacts/selfhost/tmp"
	void create_directory(scratch.clone(), recursive: true)
	void set_environment("TMPDIR", scratch.clone())

	var failing = List[String]()
	for phase in PHASES {
		failing.extend(failures(ms, ms1, phase))
	}
	void run("pkill", ["-f", scratch.clone()]).wait()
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
