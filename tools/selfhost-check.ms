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
// `parse`, `check`, `run` and `test` phases with it, `run` and `test` once for the LLVM
// backend (Release) and once for the Cranelift backend (Debug), through
// tools/conform-run.ms, and compares the fixtures that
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
	ArchiveEntry,
	ArchiveFormat,
	CompressionFormat,
	decompress,
	unpack from "@std/io/archive.ms",
	arguments, set_environment, working_directory from "@std/os/env.ms",
	chmod, create_directory, list, read_file, write_file from "@std/os/fs.ms",
	dirname, join from "@std/os/path.ms",
	run from "@std/os/process.ms",

	env, note, run_program, tool_ms from "./lib.ms",
)

BASELINE String := "tests/selfhost-baseline.txt"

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

// The first file whose name starts with `manuscript-` and ends with `.tar.gz` (or
// `.zip`, which Windows packages) in `dir`.
fn archive_in(dir String) String? {
	listing := list(dir.clone())
	if listing.is_error() { return null }

	for entry in listing.get() {
		name := entry.name
		if not name.starts_with(
			"manuscript-"
		) { continue }
		if name.ends_with(
			".tar.gz"
		) or name.ends_with(
			".zip"
		) { return join([dir.clone(), name.clone()]) }
	}

	return null
}

// The entries of the distribution archive at `archive`.
fn archive_entries(archive String) List[ArchiveEntry]! {
	data := read_file(archive.clone()).wait()?
	if archive.ends_with(".zip") { return unpack(data, ArchiveFormat.Zip) }

	return unpack(decompress(data, CompressionFormat.Gzip)?, ArchiveFormat.Tar)
}

// Unpacks the distribution archive into `dist`, dropping the leading directory of every
// path (`--strip-components=1`), and marks the tools executable.
fn unpack_dist(archive, dist String) Void! {
	for entry in archive_entries(archive.clone())? {
		slash := entry.path.index_of("/")
		if slash == null { continue }

		rel := entry.path.slice(slash + 1, entry.path.length())
		if rel.is_empty() { continue }

		target := join([dist.clone(), rel.clone()])

		if entry.directory {
			create_directory(target.clone(), recursive: true)?
			continue
		}

		create_directory(dirname(target.clone()), recursive: true)?
		write_file(target.clone(), entry.data, replace: true).wait()?
		if rel.starts_with("bin/") or rel.starts_with("lib/ms/bin/") {
			chmod(target.clone(), 0x1ED)?
		}
	}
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

	unpacked := unpack_dist(archive.clone(), dist.clone())

	if unpacked.is_error() {
		note(f"cannot unpack {archive}")
		return ""
	}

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
	ms1 := build_ms1(root, ms)
	if ms1.is_empty() { return 1 }

	if not c_abi_passes(root, ms1) {
		note("ms1 passes C structs differently from C: see tests/checks/c-abi")
		return 1
	}

	var failing = List[String]()
	for pass in passes() {
		failing.extend(failures(ms, ms1, pass))
	}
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
