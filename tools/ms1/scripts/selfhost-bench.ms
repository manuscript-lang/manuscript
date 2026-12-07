// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// Interleaved median wall-time and peak-RSS benchmark comparing a self-hosted
// `ms` binary against the C `ms` oracle across representative compiler workloads.
import (
	Flag, FlagKind, command from "@std/cli/command.ms",
	Align, Table from "@std/cli/table.ms",
	StringifyOptions, parse, stringify from "@std/data/json.ms",
	stdout from "@std/io/io.ms",
	arguments, working_directory from "@std/os/env.ms",
	exists, temporary from "@std/os/fs.ms",
	is_absolute, resolve from "@std/os/path.ms",
	RunOptions, run from "@std/os/process.ms",
	monotonic, seconds from "@std/time.ms",

	env, exe, host, note from "../../lib.ms",
)

type BenchOptions {
	target, oracle String
	runs, warmup Int
	workload String
	max_time_ratio, max_rss_ratio Float
	gate Bool
	timeout Int
	json Bool
	llvm, cranelift, lld, runtime_dir String?
}

type WorkloadSpec {
	name String
	args List[String]
}

type Sample {
	wall_ms, max_rss_bytes Int
}

type WorkloadResult {
	name String
	oracle_ms, target_ms Int
	time_ratio Float
	oracle_rss_bytes, target_rss_bytes Int
	rss_ratio Float
	passed Bool
}

type BenchReport {
	oracle, target String
	runs, warmup Int
	max_time_ratio, max_rss_ratio Float
	passed Bool
	workloads List[WorkloadResult]
}

fn path_exists(path String) Bool {
	return exists(path).get_or(false)
}

fn absolutize(path String) String {
	if is_absolute(path) { return path.clone() }

	cwd := working_directory()
	if cwd.is_error() { return path.clone() }

	return resolve(cwd.get(), [path.clone()]).get_or(path.clone())
}

fn first_existing(candidates List[String]) String? {
	for candidate in candidates {
		if not candidate.is_empty() and path_exists(candidate) {
			return candidate.clone()
		}
	}
	return null
}

fn resolve_tool_var(explicit String?, env_name String, fallbacks List[String]) String? {
	if explicit != null and not explicit.is_empty() { return absolutize(explicit) }

	from_env := env(env_name, "")
	if not from_env.is_empty() { return absolutize(from_env) }

	found := first_existing(fallbacks)
	if found != null { return absolutize(found) }

	return null
}

fn shared_lib_name(base String) String {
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

fn build_target_env(options BenchOptions) Map[String, String] {
	var vars = Map[String, String]()
	llvm_path := resolve_tool_var(options.llvm, "MS_LLVM", llvm_fallbacks())
	if llvm_path != null {
		vars.add("MS_LLVM", llvm_path.clone())
	}

	cranelift_path := resolve_tool_var(
		options.cranelift,
		"MS_CRANELIFT",
		[f".artifacts/bootstrap/ms/lib/ms/lib/{shared_lib_name("cranelift")}"],
	)
	if cranelift_path != null {
		vars.add("MS_CRANELIFT", cranelift_path.clone())
	}

	lld_path := resolve_tool_var(
		options.lld,
		"MS_LLD",
		[f".artifacts/bootstrap/ms/lib/ms/bin/lld{exe()}"],
	)
	if lld_path != null {
		vars.add("MS_LLD", lld_path.clone())
	}

	runtime_path := resolve_tool_var(
		options.runtime_dir,
		"MS_RUNTIME_DIR",
		[".artifacts/bootstrap/ms/lib/ms/runtime"],
	)
	if runtime_path != null {
		vars.add("MS_RUNTIME_DIR", runtime_path.clone())
	}
	return vars
}

fn select_workloads(selected, tmp_dir String) List[WorkloadSpec] {
	suffix := exe()
	all := [
		WorkloadSpec("check-compiler", ["check", "tools/ms1/cli/ms.toml"]),
		WorkloadSpec("check-tool", ["check", "tools/repo-check.ms"]),
		WorkloadSpec(
			"build-debug",
			[
				"build", "--build-type", "Debug", "tools/ms1/scripts/gen-abi.ms", "-o",
				f"{tmp_dir}/gen-abi-dbg{suffix}"
			],
		),
		WorkloadSpec(
			"build-release",
			[
				"build", "--build-type", "Release", "tools/ms1/scripts/gen-abi.ms", "-o",
				f"{tmp_dir}/gen-abi-rel{suffix}"
			],
		),
	]
	if selected == "all" { return all }

	for spec in all {
		if spec.name == selected { return [spec.clone()] }
	}
	return []
}

fn tail_text(text String, max_lines Int) String {
	trimmed := text.trim()
	if trimmed.is_empty() { return "" }

	lines := trimmed.split("\n")
	if lines.length() <= max_lines { return trimmed.clone() }
	if tail := lines.slice(lines.length() - max_lines, lines.length()) {
		return tail.join("\n")
	}

	return trimmed.clone()
}

type Payload {
	program String
	args List[String]
	env Map[String, String]
	timeout Int
}

type Measured {
	exit_code, wall_ms, max_rss_bytes Int
	failure, stderr String
}

// Runs one command and reports its wall time and peak memory. This runs in a helper
// process of its own (see `measure_once`): the host reports a child's peak as the
// largest of any child this process has reaped, so only a process that reaped nothing
// else measures one child exactly.
fn measure_here(payload Payload) Measured {
	start := monotonic()
	out := run(
		payload.program,
		payload.args.clone(),
		RunOptions(env: payload.env.clone(), timeout: seconds(payload.timeout)),
	).wait()
	wall_ms := monotonic().difference(start).to_milliseconds()
	if out.is_error() {
		return Measured(0, wall_ms, 0, out.err().message.clone(), "")
	}

	completed := out.get()
	return Measured(
		completed.exit_code,
		wall_ms,
		completed.max_resident_bytes,
		"",
		completed.stderr.decode_utf8() or "",
	)
}

fn measure_once(
	label,
	program String,
	args List[String],
	proc_env Map[String, String],
	timeout_secs Int,
	helper String,
) Sample! {
	payload := Payload(program.clone(), args.clone(), proc_env.clone(), timeout_secs)
	text := stringify(payload, StringifyOptions())?
	var helper_env = Map[String, String]()
	helper_env.add("MS_BENCH_PAYLOAD", text)

	out := run(
		helper,
		["run", "tools/ms1/scripts/selfhost-bench.ms"],
		RunOptions(env: helper_env, timeout: seconds(timeout_secs + 60)),
	).wait()
	if out.is_error() {
		return error(
			Error(
				f"selfhost-bench: {label} ({program}) failed: {out.err().message}"
			)
		)
	}

	helper_out := out.get()

	if helper_out.exit_code != 0 {
		err_tail := tail_text(helper_out.stderr.decode_utf8() or "", 20)
		return error(
			Error(
				f"selfhost-bench: {label} measuring helper failed\n{err_tail}"
			)
		)
	}

	measured := parse[Measured](helper_out.stdout.decode_utf8() or "")?
	if not measured.failure.is_empty() {
		return error(
			Error(
				f"selfhost-bench: {label} ({program}) failed: {measured.failure}"
			)
		)
	}

	if measured.exit_code != 0 {
		err_tail := tail_text(measured.stderr, 20)
		var detail = f"selfhost-bench: {label} ({program}) exited with code {measured.exit_code}"
		if not err_tail.is_empty() { detail += f"\n--- stderr ---\n{err_tail}" }
		return error(Error(detail))
	}

	if host() != "windows" and measured.max_rss_bytes <= 0 {
		return error(
			Error(
				f"selfhost-bench: {label} ({program}) reported non-positive RSS ({measured.max_rss_bytes})"
			)
		)
	}

	return ok(Sample(wall_ms: measured.wall_ms, max_rss_bytes: measured.max_rss_bytes))
}

fn median_int(values List[Int]) Int {
	n := values.length()
	if n == 0 { return 0 }

	var sorted = values.clone()

	for i in 1..n {
		key := sorted[i]
		var j = i - 1

		while j >= 0 and sorted[j] > key {
			sorted[j + 1] = sorted[j]
			j -= 1
		}

		sorted[j + 1] = key
	}

	mid := n / 2
	if n % 2 == 1 { return sorted[mid] }

	return (sorted[mid - 1] + sorted[mid]) / 2
}

fn compute_ratio(target, oracle Int) Float {
	if oracle <= 0 {
		if target <= 0 { return 1.0 }
		return 999.0
	}

	return target.to_float() / oracle.to_float()
}

fn format_mb(bytes Int) String {
	tenths := (bytes * 10 + 524288) / 1048576
	whole := tenths / 10
	frac := tenths % 10
	return f"{whole}.{frac}"
}

fn format_ratio(value Float) String {
	hundredths := (value * 100.0 + 0.5).truncate_to_int() or 0
	whole := hundredths / 100
	frac := hundredths % 100
	if frac < 10 { return f"{whole}.0{frac}x" }

	return f"{whole}.{frac}x"
}

fn run_workload(
	spec WorkloadSpec,
	options BenchOptions,
	oracle_env,
	target_env Map[String, String],
) WorkloadResult! {
	for _unused in 0..options.warmup {
		void measure_once(
			f"{spec.name} warmup oracle",
			options.oracle,
			spec.args,
			oracle_env,
			options.timeout,
			options.oracle,
		)?
		void measure_once(
			f"{spec.name} warmup target",
			options.target,
			spec.args,
			target_env,
			options.timeout,
			options.oracle,
		)?
	}

	var oracle_times = List[Int]()
	var target_times = List[Int]()
	var oracle_rss = List[Int]()
	var target_rss = List[Int]()

	for iter in 0..options.runs {
		if iter % 2 == 0 {
			o := measure_once(
				f"{spec.name} oracle",
				options.oracle,
				spec.args,
				oracle_env,
				options.timeout,
				options.oracle,
			)?
			t := measure_once(
				f"{spec.name} target",
				options.target,
				spec.args,
				target_env,
				options.timeout,
				options.oracle,
			)?
			oracle_times.append(o.wall_ms)
			oracle_rss.append(o.max_rss_bytes)
			target_times.append(t.wall_ms)
			target_rss.append(t.max_rss_bytes)
		} else {
			t := measure_once(
				f"{spec.name} target",
				options.target,
				spec.args,
				target_env,
				options.timeout,
				options.oracle,
			)?
			o := measure_once(
				f"{spec.name} oracle",
				options.oracle,
				spec.args,
				oracle_env,
				options.timeout,
				options.oracle,
			)?
			target_times.append(t.wall_ms)
			target_rss.append(t.max_rss_bytes)
			oracle_times.append(o.wall_ms)
			oracle_rss.append(o.max_rss_bytes)
		}
	}

	o_ms := median_int(oracle_times)
	t_ms := median_int(target_times)
	o_rss := median_int(oracle_rss)
	t_rss := median_int(target_rss)
	t_ratio := compute_ratio(t_ms, o_ms)
	r_ratio := compute_ratio(t_rss, o_rss)
	passed := t_ratio <= options.max_time_ratio and r_ratio <= options.max_rss_ratio
	return ok(
		WorkloadResult(
			name: spec.name.clone(),
			oracle_ms: o_ms,
			target_ms: t_ms,
			time_ratio: t_ratio,
			oracle_rss_bytes: o_rss,
			target_rss_bytes: t_rss,
			rss_ratio: r_ratio,
			passed: passed,
		)
	)
}

fn render_table(report BenchReport) String! {
	var table = Table(
		columns: [
			Align.Left,
			Align.Right,
			Align.Right,
			Align.Right,
			Align.Right,
			Align.Right,
			Align.Right,
			Align.Left,
		]
	)
	table.add(
		[
			"workload", "oracle_ms", "target_ms", "time_ratio", "oracle_rss_mb",
			"target_rss_mb", "rss_ratio", "status"
		]
	)?

	for item in report.workloads {
		label := if item.passed { "PASS" } else { "FAIL" }
		table.add(
			[
				item.name.clone(),
				f"{item.oracle_ms}",
				f"{item.target_ms}",
				format_ratio(item.time_ratio),
				format_mb(item.oracle_rss_bytes),
				format_mb(item.target_rss_bytes),
				format_ratio(item.rss_ratio),
				label.clone(),
			]
		)?
	}

	return ok(table.render())
}

fn validate_options(options BenchOptions) Void! {
	if options.runs < 1 {
		return error(Error(f"selfhost-bench: --runs must be >= 1, got {options.runs}"))
	}
	if options.warmup < 0 {
		return error(
			Error(
				f"selfhost-bench: --warmup must be >= 0, got {options.warmup}"
			)
		)
	}
	if options.timeout < 1 {
		return error(
			Error(
				f"selfhost-bench: --timeout must be >= 1, got {options.timeout}"
			)
		)
	}
	if options.max_time_ratio <= 0.0 {
		return error(
			Error(
				f"selfhost-bench: --max-time-ratio must be > 0, got {options.max_time_ratio}"
			)
		)
	}
	if options.max_rss_ratio <= 0.0 {
		return error(
			Error(
				f"selfhost-bench: --max-rss-ratio must be > 0, got {options.max_rss_ratio}"
			)
		)
	}
	if not path_exists(options.oracle) {
		return error(
			Error(
				f"selfhost-bench: oracle binary not found: {options.oracle}"
			)
		)
	}
	if not path_exists(options.target) {
		return error(
			Error(
				f"selfhost-bench: target binary not found: {options.target}"
			)
		)
	}
}

fn run_bench(options BenchOptions) Int! {
	validate_options(options)?

	tmp := temporary("ms-selfhost-bench-")?
	workloads := select_workloads(options.workload, tmp.path())
	oracle_env := Map[String, String]()
	target_env := build_target_env(options)
	var results = List[WorkloadResult]()
	var all_passed = true

	for spec in workloads {
		res := run_workload(spec, options, oracle_env, target_env)

		if res.is_error() {
			note(res.err().message)
			return ok(1)
		}

		item := res.get()
		if not item.passed { all_passed = false }
		results.append(item.clone())
	}

	report := BenchReport(
		oracle: options.oracle.clone(),
		target: options.target.clone(),
		runs: options.runs,
		warmup: options.warmup,
		max_time_ratio: options.max_time_ratio,
		max_rss_ratio: options.max_rss_ratio,
		passed: all_passed,
		workloads: results,
	)

	if options.json {
		text := stringify(report, StringifyOptions(indent: 2))?
		void stdout().write(text + "\n").get()
	} else {
		void stdout().write(render_table(report)? + "\n").get()
	}

	if options.gate and not all_passed { return ok(1) }

	return ok(0)
}

// The measuring helper: one command, one JSON result on standard output.
fn measure_main(text String) Int {
	parsed := parse[Payload](text)

	if parsed.is_error() {
		note("selfhost-bench: bad measuring payload")
		return 1
	}

	payload := parsed.get()
	result := stringify(measure_here(payload), StringifyOptions())
	if result.is_error() { return 1 }

	void stdout().write(result.get() + "\n").get()
	return 0
}

export fn main() Int {
	payload_text := env("MS_BENCH_PAYLOAD", "")
	if not payload_text.is_empty() { return measure_main(payload_text) }

	cmd := command[BenchOptions](
		name: "selfhost-bench",
		about: "Benchmark self-hosted ms against C ms for wall-time and peak RSS",
		flags: [
			Flag(
				"target",
				FlagKind.String,
				required: true,
				help: "Self-hosted ms binary under test",
			),
			Flag(
				"oracle",
				FlagKind.String,
				default: f".artifacts/bootstrap/ms/bin/ms{exe()}",
				help: "Baseline C ms binary",
			),
			Flag(
				"runs",
				FlagKind.Int,
				default: "5",
				help: "Measured interleaved iterations per workload",
			),
			Flag(
				"warmup",
				FlagKind.Int,
				default: "1",
				help: "Unmeasured warmup runs per binary per workload",
			),
			Flag(
				"workload",
				FlagKind.String,
				default: "all",
				choices: [
					"all", "check-compiler", "check-tool", "build-debug",
					"build-release"
				],
				help: "Workload to run",
			),
			Flag(
				"max-time-ratio",
				FlagKind.Float,
				default: "1.0",
				help: "Budget gate for target/oracle median wall-time ratio",
			),
			Flag(
				"max-rss-ratio",
				FlagKind.Float,
				default: "1.0",
				help: "Budget gate for target/oracle median RSS ratio",
			),
			Flag(
				"gate",
				FlagKind.Bool,
				help: "Exit 1 if any workload exceeds budget ratios",
			),
			Flag(
				"llvm",
				FlagKind.String,
				help: "Override MS_LLVM for --target",
			),
			Flag(
				"cranelift",
				FlagKind.String,
				help: "Override MS_CRANELIFT for --target",
			),
			Flag(
				"lld",
				FlagKind.String,
				help: "Override MS_LLD for --target",
			),
			Flag(
				"runtime-dir",
				FlagKind.String,
				help: "Override MS_RUNTIME_DIR for --target",
			),
			Flag(
				"timeout",
				FlagKind.Int,
				default: "300",
				help: "Per-invocation timeout in seconds",
			),
			Flag(
				"json",
				FlagKind.Bool,
				help: "Emit structured JSON report to stdout",
			),
		],
		run: options => run_bench(options),
	)
	return cmd.execute(arguments())
}
