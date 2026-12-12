// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// Reproducible Stage 0 -> ms1 -> ms2 -> ms3 bootstrap driver with SHA-256
// byte-identity fixed-point verification, per-stage timing and peak RSS.
import (
	Bytes from "@std/bytes.ms",
	Flag, FlagKind, command from "@std/cli/command.ms",
	Align, Table from "@std/cli/table.ms",
	HashAlgorithm from "@std/crypto/crypto.ms",
	hex_encode from "@std/data/encoding.ms",
	StringifyOptions, stringify from "@std/data/json.ms",
	stdout from "@std/io/io.ms",
	create_directory, exists, read_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	RunOptions, args, run, working_directory from "@std/os/process.ms",
	monotonic, seconds from "@std/time.ms",

	env, exe, host, note from "./lib.ms",
)

type BootstrapOptions {
	stage0, out_dir, manifest, build_type, llvm_shim, cranelift_shim String
	stages, timeout Int
	json Bool
	llvm, cranelift, lld, runtime_dir String?
}

type StageResult {
	stage Int
	compiler, output String
	wall_ms, max_rss_bytes, size_bytes Int
	sha256 String
}

type BootstrapReport {
	ok, fixed_point Bool
	build_type String
	stages List[StageResult]
}

fn path_exists(path &String) Bool {
	return exists(path).get_or(false)
}

fn absolutize(path &String) String {
	if lexical_path(path).is_absolute() { return path.clone() }

	cwd := working_directory()
	if cwd.is_error() { return path.clone() }

	resolved := lexical_path(cwd.get()).resolve([path.clone()])
	if resolved.is_error() { return path.clone() }

	return resolved.get().text.clone()
}

fn first_existing(candidates &List[String]) String? {
	for candidate in candidates {
		if not candidate.is_empty() and path_exists(candidate) {
			return candidate.clone()
		}
	}
	return null
}

fn resolve_tool_var(
	explicit &String?, env_name &String, fallbacks &List[String]
) String? {
	if explicit != null and not explicit.is_empty() { return absolutize(explicit) }

	from_env := env(env_name, "")
	if not from_env.is_empty() { return absolutize(from_env) }

	found := first_existing(fallbacks)
	if found != null { return absolutize(found) }

	return null
}

fn shared_lib_name(base &String) String {
	os_name := host()
	if os_name == "macos" { return f"lib{base}.dylib" }
	if os_name == "windows" { return f"{base}.dll" }

	return f"lib{base}.so"
}

fn llvm_fallbacks() List[String] {
	bundled := f".artifacts/bootstrap/ms/lib/ms/lib/{shared_lib_name("LLVM")}"
	if host() == "linux" {
		return [bundled, "/usr/lib/llvm-18/lib/libLLVM.so.1"]
	}

	return [bundled]
}

fn build_stage0_env(options &BootstrapOptions) Map[String, String] {
	var vars = Map[String, String]()
	llvm_val := options.llvm
	if llvm_val != null and not llvm_val.is_empty() {
		vars.add("MS_LLVM", llvm_val.clone())
	}

	cranelift_val := options.cranelift
	if cranelift_val != null and not cranelift_val.is_empty() {
		vars.add("MS_CRANELIFT", cranelift_val.clone())
	}

	lld_val := options.lld
	if lld_val != null and not lld_val.is_empty() {
		vars.add("MS_LLD", lld_val.clone())
	}

	runtime_val := options.runtime_dir
	if runtime_val != null and not runtime_val.is_empty() {
		vars.add("MS_RUNTIME_DIR", runtime_val.clone())
	}
	return vars
}

fn build_selfhost_env(options &BootstrapOptions) Map[String, String] {
	var vars = Map[String, String]()
	llvm_path := resolve_tool_var(options.llvm, "MS_LLVM", llvm_fallbacks())
	if llvm_path != null {
		vars.add("MS_LLVM", llvm_path.clone())
	}

	cranelift_path := resolve_tool_var(
		options.cranelift, "MS_CRANELIFT",
		[f".artifacts/bootstrap/ms/lib/ms/lib/{shared_lib_name("cranelift")}"]
	)
	if cranelift_path != null {
		vars.add("MS_CRANELIFT", cranelift_path.clone())
	}

	lld_path := resolve_tool_var(
		options.lld, "MS_LLD", [f".artifacts/bootstrap/ms/lib/ms/bin/lld{exe()}"]
	)
	if lld_path != null {
		vars.add("MS_LLD", lld_path.clone())
	}

	runtime_path := resolve_tool_var(
		options.runtime_dir, "MS_RUNTIME_DIR",
		[".artifacts/bootstrap/ms/lib/ms/runtime"]
	)
	if runtime_path != null {
		vars.add("MS_RUNTIME_DIR", runtime_path.clone())
	}
	return vars
}

fn tail_text(text &String, max_lines Int) String {
	trimmed := text.trim()
	if trimmed.is_empty() { return "" }

	lines := trimmed.split("\n")
	if lines.length().to_int_wrapping() <= max_lines { return trimmed.clone() }
	if tail := lines.slice(
		(lines.length().to_int_wrapping() - max_lines).to_uint64_wrapping(),
		lines.length()
	) {
		return tail.join("\n")
	}

	return trimmed.clone()
}

fn format_mb(bytes Int) String {
	tenths := (bytes * 10 + 524288) / 1048576
	whole := tenths / 10
	frac := tenths % 10
	return f"{whole}.{frac}"
}

fn short_hash(digest &String) String {
	if digest.length() <= 16 { return digest.clone() }
	return digest.slice(0, 16)
}

fn run_stage(
	stage Int, compiler, output &String, options &BootstrapOptions,
	stage_env &Map[String, String]
) StageResult! {
	args := [
		"build", options.manifest.clone(), "--build-type", options.build_type.clone(),
		"-o", output.clone(), "--link", options.llvm_shim.clone(), "--link",
		options.cranelift_shim.clone()
	]
	start := monotonic()
	out := run(
		compiler, args,
		RunOptions(env: stage_env.clone(), timeout: seconds(options.timeout))
	).wait()
	wall_ms := monotonic().difference(start).to_milliseconds()
	if out.is_error() {
		return error(Error(
			f"bootstrap: stage {stage} failed to run {compiler}: {out.err().message}"
		))
	}

	completed := out.get()

	if completed.exit_code != 0 {
		err_tail := tail_text(completed.stderr.decode_utf8() or "", 30)
		out_tail := tail_text(completed.stdout.decode_utf8() or "", 20)
		var detail = f"bootstrap: stage {stage} ({compiler} -> {output}) exited with code {completed.exit_code}"
		if not err_tail.is_empty() { detail += f"\n--- stderr ---\n{err_tail}" }
		if not out_tail.is_empty() { detail += f"\n--- stdout ---\n{out_tail}" }
		return error(Error(detail))
	}

	binary := read_file(output).wait()?
	digest := hex_encode(HashAlgorithm.Sha256.digest(binary))
	return ok(StageResult(
		stage: stage, compiler: compiler.clone(), output: output.clone(),
		wall_ms: wall_ms, max_rss_bytes: completed.max_resident_bytes.to_int_wrapping(),
		size_bytes: binary.length().to_int_wrapping(), sha256: digest
	))
}

fn render_table(report &BootstrapReport) String! {
	var table = Table(
		columns: [Align.Left, Align.Right, Align.Right, Align.Right, Align.Left]
	)
	table.add(["stage", "wall_ms", "peak_rss_mb", "size_mb", "sha256"])?
	for item in report.stages {
		table.add(
			[
				f"ms{item.stage}", f"{item.wall_ms}", format_mb(item.max_rss_bytes),
				format_mb(item.size_bytes), short_hash(item.sha256)
			]
		)?
	}
	return ok(table.render())
}

fn emit_report(report &BootstrapReport, as_json Bool) Void! {
	if as_json {
		text := stringify(report, StringifyOptions(indent: 2))?
		void stdout().write(text + "\n").get()
		return ok()
	}

	void stdout().write(render_table(report)? + "\n").get()

	if report.stages.length() >= 3 {
		if report.fixed_point {
			digest := report.stages[1].sha256.clone()
			void stdout().write(f"FIXED POINT VERIFIED: ms2 == ms3 ({digest})\n").get()
		} else {
			ms2 := report.stages[1]
			ms3 := report.stages[2]
			note(
				f"FIXED POINT MISMATCH:\n"
				+ f"  ms2: {ms2.size_bytes} bytes  sha256={ms2.sha256}\n"
				+ f"  ms3: {ms3.size_bytes} bytes  sha256={ms3.sha256}\n"
				+ differing_ranges(ms2.output, ms3.output)
			)
		}
	}
}

// Lists the first byte ranges where two stage binaries differ, so a mismatch
// names the sections that are not reproducible.
fn differing_ranges(left, right &String) String {
	a := read_file(left).wait().get_or(Bytes([]))
	b := read_file(right).wait().get_or(Bytes([]))
	n := if a.length() < b.length() { a.length() } else { b.length() }
	var text = f"  differing ranges (first 16 of the first {n} bytes):"
	var found = 0
	var i = 0

	while i < n.to_int_wrapping() and found < 16 {
		if a.get(i.to_uint64_wrapping()) == b.get(i.to_uint64_wrapping()) {
			i += 1
			continue
		}

		start := i
		while (
			i < n.to_int_wrapping()
			and a.get(i.to_uint64_wrapping()) != b.get(i.to_uint64_wrapping())
		) {
			i += 1
		}
		text += f"\n    {start}..{i} ({i - start} bytes)"
		found += 1
	}

	return text
}

fn validate_options(options &BootstrapOptions) Void! {
	if options.stages < 1 or options.stages > 3 {
		return error(
			Error(
				f"bootstrap: --stages must be between 1 and 3, got {options.stages}"
			)
		)
	}
	if options.timeout < 1 {
		return error(Error(f"bootstrap: --timeout must be >= 1, got {options.timeout}"))
	}
	if not path_exists(options.stage0) {
		return error(Error(f"bootstrap: stage0 compiler not found: {options.stage0}"))
	}
	if not path_exists(options.manifest) {
		return error(Error(f"bootstrap: manifest not found: {options.manifest}"))
	}
	if not path_exists(options.llvm_shim) {
		return error(
			Error(
				f"bootstrap: LLVM shim archive not found: {options.llvm_shim}"
			)
		)
	}
	if not path_exists(options.cranelift_shim) {
		return error(Error(
			f"bootstrap: Cranelift shim archive not found: {options.cranelift_shim}"
		))
	}
}

fn run_bootstrap(options &BootstrapOptions) Int! {
	validate_options(options)?
	create_directory(options.out_dir, recursive: true)?

	stage0_env := build_stage0_env(options)
	selfhost_env := build_selfhost_env(options)
	suffix := exe()
	var results = List[StageResult]()
	var compiler = options.stage0.clone()

	for stage in 1..(options.stages + 1) {
		// Every stage is named `ms` in its own directory: a Mach-O code signature
		// records the output file name, so differently named stages could never be
		// byte-identical.
		stage_dir := f"{options.out_dir}/ms{stage}"
		create_directory(stage_dir, recursive: true)?

		output := f"{stage_dir}/ms{suffix}"
		stage_env := if stage == 1 { stage0_env.clone() } else { selfhost_env.clone() }
		result := run_stage(stage, compiler, output, options, stage_env)

		if result.is_error() {
			note(result.err().message)
			return ok(1)
		}

		item := result.get()
		results.append(item.clone())
		compiler = item.output.clone()
	}

	var fixed_point = false
	var passed = true

	if results.length() >= 3 {
		ms2 := results[1]
		ms3 := results[2]
		fixed_point = ms2.size_bytes == ms3.size_bytes and ms2.sha256 == ms3.sha256
		passed = fixed_point
	}

	report := BootstrapReport(
		ok: passed, fixed_point: fixed_point, build_type: options.build_type.clone(),
		stages: results
	)
	emit_report(report, options.json)?
	if not passed { return ok(1) }

	return ok(0)
}

export fn main() Int {
	cmd := command[BootstrapOptions](
		name: "bootstrap",
		about: "Build ms1 -> ms2 -> ms3 and verify SHA-256 byte-identical fixed point",
		flags: [
			Flag(
				"stage0", FlagKind.String,
				default: f".artifacts/bootstrap/ms/bin/ms{exe()}",
				help: "Stage 0 compiler binary"
			),
			Flag(
				"out-dir", FlagKind.String, default: ".artifacts/bootstrap-stage",
				help: "Output directory for ms1, ms2, ms3"
			),
			Flag(
				"manifest", FlagKind.String, default: "tools/ms1/cli/ms.toml",
				help: "Compiler manifest to build"
			),
			Flag(
				"build-type", FlagKind.String, default: "Release",
				choices: ["Release", "MinSizeRel", "Debug"], help: "Build profile"
			),
			Flag(
				"llvm-shim", FlagKind.String,
				default: ".artifacts/build/ci/src/compiler/llvm/libms_llvm_shim.a",
				help: "LLVM C shim archive"
			),
			Flag(
				"cranelift-shim",
				FlagKind.String,
				default: ".artifacts/build/ci/src/compiler/emit_cl/libms_cranelift_shim.a",
				help: "Cranelift C shim archive",
			),
			Flag(
				"llvm", FlagKind.String, help: "Override MS_LLVM for self-hosted stages"
			),
			Flag(
				"cranelift", FlagKind.String,
				help: "Override MS_CRANELIFT for self-hosted stages"
			),
			Flag(
				"lld", FlagKind.String, help: "Override MS_LLD for self-hosted stages"
			),
			Flag(
				"runtime-dir", FlagKind.String,
				help: "Override MS_RUNTIME_DIR for self-hosted stages"
			),
			Flag(
				"stages", FlagKind.Int, default: "3",
				help: "Number of stages to build (1..3)"
			),
			Flag(
				"timeout", FlagKind.Int, default: "600",
				help: "Per-stage timeout in seconds"
			),
			Flag(
				"json", FlagKind.Bool, help: "Emit structured JSON summary to stdout"
			),
		],
		run: options => run_bootstrap(options),
	)
	return cmd.execute(args())
}
