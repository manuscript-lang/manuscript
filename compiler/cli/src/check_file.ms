// Checks one input and renders its diagnostics as text or format-1 JSON, as
// `ms check --only types` does.
import (
	working_directory from "@std/os/env.ms",
	exists, read_file from "@std/os/fs.ms",
	dirname, is_absolute, join from "@std/os/path.ms",

	JsonDiag, diagnostics_document from "./report_json.ms",
	check_project_hir,
	check_project_hir_std,
	check_project_hir_tests from "@hir/check_project.ms",
	HirModule from "@hir/hir.ms",
	check_ownership from "@own/check.ms",
	Package from "@project/attach.ms",
	attached_packages,
	collect_graph_diags,
	load_project,
	load_project_overlay,
	load_project_with_tests from "@project/loader.ms",
	find_enclosing_manifest from "@project/manifest.ms",
	LineCol,
	LineTable,
	build_line_table,
	classify_diag,
	classify_subcode,
	normalize_diag_phase,
	render_snippet from "@syntax/diag.ms",
	ProjectGraph from "@syntax/graph.ms",
	Diagnostic from "@syntax/span.ms",
	JsonFix, JsonPos, JsonText, render from "@tooling/json_document.ms",
)

// How a JSON diagnostic names `path`: below the project directory when a manifest
// encloses it, else by its file name alone.
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
export fn json_file_name(path String) String {
	manifest := find_enclosing_manifest(dirname(path))
	if manifest == null { return base_name(path) }

	root := f"{dirname(manifest)}/"
	if not path.starts_with(root) { return base_name(path) }

	return path.slice(root.length(), path.length())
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

fn json_pos(file String, lc LineCol, offset UInt32) JsonPos {
	return JsonPos(file.clone(), lc.line, lc.column, offset.to_int())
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
	// The `diagnostics` of the JSON document, for results that embed them.
	diagnostics List[JsonDiag] = []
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
	packages List[Package]
}

// A project checked with some files read from `overlay` (by absolute path) in place of
// the disk, and whether the check found nothing to report.
export type OverlayChecked {
	project CheckedProject
	clean Bool
}

// Loads and checks the project of the manifest `file` with `overlay`'s texts in place
// of the files they name: the base program of a diff.
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
export fn load_checked_overlay(
	file String,
	overlay Map[String, String],
) OverlayChecked! {
	graph := load_project_overlay(file, overlay.clone())?
	hir := check_project_hir_tests(graph.clone())
	clean := collect_graph_diags(graph).is_empty() and hir.diags.is_empty()
	return ok(
		OverlayChecked(
			CheckedProject(graph, hir, attached_packages(file)),
			clean,
		)
	)
}

// Loads and checks an input for the passes that read the checker's facts (lint rules
// that need types, `ms map`). A manifest brings its tests along when `tests` is true.
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
export fn load_checked(file String, tests Bool) CheckedProject! {
	manifest := file.ends_with("ms.toml") and tests
	graph := load_input(file, manifest, not exists(file.clone()).get_or(true))?
	hir := if manifest {
		check_project_hir_tests(graph.clone())
	} else {
		check_project_hir(graph.clone())
	}
	return ok(CheckedProject(graph, hir, attached_packages(file)))
}

// The report of a check that stops at one resolution error at the top of `shown`.
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
fn resolution_failure(
	shown,
	file,
	msg,
	snippet String,
	at LineCol,
	offset UInt32,
	json_mode,
	with_text Bool,
) CheckReport {
	place := f"{at.line}:{at.column}"
	stderr_txt := f"{shown}:{place}: resolution: {msg}{snippet}\n1 error; fix them and re-run\n"
	if not json_mode {
		return CheckReport(1, "", stderr_txt, [f"{file}:{place}: {msg}"])
	}

	entry := JsonDiag(
		classify_diag("resolution", msg),
		"resolution",
		msg.clone(),
		json_pos(json_file_name(file), at.clone(), offset),
	)
	text JsonText? := if with_text { JsonText("", stderr_txt) } else { null }
	return CheckReport(
		1,
		render(diagnostics_document([entry.clone()], text)),
		"",
		[f"{file}:{place}: {msg}"],
		[entry],
	)
}

// The line of a manifest at `offset` under a caret, as a diagnostic shows it, and the
// line and column of the offset.
// ms: allow_effect std.fs.read
fn manifest_place(path String, offset Int) ManifestPlace {
	raw := read_file(path).wait()
	if raw.is_error() { return ManifestPlace(LineCol(1, 1), "") }

	text := raw.get().into_string() or ""
	table := build_line_table(text)
	at := table.line_col(offset.to_uint32() or 0)
	return ManifestPlace(at.clone(), render_snippet(table, at.clone(), at, false))
}

type ManifestPlace {
	at LineCol
	snippet String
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
		shown := if missing and not is_absolute(file) {
			join([working_directory().get_or(""), file.clone()])
		} else {
			file.clone()
		}
		return resolution_failure(
			shown,
			file,
			msg,
			"",
			LineCol(1, 1),
			0,
			json_mode,
			with_text,
		)
	}

	manifest_problems := graph_res.get().problems.filter(
		p => (p.file.ends_with("ms.toml"))
	)

	if not manifest_problems.is_empty() {
		problem := manifest_problems[0].clone()
		place := manifest_place(problem.file, problem.offset)
		return resolution_failure(
			problem.file,
			problem.file,
			problem.message,
			place.snippet,
			place.at,
			problem.offset.to_uint32() or 0,
			json_mode,
			with_text,
		)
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
	var diag_jsons = List[JsonDiag]()
	var fixes = List[SourceFix]()
	empty_table := build_line_table("")

	for d in all_diags {
		fi := d.span.file.to_int()
		has_mod := fi >= 0 and fi < paths.length()
		fpath := if has_mod { paths[fi].clone() } else { file.clone() }
		fdisp := json_file_name(fpath)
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

		var entry = JsonDiag(
			code.clone(),
			norm_phase.clone(),
			d.message.clone(),
			json_pos(fdisp, start_lc, d.span.start),
		)
		entry.subcode = subcode
		if d.has_end { entry.end = json_pos(fdisp, end_lc, d.span.end) }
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
			entry.fix = JsonFix(
				json_pos(
					fdisp,
					tbl.line_col(d.fix_span.start),
					d.fix_span.start,
				),
				json_pos(
					fdisp,
					tbl.line_col(d.fix_span.end),
					d.fix_span.end,
				),
				d.fix_replacement.clone(),
			)
		}
		diag_jsons.append(entry)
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
		text JsonText? := if with_text { JsonText(stdout_txt, stderr_txt) } else { null }
		report = CheckReport(
			report.code,
			render(diagnostics_document(diag_jsons.clone(), text)),
			"",
			compact,
			diag_jsons.clone(),
		)
	} else if ok_check {
		report = CheckReport(0, stdout_txt, "")
	} else {
		report = CheckReport(1, "", stderr_txt, compact)
	}

	report.fixes = fixes
	report.files = files
	return report
}
