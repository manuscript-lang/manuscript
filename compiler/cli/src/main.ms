// ms: allow_effect ffi
// ms: allow_effect std.fs.delete
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// `ms1`: self-hosted Manuscript compiler CLI (Stage 1a vertical slice).
import (
	stderr, stdout from "@std/io/io.ms",
	arguments, environment from "@std/os/env.ms",
	read_file, remove, temporary_directory from "@std/os/fs.ms",
	dirname from "@std/os/path.ms",
	run from "@std/os/process.ms",
	Os, os, system_info from "@std/os/system.ms",
	host_tree, walk from "@std/os/tree.ms",

	emit_llvm_ir from "@emit/emit_llvm.ms",
	compile_llvm_ir from "@emit/llvm_ffi.ms",
	emit_cranelift_object_with_debug from "@emit_cl/emit_cl.ms",
	check_ast from "@hir/check.ms",
	check_project_hir, check_project_hir_tests from "@hir/check_project.ms",
	HirModule from "@hir/hir.ms",
	check_workspace from "@hir/workspace.ms",
	link_objects, runtime_link_args from "@link/link.ms",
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

fn env_or(name, fallback String) String {
	all := environment().get_or(Map[String, String]())
	found := all.get(name)
	if found != null { return found.clone() }

	return fallback.clone()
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

fn compile_to_object(path String, debug Bool, emit_kind String) Int {
	hir_res := load_hir_for(path)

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

	if emit_kind == "mir" {
		print(print_mir(mir))
		return 0
	}

	if emit_kind == "ir" {
		print(emit_llvm_ir(mir))
		return 0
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

fn load_hir_for(path String) HirModule! {
	unit := load_unit_for(path)?
	return ok(unit.hir)
}

fn build_file(path, output String, debug Bool, link_libs List[String]) Int {
	unit_res := load_unit_for(path)

	if unit_res.is_error() {
		note(unit_res.err().message)
		return 1
	}

	return build_unit(unit_res.get(), path, output, debug, link_libs)
}

fn build_hir(
	move hir HirModule,
	path,
	output String,
	debug Bool,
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
		debug,
		link_libs,
	)
}

fn build_unit(
	unit LoadedUnit,
	path,
	output String,
	debug Bool,
	link_libs List[String],
) Int {
	hir := unit.hir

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

	lld_path := env_or("MS_LLD", "")
	var extra_libs = List[String]()
	extra_libs.extend(link_libs)

	if mir.uses_runtime {
		rt_dir := env_or("MS_RUNTIME_DIR", ".artifacts/bootstrap/ms/lib/ms/runtime")
		rt_res := runtime_link_args(rt_dir)

		if rt_res.is_error() {
			note(rt_res.err().message)
			return 1
		}

		extra_libs.extend(rt_res.get())
	}

	if debug {
		cl_lib := env_or(
			"MS_CRANELIFT",
			".artifacts/bootstrap/ms/lib/ms/lib/libcranelift.so",
		)

		if cl_lib == "" {
			note("MS_CRANELIFT is not set")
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

	llvm_lib := env_or("MS_LLVM", "")

	if llvm_lib == "" {
		note("MS_LLVM is not set")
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

fn json_escape(text String) String {
	var out = List[String]()
	bytes := text.view_bytes()

	for i in 0..bytes.length() {
		b := bytes.get(i).to_int()

		if b == 34 {
			out.append("\\\"")
		} else if b == 92 {
			out.append("\\\\")
		} else if b == 10 {
			out.append("\\n")
		} else if b == 13 {
			out.append("\\r")
		} else if b == 9 {
			out.append("\\t")
		} else {
			out.append(text.slice(i, i + 1))
		}
	}

	return out.join("")
}

fn span_line_col(starts List[UInt32], offset UInt32) List[Int] {
	if starts.is_empty() { return [1, 1] }

	var lo = 0
	var hi = starts.length() - 1

	while lo < hi {
		mid := (lo + hi + 1) / 2

		if starts[mid] <= offset {
			lo = mid
		} else {
			hi = mid - 1
		}
	}

	col := offset.to_int() - starts[lo].to_int() + 1
	return [lo + 1, if col < 1 { 1 } else { col }]
}

fn base_name(path String) String {
	var last = -1
	bytes := path.view_bytes()

	for i in 0..bytes.length() {
		b := bytes.get(i)
		if b == 47 or b == 92 { last = i }
	}

	if last >= 0 and last + 1 < path.length() {
		return path.slice(last + 1, path.length())
	}

	return path.clone()
}

fn cmd_check_file(file String, json_mode, with_text Bool) Int {
	hir_res := load_hir_for(file)

	if hir_res.is_error() {
		msg := hir_res.err().message.clone()

		if json_mode {
			e_msg := json_escape(msg)
			text_part := if with_text {
				f",\n  \"text\": \{\n    \"stdout\": \"\",\n    \"stderr\": \"{e_msg}\\n\"\n  \}"
			} else {
				""
			}
			print(
				f"\{\n  \"format\": 1,\n  \"diagnostics\": [\{\"code\": \"MS1000\", \"phase\": \"parse\", \"message\": \"{e_msg}\", \"position\": \{\"file\": \"{json_escape(base_name(file))}\", \"line\": 1, \"column\": 1, \"offset\": 0\}\}]{text_part}\n\}"
			)
		} else {
			note(msg)
		}

		return 1
	}

	hir := hir_res.get()
	own := check_ownership(hir)
	var all_diags = hir.diags.clone()
	all_diags.append_all(own.diags.clone())

	var text_lines = List[String]()
	var diag_jsons = List[String]()

	for d in all_diags {
		fi := d.span.file.to_int()
		fpath := if fi >= 0 and fi < hir.source_files.length() {
			hir.source_files[fi].clone()
		} else {
			file.clone()
		}
		starts := if fi >= 0 and fi < hir.source_line_starts.length() {
			hir.source_line_starts[fi].clone()
		} else {
			List[UInt32]()
		}
		lc := span_line_col(starts, d.span.start)
		line := lc[0]
		col := lc[1]
		code := if d.phase == "parse" {
			"MS1000"
		} else if d.phase == "ownership" {
			"MS4000"
		} else {
			"MS3000"
		}
		text_lines.append(f"{fpath}:{line}:{col}: {d.phase}: {d.message}")
		diag_jsons.append(
			f"    \{\n      \"code\": \"{code}\",\n      \"phase\": \"{json_escape(d.phase)}\",\n      \"message\": \"{json_escape(d.message)}\",\n      \"position\": \{\n        \"file\": \"{json_escape(base_name(fpath))}\",\n        \"line\": {line},\n        \"column\": {col},\n        \"offset\": {d.span.start}\n      \}\n    \}"
		)
	}

	ok_check := all_diags.is_empty()
	stdout_txt := if ok_check { f"Checked {file}\n" } else { "" }
	stderr_txt := if ok_check { "" } else { f"{text_lines.join("\n")}\n" }

	if json_mode {
		diags_body := if diag_jsons.is_empty() {
			"[]"
		} else {
			f"[\n{diag_jsons.join(",\n")}\n  ]"
		}
		text_part := if with_text {
			f",\n  \"text\": \{\n    \"stdout\": \"{json_escape(stdout_txt)}\",\n    \"stderr\": \"{json_escape(stderr_txt)}\"\n  \}"
		} else {
			""
		}
		print(f"\{\n  \"format\": 1,\n  \"diagnostics\": {diags_body}{text_part}\n\}")
		return if ok_check { 0 } else { 1 }
	}

	if ok_check {
		print(f"Checked {file}")
		return 0
	}

	for ln in text_lines { note(ln) }
	return 1
}

fn main() Int {
	args := arguments()

	if args.length() < 2 {
		note(
			"usage: ms1 (check|build|run|parse-dir) [--build-type Debug|Release] [--emit mir|ir] <path> [-o <out>]"
		)
		return 2
	}

	cmd := args[0]
	if cmd == "parse-dir" {
		return parse_dir(args[1])
	}

	var debug = true
	var emit_kind = ""
	var output = ""
	var file = ""
	var json_mode = false
	var with_text = false
	var link_libs = List[String]()
	var run_args = List[String]()
	var i = 1

	while i < args.length() {
		arg := args[i]

		if arg == "--" {
			i += 1

			while i < args.length() {
				run_args.append(args[i].clone())
				i += 1
			}

			break
		} else if arg == "--build-type" and i + 1 < args.length() {
			debug = args[i + 1] != "Release"
			i += 2
		} else if arg == "--only" and i + 1 < args.length() {
			i += 2
		} else if arg == "--json" {
			json_mode = true
			i += 1
		} else if arg == "--with-text" {
			with_text = true
			i += 1
		} else if arg == "--deny-warnings" {
			i += 1
		} else if arg == "--emit" and i + 1 < args.length() {
			emit_kind = args[i + 1].clone()
			i += 2
		} else if arg == "--link" and i + 1 < args.length() {
			link_libs.append(args[i + 1].clone())
			i += 2
		} else if arg == "-o" and i + 1 < args.length() {
			output = args[i + 1].clone()
			i += 2
		} else {
			file = arg.clone()
			i += 1
		}
	}

	if file == "" {
		note("missing input .ms file")
		return 2
	}

	if cmd == "load" {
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

	if cmd == "check" {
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

	if cmd == "build" and emit_kind != "" {
		return compile_to_object(file, debug, emit_kind)
	}

	if cmd == "build" {
		out_path := if output != "" { output } else { "a.out" }
		code := build_file(file, out_path, debug, link_libs)
		if code == 0 { print(f"Built {out_path}") }
		return code
	}

	if cmd == "run" {
		tmp_res := temporary_directory("ms1-run-")

		if tmp_res.is_error() {
			note(tmp_res.err().message)
			return 1
		}

		bin := f"{tmp_res.get()}/prog"
		code := build_file(file, bin, debug, link_libs)
		if code != 0 { return code }

		run_res := run(bin, run_args).wait()
		void remove(bin)

		if run_res.is_error() {
			note(run_res.err().message)
			return 1
		}

		res := run_res.get()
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

	if cmd == "test" {
		return cmd_test(file, debug, json_mode, link_libs, run_args)
	}

	note(f"unknown command `{cmd}`")
	return 2
}

fn cmd_test(file String, debug, json_mode Bool, link_libs, run_args List[String]) Int {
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
	tmp_res := temporary_directory("ms1-test-")

	if tmp_res.is_error() {
		note(tmp_res.err().message)
		return 1
	}

	bin := f"{tmp_res.get()}/tests"
	code := build_hir(hir, file, bin, debug, link_libs)
	if code != 0 { return code }

	run_res := run(bin, run_args).wait()
	void remove(bin)

	if run_res.is_error() {
		note(run_res.err().message)
		return 1
	}

	res := run_res.get()
	out_txt := res.stdout.decode_utf8() or ""
	err_txt := res.stderr.decode_utf8() or ""
	var passed = 0
	var failed = 0
	var test_jsons = List[String]()
	var human_lines = List[String]()

	for line in out_txt.lines() {
		if line.starts_with("__MS_TEST_PASS__\t") {
			parts := line.split("\t")
			idx := if parts.length() > 1 { parts[1].clone() } else { "0" }
			tname := if parts.length() > 2 { parts[2].clone() } else { "" }
			passed += 1
			test_jsons.append(
				f"    \{\"index\": {idx}, \"duration_ns\": 0, \"name\": \"{json_escape(tname)}\", \"status\": \"passed\"\}"
			)
		} else if line.starts_with("__MS_TEST_FAIL__\t") {
			parts := line.split("\t")
			idx := if parts.length() > 1 { parts[1].clone() } else { "0" }
			tname := if parts.length() > 2 { parts[2].clone() } else { "" }
			emsg := if parts.length() > 3 { parts[3].clone() } else { "" }
			failed += 1
			human_lines.append(f"FAIL {tname}: {emsg}")
			test_jsons.append(
				f"    \{\"index\": {idx}, \"duration_ns\": 0, \"name\": \"{json_escape(tname)}\", \"status\": \"failed\", \"message\": \"{json_escape(emsg)}\"\}"
			)
		} else if not line.is_empty() {
			human_lines.append(line.clone())
		}
	}

	total := passed + failed
	summary_line := f"{total} tests, {failed} failed\n"
	human_out := if human_lines.is_empty() {
		summary_line.clone()
	} else {
		f"{human_lines.join("\n")}\n{summary_line}"
	}

	if json_mode {
		tests_body := if test_jsons.is_empty() {
			"[]"
		} else {
			f"[\n{test_jsons.join(",\n")}\n  ]"
		}
		exit_c := if failed == 0 and res.exit_code == 0 { 0 } else { 1 }
		print(
			f"\{\n  \"repeat\": 1,\n  \"format\": 1,\n  \"source_root\": \"{json_escape(file)}\",\n  \"tests\": {tests_body},\n  \"summary\": \{\"available\": {total}, \"selected\": {total}, \"passed\": {passed}, \"failed\": {failed}, \"skipped\": 0, \"not_run\": 0, \"duration_ns\": 0\},\n  \"completed\": true,\n  \"exit_code\": {exit_c},\n  \"stdout\": \"{json_escape(human_out)}\",\n  \"diagnostics\": []\n\}"
		)
		if not err_txt.is_empty() {
			void stderr().write(err_txt).get()
		}
		return exit_c
	}

	void stdout().write(human_out).get()
	if not err_txt.is_empty() {
		void stderr().write(err_txt).get()
	}
	if res.exit_code < 0 or res.exit_code > 125 {
		exit(res.exit_code.to_uint32() or 1)
	}
	return if failed == 0 and res.exit_code == 0 { 0 } else { 1 }
}

extern fn exit(code UInt32) Void
