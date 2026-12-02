// Checks one input and renders its diagnostics as text or format-1 JSON, as
// `ms check --only types` does.
import (
	quote_text from "@std/data/quote.ms",
	working_directory from "@std/os/env.ms",
	exists from "@std/os/fs.ms",
	is_absolute, join from "@std/os/path.ms",

	check_project_hir,
	check_project_hir_std,
	check_project_hir_tests from "@hir/check_project.ms",
	HirModule from "@hir/hir.ms",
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
	ProjectGraph from "@syntax/graph.ms",
	Diagnostic from "@syntax/span.ms",
)

// `text` escaped for the inside of a JSON string, safe to embed in HTML.
export fn json_escape(text String) String {
	quoted := quote_text(text, false, true)
	return quoted.slice(1, quoted.length() - 1)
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

// One edit a diagnostic or lint finding offers: replace `source[start, end)` of the
// file.
export type SourceFix {
	path String
	start, end Int
	replacement String
}

// A user module of a checked input.
export type CheckedFile {
	path, source String
}

// What one input's check produced: the status, the text for stdout (the JSON document
// with `json_mode`) and for stderr.
export type CheckReport {
	code Int
	out, err String
	// One `path:line:column: message` per diagnostic, for the one-line summary of
	// `ms check`.
	lines List[String] = []
	// The `diagnostics` array of the JSON document, for results that embed it.
	diagnostics String = "[]"
	// The entries of `diagnostics`, one JSON object each.
	entries List[String] = []
	// The fixes the diagnostics offer, in user modules only.
	fixes List[SourceFix] = []
	// The user modules of the input, for the lint pass after a clean check.
	files List[CheckedFile] = []
}

// The project graph of an input; an input that does not exist is an error without a
// read.
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
fn load_input(file String, manifest, missing Bool) ProjectGraph! {
	if missing { return error(Error("file not found")) }
	if manifest { return load_project_with_tests(file) }

	return load_project(file)
}

// A project graph and what the checker made of it.
export type CheckedProject {
	graph ProjectGraph
	hir HirModule
}

// Loads and checks an input for the passes that read the checker's facts (lint rules
// that need types, `ms map`).
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
export fn load_checked(file String) CheckedProject! {
	manifest := file.ends_with("ms.toml")
	graph := load_input(file, manifest, not exists(file.clone()).get_or(true))?
	hir := if manifest {
		check_project_hir_tests(graph.clone())
	} else {
		check_project_hir(graph.clone())
	}
	return ok(CheckedProject(graph, hir))
}

// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
export fn check_file_report(
	file String,
	json_mode,
	with_text Bool,
) CheckReport => check_file_report_std(file, json_mode, with_text, false)

// As `check_file_report`; `all_std` also checks every bundled standard-library body.
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
export fn check_file_report_std(
	file String,
	json_mode,
	with_text,
	all_std Bool,
) CheckReport {
	// A manifest names the whole project: its sources and its discovered tests.
	manifest := file.ends_with("ms.toml")
	missing := not exists(file.clone()).get_or(true)
	graph_res := load_input(file, manifest, missing)

	if graph_res.is_error() {
		msg := if missing {
			f"file not found: {file}; check the path, pass a .ms file or a project ms.toml, and run from the directory that contains it"
		} else {
			graph_res.err().message.clone()
		}
		code := classify_diag("resolution", msg)
		shown := if missing and not is_absolute(file) {
			join([working_directory().get_or(""), file.clone()])
		} else {
			file.clone()
		}
		stderr_txt := f"{shown}:1:1: resolution: {msg}\n1 error; fix them and re-run\n"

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
			return CheckReport(
				1,
				f"\{\n  \"format\": 1,\n  \"diagnostics\": [\n{entry}\n  ]{text_part}\n\}",
				"",
				[f"{file}:1:1: {msg}"],
				f"[\n{entry}\n  ]",
				[entry],
			)
		}

		return CheckReport(1, "", stderr_txt, [f"{file}:1:1: {msg}"])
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
		hir := if manifest {
			check_project_hir_tests(graph)
		} else if all_std {
			check_project_hir_std(graph)
		} else {
			check_project_hir(graph)
		}
		all_diags = hir.diags.clone()

		if all_diags.is_empty() {
			own := check_ownership(hir, tables)
			all_diags.append_all(own.diags.clone())
		}
	}

	var text_lines = List[String]()
	var compact = List[String]()
	var diag_jsons = List[String]()
	var fixes = List[SourceFix]()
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
		compact.append(f"{fpath}:{start_lc.line}:{start_lc.column}: {d.message}")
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
		if d.has_fix and has_mod and not graph.modules[fi].is_stdlib {
			fixes.append(
				SourceFix(
					fpath.clone(),
					d.fix_span.start.to_int(),
					d.fix_span.end.to_int(),
					d.fix_replacement.clone(),
				)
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
	var files = List[CheckedFile]()
	if ok_check {
		for m in graph.modules {
			if not m.is_stdlib {
				files.append(CheckedFile(m.path.clone(), m.source.clone()))
			}
		}
	}

	var report = CheckReport(if ok_check { 0 } else { 1 }, "", "")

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
		report = CheckReport(
			report.code,
			f"\{\n  \"format\": 1,\n  \"diagnostics\": {diags_body}{text_part}\n\}",
			"",
			compact,
			diags_body,
		)
	} else if ok_check {
		report = CheckReport(0, stdout_txt, "")
	} else {
		report = CheckReport(1, "", stderr_txt, compact)
	}

	report.entries = diag_jsons
	report.fixes = fixes
	report.files = files
	return report
}
