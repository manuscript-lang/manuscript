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
	read_file, remove, temporary_directory from "@std/os/fs.ms",
	dirname from "@std/os/path.ms",
	run from "@std/os/process.ms",
	Os, os, system_info from "@std/os/system.ms",
	host_tree, walk from "@std/os/tree.ms",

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
	collect_graph_diags,
	load_project,
	load_project_with_tests from "@project/loader.ms",
	LineCol,
	LineTable,
	build_line_table,
	classify_diag,
	classify_subcode,
	normalize_diag_phase,
	render_snippet from "@syntax/diag.ms",
	parse from "@syntax/parser.ms",
	Diagnostic from "@syntax/span.ms",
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

	files := discover()
	lld_path := files.lld.clone()
	var extra_libs = List[String]()
	extra_libs.extend(link_libs)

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

fn hex_digit(v Int) String {
	digits := "0123456789abcdef"
	if v >= 0 and v < 16 { return digits.slice(v, v + 1) }

	return "0"
}

fn json_u_escape(b Int) String {
	hi := (b / 16) % 16
	lo := b % 16
	return f"\\u00{hex_digit(hi)}{hex_digit(lo)}"
}

fn json_escape(text String) String {
	var out = List[String]()
	bytes := text.view_bytes()
	n := bytes.length()
	var i = 0

	while i < n {
		b := bytes.get(i).to_int()

		if b == 34 {
			out.append("\\\"")
			i += 1
		} else if b == 92 {
			out.append("\\\\")
			i += 1
		} else if b == 10 {
			out.append("\\n")
			i += 1
		} else if b == 13 {
			out.append("\\r")
			i += 1
		} else if b == 9 {
			out.append("\\t")
			i += 1
		} else if b == 8 {
			out.append("\\b")
			i += 1
		} else if b == 12 {
			out.append("\\f")
			i += 1
		} else if b == 60 or b == 62 or b == 38 or b < 32 {
			out.append(json_u_escape(b))
			i += 1
		} else if (
			b == 0xE2
			and i + 2 < n
			and bytes.get(i + 1).to_int() == 0x80
			and (
				bytes.get(i + 2).to_int() == 0xA8
				or bytes.get(i + 2).to_int() == 0xA9
			)
		) {
			if bytes.get(i + 2).to_int() == 0xA8 {
				out.append("\\u2028")
			} else {
				out.append("\\u2029")
			}

			i += 3
		} else {
			out.append(text.slice(i, i + 1))
			i += 1
		}
	}

	return out.join("")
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

fn json_pos_obj(file_disp String, lc LineCol, offset UInt32, outer_pad String) String {
	inner := f"{outer_pad}  "
	return (
		f"\{\n{inner}\"file\": \"{json_escape(file_disp)}\",\n"
		+ f"{inner}\"line\": {lc.line},\n"
		+ f"{inner}\"column\": {lc.column},\n"
		+ f"{inner}\"offset\": {offset}\n{outer_pad}\}"
	)
}

fn diag_less(
	a,
	b Diagnostic,
	paths List[String],
	tables List[LineTable],
	fallback String,
) Bool {
	af := a.span.file.to_int()
	bf := b.span.file.to_int()
	ap := if af >= 0 and af < paths.length() {
		base_name(paths[af])
	} else {
		base_name(fallback)
	}
	bp := if bf >= 0 and bf < paths.length() {
		base_name(paths[bf])
	} else {
		base_name(fallback)
	}
	if ap != bp { return ap < bp }

	alc := if af >= 0 and af < tables.length() {
		tables[af].line_col(a.span.start)
	} else {
		LineCol(1, 1)
	}
	blc := if bf >= 0 and bf < tables.length() {
		tables[bf].line_col(b.span.start)
	} else {
		LineCol(1, 1)
	}
	if alc.line != blc.line { return alc.line < blc.line }

	return alc.column < blc.column
}

fn sort_diags_in_place(
	var diags List[Diagnostic],
	paths List[String],
	tables List[LineTable],
	fallback String,
) Void {
	var i = 1

	while i < diags.length() {
		var j = i

		while j > 0 and diag_less(diags[j], diags[j - 1], paths, tables, fallback) {
			tmp := diags[j].clone()
			diags[j] = diags[j - 1].clone()
			diags[j - 1] = tmp
			j -= 1
		}

		i += 1
	}
}

fn cmd_check_file(file String, json_mode, with_text Bool) Int {
	graph_res := load_project(file)

	if graph_res.is_error() {
		msg := graph_res.err().message.clone()
		code := classify_diag("resolution", msg)
		stderr_txt := f"{file}:1:1: resolution: {msg}\n1 error; fix them and re-run\n"

		if json_mode {
			pos := json_pos_obj(base_name(file), LineCol(1, 1), 0, "      ")
			entry := (
				f"    \{\n      \"code\": \"{code}\",\n"
				+ f"      \"phase\": \"resolution\",\n"
				+ f"      \"message\": \"{json_escape(msg)}\",\n"
				+ f"      \"position\": {pos}\n    \}"
			)
			text_part := if with_text {
				f",\n  \"text\": \{\n    \"stdout\": \"\",\n    \"stderr\": \"{json_escape(stderr_txt)}\"\n  \}"
			} else {
				""
			}
			print(
				f"\{\n  \"format\": 1,\n  \"diagnostics\": [\n{entry}\n  ]{text_part}\n\}"
			)
		} else {
			void stderr().write(stderr_txt).get()
		}

		return 1
	}

	graph := graph_res.get()
	paths := graph.modules.map(m => m.path.clone())
	tables := graph.modules.map(m => build_line_table(m.source))
	var user_mods = 0
	for m in graph.modules {
		if not m.is_stdlib { user_mods += 1 }
	}

	var graph_diags = collect_graph_diags(graph)
	var all_diags = List[Diagnostic]()

	if not graph_diags.is_empty() {
		sort_diags_in_place(graph_diags, paths, tables, file)
		all_diags = graph_diags
	} else {
		hir := check_project_hir(graph)
		all_diags = hir.diags.clone()

		if all_diags.is_empty() {
			own := check_ownership(hir)
			all_diags.append_all(own.diags.clone())
		}
	}

	var text_lines = List[String]()
	var diag_jsons = List[String]()
	empty_table := build_line_table("")

	for d in all_diags {
		fi := d.span.file.to_int()
		has_mod := fi >= 0 and fi < paths.length()
		fpath := if has_mod { paths[fi].clone() } else { file.clone() }
		fdisp := base_name(fpath)
		tbl := if has_mod { tables[fi].clone() } else { empty_table.clone() }
		norm_phase := normalize_diag_phase(d.phase)
		code := if d.code != "" {
			d.code.clone()
		} else {
			classify_diag(norm_phase, d.message)
		}
		subcode := classify_subcode(code, d.message)
		start_lc := tbl.line_col(d.span.start)
		end_lc := if d.has_end {
			tbl.line_col(d.span.end)
		} else {
			start_lc.clone()
		}
		snip := if has_mod {
			render_snippet(tbl, start_lc, end_lc, d.has_end)
		} else {
			""
		}
		text_lines.append(
			f"{fpath}:{start_lc.line}:{start_lc.column}: {norm_phase}: {d.message}{snip}"
		)

		var fields = List[String]()
		fields.append(f"      \"code\": \"{json_escape(code)}\"")
		if subcode != null {
			fields.append(f"      \"subcode\": \"{json_escape(subcode)}\"")
		}
		fields.append(f"      \"phase\": \"{json_escape(norm_phase)}\"")
		fields.append(f"      \"message\": \"{json_escape(d.message)}\"")
		fields.append(
			f"      \"position\": {json_pos_obj(fdisp, start_lc, d.span.start, "      ")}"
		)
		if d.has_end {
			fields.append(
				f"      \"end\": {json_pos_obj(fdisp, end_lc, d.span.end, "      ")}"
			)
		}

		if d.has_fix {
			fix_start_lc := tbl.line_col(d.fix_span.start)
			fix_end_lc := tbl.line_col(d.fix_span.end)
			fix_json := (
				f"      \"fix\": \{\n"
				+ f"        \"position\": {json_pos_obj(fdisp, fix_start_lc, d.fix_span.start, "        ")},\n"
				+ f"        \"end\": {json_pos_obj(fdisp, fix_end_lc, d.fix_span.end, "        ")},\n"
				+ f"        \"replacement\": \"{json_escape(d.fix_replacement)}\"\n"
				+ "      }"
			)
			fields.append(fix_json)
		}

		diag_jsons.append(f"    \{\n{fields.join(",\n")}\n    \}")
	}

	ok_check := all_diags.is_empty()
	mod_noun := if user_mods == 1 { "module" } else { "modules" }
	stdout_txt := if ok_check {
		if file.ends_with("ms.toml") {
			f"Checked {file} ({user_mods} {mod_noun})\n"
		} else {
			f"Checked {file}\n"
		}
	} else {
		""
	}
	err_count := all_diags.length()
	err_noun := if err_count == 1 { "error" } else { "errors" }
	stderr_txt := if ok_check {
		""
	} else {
		f"{text_lines.join("\n")}\n{err_count} {err_noun}; fix them and re-run\n"
	}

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
		void stdout().write(stdout_txt).get()
		return 0
	}

	void stderr().write(stderr_txt).get()
	return 1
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
}

type RunOptions {
	file, build_type String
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

fn cmd_build(options BuildOptions) Int {
	debug := options.build_type != "Release"
	if options.emit != "" {
		return compile_to_object(options.file, debug, options.emit)
	}

	out_path := if options.output != "" { options.output.clone() } else { "a.out" }
	code := build_file(options.file, out_path, debug, options.link.clone())
	if code == 0 { print(f"Built {out_path}") }
	return code
}

fn cmd_run(options RunOptions) Int {
	tmp_res := temporary_directory("ms1-run-")

	if tmp_res.is_error() {
		note(tmp_res.err().message)
		return 1
	}

	bin := f"{tmp_res.get()}/prog"
	code := build_file(
		options.file,
		bin,
		options.build_type != "Release",
		options.link.clone(),
	)
	if code != 0 { return code }

	run_res := run(bin, options.args.clone()).wait()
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

fn build_type_flag() Flag {
	return Flag(
		"build-type",
		FlagKind.String,
		default: "Debug",
		help: "Debug (Cranelift) or Release (LLVM)",
		choices: ["Debug", "Release"],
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
			command[CheckOptions](
				name: "check",
				about: "Type-check a file, project or workspace",
				flags: [
					Flag(
						"json",
						FlagKind.Bool,
						help: "Emit versioned JSON diagnostics",
					),
					Flag(
						"with-text",
						FlagKind.Bool,
						help: "Include the text output in the JSON",
					),
					Flag(
						"only",
						default: "",
						help: "Accepted for compatibility; ignored",
					),
					Flag(
						"deny-warnings",
						FlagKind.Bool,
						help: "Accepted for compatibility; ignored",
					),
				],
				args: [file_arg()],
				run: o => ok(cmd_check(o.file, o.json, o.with_text)),
			),
			command[BuildOptions](
				name: "build",
				about: "Compile to a native executable",
				flags: [
					build_type_flag(),
					link_flag(),
					Flag(
						"emit",
						default: "",
						help: "Stop after check, mir or ir and print it",
						choices: ["", "check", "mir", "ir"],
					),
					Flag(
						"output",
						FlagKind.String,
						"o",
						default: "",
						help: "Executable path (default a.out)",
					),
				],
				args: [file_arg()],
				run: o => ok(cmd_build(o)),
			),
			command[RunOptions](
				name: "run",
				about: "Build and run a program",
				flags: [build_type_flag(), link_flag()],
				args: [file_arg(), program_args()],
				run: o => ok(cmd_run(o)),
			),
			command[TestOptions](
				name: "test",
				about: "Build and run a project's tests",
				flags: [
					build_type_flag(),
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
						o.build_type != "Release",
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
