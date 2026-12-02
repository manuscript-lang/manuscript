// ms: allow_effect ffi
// ms: allow_effect std.clock.read
// ms: allow_effect std.console.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.env.write
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// `ms1`: self-hosted Manuscript compiler CLI (Stage 1a vertical slice).
import (
	Arg, Command, Flag, FlagKind, command from "@std/cli/command.ms",
	stderr, stdout from "@std/io/io.ms",
	arguments from "@std/os/env.ms",
	canonicalize,
	read_file,
	remove,
	temporary_directory,
	write_file from "@std/os/fs.ms",
	dirname from "@std/os/path.ms",
	RunOptions, run from "@std/os/process.ms",
	Os, os, system_info from "@std/os/system.ms",
	host_tree, walk from "@std/os/tree.ms",

	check_command from "./check_command.ms",
	check_file_report, json_escape from "./check_file.ms",
	fmt_command from "./fmt_command.ms",
	init_command from "./init_command.ms",
	discover, use_installed_stdlib from "./layout.ms",
	MS_VERSION from "./version.ms",
	emit_llvm_ir from "@emit/emit_llvm.ms",
	compile_llvm_ir from "@emit/llvm_ffi.ms",
	emit_cranelift_object_with_debug from "@emit_cl/emit_cl.ms",
	check_ast from "@hir/check.ms",
	check_project_hir, check_project_hir_tests from "@hir/check_project.ms",
	HirModule from "@hir/hir.ms",
	check_workspace from "@hir/workspace.ms",
	link_objects, runtime_link_args from "@link/link.ms",
	lsp_command from "@lsp/command.ms",
	lower_hir from "@mir/lower.ms",
	print_mir from "@mir/print.ms",
	verify_mir from "@mir/verify.ms",
	optimize_mir from "@opt/opt.ms",
	check_ownership from "@own/check.ms",
	load_project, load_project_with_tests from "@project/loader.ms",
	parse from "@syntax/parser.ms",
)

fn note(msg String) Void {
	void stderr().write(f"{msg}\n").get()
}

fn host_triple() String {
	arch := system_info().architecture
	fam := os()
	cpu := if arch == "arm64" { "aarch64" } else { "x86_64" }
	if fam == Os.Macos { return f"{cpu}-apple-darwin" }
	if fam == Os.Windows { return f"{cpu}-pc-windows-gnu" }

	return f"{cpu}-unknown-linux-gnu"
}

fn read_source(path String) String! {
	raw := read_file(path).wait()?
	return ok(ok_or(raw.decode_utf8(), Error(f"invalid UTF-8 in {path}"))?)
}

// Prints the lowered program: `mir`, `ir` (LLVM IR) or `check`; to `out_file` when it
// is not empty. `opt` runs the optimizer first, so the text is what the back end
// receives; `tests` lowers the test executable instead of main.
fn compile_to_object(
	path String,
	opt Bool,
	emit_kind String,
	tests Bool,
	out_file String,
) Int {
	hir_res := load_hir_for(path, tests)

	if hir_res.is_error() {
		note(hir_res.err().message)
		return 1
	}

	hir := hir_res.get()

	if not hir.diags.is_empty() {
		for d in hir.diags {
			note(f"{path}:{d.span.start}: {d.phase}: {d.message}")
		}
		return 1
	}

	own := check_ownership(hir)

	if not own.diags.is_empty() {
		for d in own.diags {
			note(f"{path}:{d.span.start}: {d.phase}: {d.message}")
		}
		return 1
	}

	if emit_kind == "check" {
		print(f"Checked {path}")
		return 0
	}

	var mir = lower_hir(hir)

	if opt {
		opt_res := optimize_mir(mir)

		if opt_res.is_error() {
			note(opt_res.err().message)
			return 1
		}

		mir = opt_res.get()
	}

	verrs := verify_mir(mir)

	if not verrs.is_empty() {
		for e in verrs {
			note(f"internal mir verify error: {e}")
		}
		return 1
	}

	text := if emit_kind == "mir" { print_mir(mir) } else { emit_llvm_ir(mir) }

	if out_file == "" {
		print(text)
		return 0
	}

	written := write_file(out_file, f"{text}\n", replace: true).wait()

	if written.is_error() {
		note(written.err().message)
		return 1
	}

	return 0
}

type LoadedUnit {
	hir HirModule
	dwarf_dir String
	file_paths List[String]
	file_sources List[String]
}

fn load_unit_for(path String) LoadedUnit! {
	if path != "/dev/stdin" {
		graph := load_project(path)?

		if not graph.diags.is_empty() {
			for d in graph.diags { note(d) }
			return error(Error("project load failed"))
		}

		var max_id = 0

		for m in graph.modules {
			mid := m.id.to_int()
			if mid > max_id { max_id = mid }
		}

		n := if graph.modules.is_empty() { 0 } else { max_id + 1 }
		var file_paths = [""].repeated(n)
		var file_sources = [""].repeated(n)

		for m in graph.modules {
			mid := m.id.to_int()
			file_paths[mid] = m.path.clone()
			file_sources[mid] = m.source.clone()
		}

		dir := if not graph.modules.is_empty() {
			dirname(graph.modules[0].path)
		} else {
			dirname(path)
		}
		return ok(
			LoadedUnit(
				hir: check_project_hir(graph),
				dwarf_dir: dir,
				file_paths: file_paths,
				file_sources: file_sources,
			)
		)
	}

	src := read_source(path)?
	return ok(
		LoadedUnit(
			hir: check_ast(parse(0, src)),
			dwarf_dir: "",
			file_paths: [path.clone()],
			file_sources: [src],
		)
	)
}

fn load_hir_for(path String, tests Bool) HirModule! {
	if tests {
		return ok(check_project_hir_tests(load_project_with_tests(path)?))
	}

	unit := load_unit_for(path)?
	return ok(unit.hir)
}

fn build_file(path, output, level String, link_libs List[String]) Int {
	unit_res := load_unit_for(path)

	if unit_res.is_error() {
		note(unit_res.err().message)
		return 1
	}

	return build_unit(unit_res.get(), path, output, level, link_libs)
}

fn build_hir(
	move hir HirModule,
	path,
	output,
	level String,
	link_libs List[String],
) Int {
	fpaths := hir.source_files.clone()
	return build_unit(
		LoadedUnit(
			hir: hir,
			dwarf_dir: ".",
			file_paths: fpaths,
			file_sources: [],
		),
		path,
		output,
		level,
		link_libs,
	)
}

fn build_unit(unit LoadedUnit, path, output, level String, link_libs List[String]) Int {
	hir := unit.hir
	debug := level == "debug"

	if not hir.diags.is_empty() {
		for d in hir.diags {
			note(f"{path}:{d.span.start}: {d.phase}: {d.message}")
		}
		return 1
	}

	own := check_ownership(hir)

	if not own.diags.is_empty() {
		for d in own.diags {
			note(f"{path}:{d.span.start}: {d.phase}: {d.message}")
		}
		return 1
	}

	var mir = lower_hir(hir)

	if not debug {
		opt_res := optimize_mir(mir)

		if opt_res.is_error() {
			note(opt_res.err().message)
			return 1
		}

		mir = opt_res.get()
	}

	verrs := verify_mir(mir)

	if not verrs.is_empty() {
		for e in verrs {
			note(f"internal mir verify error: {e}")
		}
		return 1
	}

	files := discover()
	lld_path := files.lld.clone()
	var extra_libs = List[String]()
	extra_libs.extend(link_libs)

	// MinSizeRel is Release with the symbols stripped from the executable.
	if level == "minsizerel" { extra_libs.append("-s") }

	if mir.uses_runtime {
		rt_dir := files.runtime.clone()

		if rt_dir == "" {
			note(
				"the runtime archives were not found; set MS_RUNTIME_DIR or install ms1 under a prefix with lib/ms"
			)
			return 1
		}

		rt_res := runtime_link_args(rt_dir)

		if rt_res.is_error() {
			note(rt_res.err().message)
			return 1
		}

		extra_libs.extend(rt_res.get())
	}

	if debug {
		cl_lib := files.cranelift.clone()

		if cl_lib == "" {
			note(
				"the Cranelift library was not found; set MS_CRANELIFT or install ms1 under a prefix with lib/ms"
			)
			return 1
		}

		obj_res := emit_cranelift_object_with_debug(
			cl_lib,
			mir,
			unit.dwarf_dir,
			unit.file_paths,
			unit.file_sources,
		)

		if obj_res.is_error() {
			note(obj_res.err().message)
			return 1
		}

		linked := link_objects(obj_res.get(), output, lld_path, extra_libs)

		if linked.is_error() {
			note(linked.err().message)
			return 1
		}

		return 0
	}

	llvm_lib := files.llvm.clone()

	if llvm_lib == "" {
		note(
			"the LLVM library was not found; set MS_LLVM or install ms1 under a prefix with lib/ms"
		)
		return 1
	}

	ir := emit_llvm_ir(mir)
	obj_res := compile_llvm_ir(llvm_lib, host_triple(), "default<O2>", 2, ir)

	if obj_res.is_error() {
		note(obj_res.err().message)
		return 1
	}

	linked := link_objects(obj_res.get(), output, lld_path, extra_libs)

	if linked.is_error() {
		note(linked.err().message)
		return 1
	}

	return 0
}

fn parse_dir(root String) Int {
	tree := host_tree(root)
	entries_res := walk(tree)

	if entries_res.is_error() {
		note(entries_res.err().message)
		return 1
	}

	var total = 0
	var passed = 0
	var shown = 0

	for e in entries_res.get() {
		if e.directory or not e.path.ends_with(".ms") { continue }

		total += 1

		full := f"{root}/{e.path}"
		src_res := read_source(full)

		if src_res.is_error() {
			note(f"READ FAIL {full}: {src_res.err().message}")
			continue
		}

		ast := parse(0, src_res.get())

		if ast.diags.is_empty() {
			passed += 1
		} else if shown < 15 {
			shown += 1

			d := ast.diags[0]
			print(
				f"FAIL {full}:{d.span.start}: {d.message} ({ast.diags.length()} diags)"
			)
		}
	}

	print(f"{root}: {passed}/{total} parsed cleanly")
	return if passed == total { 0 } else { 1 }
}

type FileOptions {
	file String
}

type CheckOptions {
	file String
	json, with_text Bool
}

type BuildOptions {
	file, build_type, emit String
	link List[String]
	output String
	opt, tests Bool
}

type RunFlags {
	file, build_type String
	json Bool
	link List[String]
	args List[String]
}

type TestOptions {
	file, build_type String
	json Bool
	link List[String]
	args List[String]
}

fn cmd_load(file String) Int {
	graph_res := load_project(file)

	if graph_res.is_error() {
		note(graph_res.err().message)
		return 1
	}

	graph := graph_res.get()
	var std_count = 0
	var node_count = 0

	for m in graph.modules {
		if m.is_stdlib { std_count += 1 }
		node_count += m.ast.tags.length()
	}

	user_count := graph.modules.length() - std_count
	for d in graph.diags {
		note(d)
	}
	print(
		f"{file}: {graph.modules.length()} modules ({user_count} user, {std_count} stdlib), {node_count} AST nodes, {graph.diags.length()} diags"
	)
	return if graph.diags.is_empty() { 0 } else { 1 }
}

fn cmd_check_file(file String, json_mode, with_text Bool) Int {
	report := check_file_report(file, json_mode, with_text)

	if json_mode {
		print(report.out.clone())
	} else if not report.out.is_empty() {
		void (stdout().write(report.out.clone()).get())
	}

	if not report.err.is_empty() {
		void stderr().write(report.err.clone()).get()
	}
	return report.code
}

fn cmd_check(file String, json_mode, with_text Bool) Int {
	if file.ends_with("ms.toml") and not json_mode {
		graph_res := load_project(file)

		if graph_res.is_error() {
			note(graph_res.err().message)
			return 1
		}

		rep_res := check_workspace(graph_res.get())

		if rep_res.is_error() {
			note(rep_res.err().message)
			return 1
		}

		rep := rep_res.get()
		for d in rep.diags { note(d) }
		print(
			f"Checked {file}: {rep.module_count} modules, {rep.fn_count} fns, {rep.type_count} types, {rep.diags.length()} diags"
		)
		return if rep.diags.is_empty() { 0 } else { 1 }
	}

	return cmd_check_file(file, json_mode, with_text)
}

// The build type in the spelling the compiler uses (`debug`, `release`, `minsizerel`),
// or null for another word.
fn level_of(text String) String? {
	level := text.lower()
	if level == "debug" or level == "release" or level == "minsizerel" { return level }

	return null
}

fn bad_build_type(text String) Int {
	note(f"unknown build type {text}; use Debug, Release, or MinSizeRel")
	return 2
}

fn cmd_build(options BuildOptions) Int {
	level := level_of(options.build_type) or ""
	if level == "" { return bad_build_type(options.build_type) }
	if options.emit != "" {
		return compile_to_object(
			options.file,
			options.opt,
			options.emit,
			options.tests,
			options.output,
		)
	}

	if options.opt or options.tests {
		note("--opt and --tests need --emit")
		return 2
	}

	out_path := if options.output != "" {
		options.output.clone()
	} else if os() == Os.Windows {
		"./program.exe"
	} else {
		"./program"
	}
	code := build_file(options.file, out_path, level, options.link.clone())
	if code == 0 { print(f"Built {out_path}") }
	return code
}

// The `ms run --json` document; `reason` is empty for a program that ran.
fn say_run_json(file String, code Int, out, err, reason, diagnostics String) Int {
	root := dirname(canonicalize(file).get_or(file.clone()))
	why := if reason.is_empty() { "" } else { f"  \"reason\": \"{reason}\",\n" }
	print(
		f"\{\n  \"format\": 1,\n  \"source_root\": \"{json_escape(root)}\",\n  \"exit_code\": {code},\n  \"stdout\": \"{json_escape(out)}\",\n  \"stderr\": \"{json_escape(err)}\",\n{why}  \"diagnostics\": {diagnostics}\n\}"
	)
	return code
}

fn cmd_run(options RunFlags) Int {
	level := level_of(options.build_type) or ""
	if level == "" { return bad_build_type(options.build_type) }

	tmp_res := temporary_directory("ms1-run-")

	if tmp_res.is_error() {
		note(tmp_res.err().message)
		return 1
	}

	if options.json {
		report := check_file_report(options.file, true, false)
		if report.code != 0 {
			return say_run_json(
				options.file,
				report.code,
				"",
				"",
				"compile_error",
				report.diagnostics,
			)
		}
	}

	bin := f"{tmp_res.get()}/prog"
	code := build_file(options.file, bin, level, options.link.clone())
	if code != 0 { return code }

	run_res := run(bin, options.args.clone()).wait()
	void remove(bin)

	if run_res.is_error() {
		note(run_res.err().message)
		return 1
	}

	res := run_res.get()
	if options.json {
		return say_run_json(
			options.file,
			res.exit_code,
			res.stdout.decode_utf8() or "",
			res.stderr.decode_utf8() or "",
			"",
			"[]",
		)
	}

	if not res.stdout.is_empty() {
		void stdout().write(res.stdout.decode_utf8() or "").get()
	}
	if not res.stderr.is_empty() {
		void stderr().write(res.stderr.decode_utf8() or "").get()
	}
	if res.exit_code < 0 or res.exit_code > 125 {
		exit(res.exit_code.to_uint32() or 1)
	}
	return res.exit_code
}

fn build_type_flag(fallback String) Flag {
	return Flag(
		"build-type",
		FlagKind.String,
		default: fallback.clone(),
		help: f"Debug (Cranelift), Release or MinSizeRel (LLVM); default {fallback}",
	)
}

fn link_flag() Flag {
	return Flag(
		"link",
		FlagKind.List,
		help: "Object or static library defining extern symbols (repeatable)",
	)
}

fn file_arg() Arg {
	return Arg("file", help: "The .ms file, project directory or ms.toml")
}

fn program_args() Arg {
	return Arg(
		"args",
		help: "Arguments after -- for the program",
		required: false,
		rest: true,
	)
}

fn commands() Command {
	return Command(
		name: "ms1",
		about: "Self-hosted Manuscript compiler",
		children: [
			fmt_command(),
			init_command(),
			lsp_command(MS_VERSION),
			check_command(),
			command[BuildOptions](
				name: "build",
				about: "Compile to a native executable",
				flags: [
					build_type_flag("Release"),
					link_flag(),
					Flag(
						"opt",
						FlagKind.Bool,
						help: "With --emit, optimize first",
					),
					Flag(
						"tests",
						FlagKind.Bool,
						help: "With --emit, emit the test executable",
					),
					Flag(
						"emit",
						default: "",
						help: "Print the lowered program instead of building: mir or ir (or check)",
						choices: ["", "check", "mir", "ir"],
					),
					Flag(
						"output",
						FlagKind.String,
						"o",
						default: "",
						help: "Executable path (default ./program); with --emit, the file for the text",
					),
				],
				args: [file_arg()],
				run: o => ok(cmd_build(o)),
			),
			command[RunFlags](
				name: "run",
				about: "Build and run a program",
				flags: [
					build_type_flag("Debug"),
					link_flag(),
					Flag(
						"json",
						FlagKind.Bool,
						help: "Capture output and emit one versioned result",
					),
				],
				args: [file_arg(), program_args()],
				run: o => ok(cmd_run(o)),
			),
			command[TestOptions](
				name: "test",
				about: "Build and run a project's tests",
				flags: [
					build_type_flag("Debug"),
					link_flag(),
					Flag(
						"json",
						FlagKind.Bool,
						help: "Emit a JSON report",
					),
				],
				args: [file_arg(), program_args()],
				run: o => ok(
					cmd_test(
						o.file,
						o.build_type,
						o.json,
						o.link.clone(),
						o.args.clone(),
					)
				),
			),
			command[FileOptions](
				name: "load",
				about: "Load a project and print module counts",
				args: [file_arg()],
				run: o => ok(cmd_load(o.file)),
			),
			command[FileOptions](
				name: "parse-dir",
				about: "Parse every .ms file under a directory",
				args: [Arg("file", help: "The directory")],
				run: o => ok(parse_dir(o.file)),
			),
		],
	)
}

fn main() Int {
	use_installed_stdlib()

	args := arguments()

	if args.length() == 1 and (args[0] == "--version" or args[0] == "-V") {
		print(f"Manuscript {MS_VERSION}")
		return 0
	}

	return commands().execute(args)
}

fn cmd_test(
	file,
	build_type String,
	json_mode Bool,
	link_libs,
	run_args List[String],
) Int {
	level := level_of(build_type) or ""
	if level == "" { return bad_build_type(build_type) }

	graph_res := load_project_with_tests(file)

	if graph_res.is_error() {
		note(graph_res.err().message)
		return 1
	}

	graph := graph_res.get()

	if not graph.diags.is_empty() {
		for d in graph.diags { note(d) }
		return 1
	}

	hir := check_project_hir_tests(graph)
	names := hir.test_names.clone()
	tmp_res := temporary_directory("ms1-test-")

	if tmp_res.is_error() {
		note(tmp_res.err().message)
		return 1
	}

	bin := f"{tmp_res.get()}/tests"
	records := f"{tmp_res.get()}/results"
	code := build_hir(hir, file, bin, level, link_libs)
	if code != 0 { return code }

	run_res := run(bin, run_args, RunOptions(env: {"MS_TEST_RESULTS": records.clone()})).wait()
	void remove(bin)

	if run_res.is_error() {
		note(run_res.err().message)
		return 1
	}

	res := run_res.get()
	out_txt := res.stdout.decode_utf8() or ""
	err_txt := res.stderr.decode_utf8() or ""
	recorded := read_file(records).wait()
	void remove(records)

	run_text := if recorded.is_error() { "" } else { recorded.get().into_string() or "" }
	outcomes := parse_test_records(run_text, names.length())
	var passed = 0
	var failed = 0
	var skipped = 0
	var test_jsons = List[String]()
	var human_lines = List[String]()

	for idx in 0..names.length() {
		outcome := outcomes[idx]
		tname := names[idx].clone()
		if outcome.status == "" { continue }

		failure := if outcome.site.is_empty() {
			outcome.message.clone()
		} else {
			f"{outcome.message}\n  at {outcome.site}"
		}

		if outcome.status == "pass" {
			passed += 1
			test_jsons.append(test_json(idx, tname, outcome.nanos, "passed", ""))
		} else if outcome.status == "skip" {
			skipped += 1
			test_jsons.append(test_json(idx, tname, outcome.nanos, "skipped", ""))
		} else {
			failed += 1
			human_lines.append(f"FAIL {tname}: {failure}")
			test_jsons.append(test_json(idx, tname, outcome.nanos, "failed", failure))
		}
	}

	for fault in test_faults(run_text) {
		failed += 1
		human_lines.append(f"FAIL {fault}")
	}

	total := names.length()
	summary_line := f"{total} tests, {failed} failed\n"
	human_out := if human_lines.is_empty() {
		summary_line.clone()
	} else {
		f"{human_lines.join("\n")}\n{summary_line}"
	}
	exit_c := if failed == 0 and res.exit_code == 0 { 0 } else { 1 }

	if json_mode {
		tests_body := if test_jsons.is_empty() {
			"[]"
		} else {
			f"[\n{test_jsons.join(",\n")}\n  ]"
		}
		print(
			f"\{\n  \"repeat\": 1,\n  \"format\": 1,\n  \"source_root\": \"{json_escape(file)}\",\n  \"tests\": {tests_body},\n  \"summary\": \{\"available\": {total}, \"selected\": {total}, \"passed\": {passed}, \"failed\": {failed}, \"skipped\": {skipped}, \"not_run\": 0, \"duration_ns\": 0\},\n  \"completed\": true,\n  \"exit_code\": {exit_c},\n  \"stdout\": \"{json_escape(human_out)}\",\n  \"diagnostics\": []\n\}"
		)
		if not err_txt.is_empty() {
			void stderr().write(err_txt).get()
		}
		return exit_c
	}

	void stdout().write(out_txt).get()
	void stdout().write(human_out).get()
	if not err_txt.is_empty() {
		void stderr().write(err_txt).get()
	}
	if res.exit_code < 0 or res.exit_code > 125 {
		exit(res.exit_code.to_uint32() or 1)
	}
	return exit_c
}

// What the runner recorded for one test.
type TestOutcome {
	status, message, site String
	nanos Int
}

fn test_json(index Int, name String, nanos Int, status, failure String) String {
	tail := if failure.is_empty() { "" } else { f", \"failure\": \"{json_escape(failure)}\"" }
	return f"    \{\"index\": {index}, \"duration_ns\": {nanos}, \"name\": \"{json_escape(name)}\", \"status\": \"{status}\"{tail}\}"
}

// The records of a run, by test index: records separate fields with U+0001, so a test's
// `MSTEST` header is followed by its message and its site.
fn parse_test_records(text String, count Int) List[TestOutcome] {
	var outcomes = (0..count).map(
		_i => TestOutcome(status: "", message: "", site: "", nanos: 0)
	)
	pieces := text.split("\u{1}")
	var at = 0

	while at < pieces.length() {
		head := pieces[at].split(" ")
		at += 1
		if head.length() < 4 or head[0] != "MSTEST" { continue }
		if at + 1 >= pieces.length() { break }

		index := head[1].parse_int() or (-1)
		if index < 0 or index >= count { continue }

		outcomes[index] = TestOutcome(
			status: head[2].clone(),
			message: pieces[at].replace("\u{2}", "\n"),
			site: pieces[at + 1].trim_end().clone(),
			nanos: head[3].parse_int() or 0,
		)
		at += 2
	}

	return outcomes
}

// The fault messages of files whose tests faulted.
fn test_faults(text String) List[String] {
	var faults = List[String]()
	pieces := text.split("\u{1}")

	for at in 0..pieces.length() {
		if not pieces[at].starts_with(
			"MSFAULT "
		) or at + 1 >= pieces.length() { continue }

		faults.append(pieces[at + 1].trim_end().replace("\u{2}", "\n"))
	}

	return faults
}

extern fn exit(code UInt32) Void
