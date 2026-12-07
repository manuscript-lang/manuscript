// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// The self-hosted compiler's own source (tools/ms1, about a thousand files) as a large
// real build. Times one compiler building it cold (no project cache), again with
// nothing changed, after a change to one leaf file, and after a change to a module that
// many others import, in Debug and Release. With the C `ms` it is the cost of building
// ms1; with ms1 as the compiler it is ms1 building itself. The C shims ms1 calls LLVM
// and Cranelift through are linked in, as tools/ms1/scripts/selfhost.ms does, so the build must
// have been made under .artifacts/build/ci (`cmake --build --preset ci`). Run from the
// repository root: `ms run bench/perf/tools/ms1_build.ms -- [compiler] [samples]`,
// where the compiler defaults to $MS and the samples to 1; the table is the median
// seconds.
import (
	arguments from "@std/os/env.ms",
	remove from "@std/os/fs.ms",

	absolute,
	env,
	fail,
	fixed,
	median,
	ms_binary,
	must,
	now_ns,
	read_text,
	run_in,
	write_text from "./lib.ms",
)

PROJECT String := "tools/ms1/cli/ms.toml"
LEAF String := "tools/ms1/cli/src/version.ms"
SHARED String := "tools/ms1/syntax/src/token.ms"

// Seconds one `compiler build` of the project takes.
fn build(compiler, build_type, output String) Float! {
	shims := ".artifacts/build/ci/src/compiler"
	start := now_ns()
	void must(
		f"{build_type} build",
		run_in(
			".",
			compiler.clone(),
			[
				"build",
				PROJECT.clone(),
				"-o",
				output.clone(),
				"--build-type",
				build_type.clone(),
				"--link",
				absolute(f"{shims}/llvm/libms_llvm_shim.a"),
				"--link",
				absolute(f"{shims}/emit_cl/libms_cranelift_shim.a"),
			],
		),
	)?
	return ok((now_ns() - start).to_float() / 1000000000.0)
}

// One build after appending a function to `file`; the file is restored afterwards.
fn edited(compiler, build_type, output, file String) Float! {
	original := read_text(file)
	write_text(file, original + "\nfn bench_edit_probe() Int {\n\treturn 1\n}\n")

	seconds := build(compiler, build_type, output)
	write_text(file, original)
	return seconds
}

fn sample(compiler, build_type, output String) Result[List[Float], Error] {
	void remove("tools/ms1/.ms-cache", recursive: true)
	void remove("tools/ms1/cli/.ms-cache", recursive: true)

	cold := build(compiler, build_type, output)?
	unchanged := build(compiler, build_type, output)?
	leaf := edited(compiler, build_type, output, LEAF.clone())?
	shared := edited(compiler, build_type, output, SHARED.clone())?
	void build(compiler, build_type, output)?
	return ok([cold, unchanged, leaf, shared])
}

fn main() Int {
	args := arguments()
	compiler := if args.length() > 0 { absolute(args[0]) } else { ms_binary() }
	samples := if args.length() > 1 { args[1].parse_int() or 1 } else { 1 }
	output := absolute(f"{env("TMPDIR", "/tmp")}/ms1-build-bench")
	print(f"compiler: {compiler}")
	print("| build type | cold s | no change s | one leaf file s | one shared file s |")
	print("|---|---:|---:|---:|---:|")

	for build_type in ["Debug", "Release"] {
		var columns = [List[Float](), List[Float](), List[Float](), List[Float]()]

		for _n in 0..samples {
			row := sample(compiler, build_type, output)
			if row.is_error() { return fail(f"{row.err()}") }

			for i in 0..4 {
				columns[i].append(row.get()[i])
			}
		}

		print(
			f"| {build_type} | {fixed(median(columns[0]), 1)} | {fixed(median(columns[1]), 1)} | {fixed(median(columns[2]), 1)} | {fixed(median(columns[3]), 1)} |"
		)
	}

	return 0
}
