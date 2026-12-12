// Checks one input and renders its diagnostics as text or format-1 JSON, as
// `ms check --only types` does.
import (
	Bytes from "@std/bytes.ms",
	stderr from "@std/io/io.ms",
	env_vars from "@std/os/env.ms",
	exists, read_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	working_directory from "@std/os/process.ms",
	metrics from "@std/os/system.ms",
	Instant, monotonic from "@std/time.ms",

	resolve_cache_root from "./clean_command.ms",
	display_of from "./fmt_command.ms",
	JsonDiag, diagnostics_document from "./report_json.ms",
	MS_VERSION from "./version.ms",
	compiler_id from "@cache/binary_id.ms",
	CacheMode,
	cache_max_bytes_from_env,
	cache_mod_store,
	cache_mod_touch,
	cache_mod_verify_bytes,
	cache_mode_from_env,
	cache_prune,
	open_cache from "@cache/cache.ms",
	check_project_hir,
	check_project_hir_bench,
	check_project_hir_std,
	check_project_hir_tests from "@hir/check_project.ms",
	HirModule from "@hir/hir.ms",
	type_show from "@hir/type_show.ms",
	TY_ERROR,
	TY_ERROR_VAL,
	TY_INT,
	TY_VOID,
	is_nullable_ty,
	is_result_ty,
	nullable_inner,
	result_idx from "@hir/types.ms",
	check_ownership from "@own/check.ms",
	OwnResult from "@own/facts.ms",
	Package from "@project/attach.ms",
	ModCacheConfig,
	ModCacheLog,
	attached_packages,
	collect_graph_diags,
	has_module_cycle,
	hydrate_deferred_asts,
	load_project,
	load_project_cached,
	load_project_with_tests from "@project/loader.ms",
	find_enclosing_manifest from "@project/manifest.ms",
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_FN_DECL,
	NK_INTERFACE_DECL,
	NK_TYPE_ALIAS,
	NK_TYPE_DECL from "@syntax/ast.ms",
	AstHeader, encode_ast from "@syntax/ast_codec.ms",
	LineCol,
	LineTable,
	build_line_table,
	classify_diag,
	classify_subcode,
	normalize_diag_phase,
	render_snippet from "@syntax/diag.ms",
	ProjectGraph from "@syntax/graph.ms",
	Diagnostic, Span from "@syntax/span.ms",
	JsonFix, JsonPos, JsonText, render from "@tooling/json_document.ms",
)

// How a JSON diagnostic names `path`: below the project directory when a manifest
// encloses it, else by its file name alone.
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
export fn json_file_name(path &String) String {
	manifest := find_enclosing_manifest(lexical_path(path).dirname().text)
	if manifest == null { return base_name(path) }

	root := f"{lexical_path(manifest).dirname().text}/"
	if not path.starts_with(root) { return base_name(path) }

	return path.slice(root.length(), path.length())
}

fn base_name(path &String) String {
	var last = -1
	bytes := path.view_bytes()

	for i in 0..bytes.length().to_int_wrapping() {
		b := bytes.get(i.to_uint64_wrapping())
		if b == 47 or b == 92 { last = i }
	}

	if last >= 0 and last + 1 < path.length().to_int_wrapping() {
		return path.slice((last + 1).to_uint64_wrapping(), path.length())
	}

	return path.clone()
}

fn json_pos(file &String, lc &LineCol, offset UInt32) JsonPos {
	return JsonPos(file.clone(), lc.line, lc.column, offset.to_int())
}

fn diag_compare(
	a, b &Diagnostic, paths &List[String], tables &List[LineTable], fallback &String
) Int {
	af := a.span.file.to_int()
	bf := b.span.file.to_int()
	ap := if af >= 0 and af < paths.length().to_int_wrapping() {
		base_name(paths[af])
	} else {
		base_name(fallback)
	}
	bp := if bf >= 0 and bf < paths.length().to_int_wrapping() {
		base_name(paths[bf])
	} else {
		base_name(fallback)
	}
	by_name := ap.compare(bp)
	if by_name != 0 { return by_name }

	alc := if af >= 0 and af < tables.length().to_int_wrapping() {
		tables[af].line_col(a.span.start)
	} else {
		LineCol(1, 1)
	}
	blc := if bf >= 0 and bf < tables.length().to_int_wrapping() {
		tables[bf].line_col(b.span.start)
	} else {
		LineCol(1, 1)
	}
	by_line := alc.line.compare(blc.line)
	if by_line != 0 { return by_line }

	return alc.column.compare(blc.column)
}

fn sort_diags_in_place(
	var diags &List[Diagnostic], paths &List[String], tables &List[LineTable],
	fallback &String
) Void {
	diags.sort((a, b) => diag_compare(a, b, paths, tables, fallback))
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

// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.system.read
fn load_input_cached_full(
	file &String, include_tests, report_times, prune, defer_ast Bool,
	var active_mod_keys &List[String], var wrote_mods &Bool,
	var deferred_raw &List[Bytes], var deferred_headers &List[AstHeader]
) ProjectGraph! {
	mode := cache_mode_from_env()

	if mode == CacheMode.Off {
		if include_tests { return load_project_with_tests(file) }
		return load_project(file)
	}

	var cache = open_cache(
		resolve_cache_root(file), compiler_id(MS_VERSION), mode,
		cache_max_bytes_from_env()
	)

	if cache.mode == CacheMode.Off {
		if include_tests { return load_project_with_tests(file) }
		return load_project(file)
	}

	mod_cfg := ModCacheConfig(
		mod_dir: cache.mod_dir.clone(), compiler_id: cache.compiler_id.clone(),
		read_enabled: mode == CacheMode.On,
		defer_ast_decode: defer_ast and mode == CacheMode.On
	)
	var mod_log = ModCacheLog()
	graph := load_project_cached(file, include_tests, mod_cfg, mod_log)?

	if cache.writable and not mod_log.hit_keys.is_empty() {
		var touched = Set[String]()

		for hk in mod_log.hit_keys {
			if touched.contains(hk) { continue }

			touched.add(hk.clone())
			cache_mod_touch(cache, hk)
		}
	}

	if not mod_log.miss_keys.is_empty() {
		var handled = Set[String]()

		for i in 0..mod_log.miss_keys.length().to_int_wrapping() {
			k := mod_log.miss_keys[i]
			if handled.contains(k) { continue }

			handled.add(k.clone())

			mi := mod_log.miss_mod_indices[i]
			intrinsics := if i < mod_log.miss_intrinsic_specs.length().to_int_wrapping() {
				mod_log.miss_intrinsic_specs[i].clone()
			} else {
				List[String]()
			}
			encoded := encode_ast(graph.modules[mi].ast, intrinsics)
			if mode == CacheMode.Verify {
				cache_mod_verify_bytes(cache, k, encoded)?
			}
			if cache.writable {
				if cache_mod_store(cache, k, encoded) { wrote_mods = true }
			}
		}

		if prune and cache.writable {
			cache_prune(cache, mod_log.all_keys)
		}
	}

	active_mod_keys.extend(mod_log.all_keys)
	if report_times and (mod_log.hits > 0 or not mod_log.miss_keys.is_empty()) {
		void (
			stderr()
			.write(
				f"mod cache: {mod_log.hits} hit, {mod_log.miss_keys.length()} miss\n"
			)
			.get()
		)
	}

	if not mod_log.deferred_raw.is_empty() {
		deferred_raw = mod_log.deferred_raw
		deferred_headers = mod_log.deferred_headers
	}

	return ok(graph)
}

// Loads a project reusing `.msmod` AST cache entries from `.ms-cache`, refreshing hit
// mtimes, verifying on `MS_CACHE=verify`, storing unique misses atomically, and
// optionally pruning when misses are written.
// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.system.read
export fn load_input_cached_with_keys(
	file &String, include_tests, report_times, prune Bool,
	var active_mod_keys &List[String]
) ProjectGraph! {
	var wrote_mods = false
	var unused_raw = List[Bytes]()
	var unused_headers = List[AstHeader]()
	return load_input_cached_full(
		file, include_tests, report_times, prune, false, active_mod_keys, wrote_mods,
		unused_raw, unused_headers
	)
}

// Loads a project reusing `.msmod` AST cache entries and prunes on misses.
// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.system.read
export fn load_input_cached(
	file &String, include_tests, report_times Bool
) ProjectGraph! {
	var unused = List[String]()
	return load_input_cached_with_keys(file, include_tests, report_times, true, unused)
}

// The project graph of an input; an input that does not exist is an error without a
// read.
// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.system.read
fn load_input(
	file &String, manifest, missing, report_times, prune, defer_ast Bool,
	var active_mod_keys &List[String], var wrote_mods &Bool,
	var deferred_raw &List[Bytes], var deferred_headers &List[AstHeader]
) ProjectGraph! {
	if missing { return error(Error("file not found")) }
	return load_input_cached_full(
		file, manifest, report_times, prune, defer_ast, active_mod_keys, wrote_mods,
		deferred_raw, deferred_headers
	)
}

// A project graph and what the checker made of it.
export type CheckedProject {
	graph ProjectGraph
	hir HirModule
	packages List[Package]
}

// Loads and checks an input for read-only inspection passes (`ms search`)
// without creating or pruning `.ms-cache/`. A manifest brings its tests along when
// `tests` is true.
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.system.read
export fn load_checked(file &String, tests Bool) CheckedProject! {
	manifest := file.ends_with("ms.toml") and tests
	if not exists(file.clone())? { return error(Error("file not found")) }

	graph := if manifest {
		load_project_with_tests(file)?
	} else {
		load_project(file)?
	}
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
	shown, file, msg, snippet &String, at &LineCol, offset UInt32, json_mode,
	with_text Bool
) CheckReport {
	place := f"{at.line}:{at.column}"
	stderr_txt := f"{shown}:{place}: resolution: {msg}{snippet}\n1 error; fix them and re-run\n"
	if not json_mode {
		return CheckReport(1, "", stderr_txt, [f"{file}:{place}: {msg}"])
	}

	entry := JsonDiag(
		classify_diag("resolution", msg), "resolution", msg.clone(),
		json_pos(json_file_name(file), at.clone(), offset)
	)
	text JsonText? := if with_text { JsonText("", stderr_txt) } else { null }
	return CheckReport(
		1, render(diagnostics_document([entry.clone()], text)), "",
		[f"{file}:{place}: {msg}"], [entry]
	)
}

// The line of a manifest at `offset` under a caret, as a diagnostic shows it, and the
// line and column of the offset.
// ms: allow_effect std.fs.read
fn manifest_place(path &String, offset UInt32) ManifestPlace! {
	raw := read_file(path).wait()
	if raw.is_error() {
		return error(
			Error(
				f"cannot read {path} to show the error: {raw.err().message}"
			)
		)
	}

	text := raw.get().decode_utf8()
	if text == null { return error(Error(f"{path} is not valid UTF-8")) }

	table := build_line_table(text)
	at := table.line_col(offset)
	return ok(ManifestPlace(at.clone(), render_snippet(table, at.clone(), at, false)))
}

type ManifestPlace {
	at LineCol
	snippet String
}

// Why an input could not be loaded: where the error is shown, the input as named, the
// message, and the snippet that follows it, with the line, column and byte offset the
// snippet points at.
export type LoadFailure {
	shown, file, message, snippet String
	at LineCol = LineCol(1, 1)
	offset UInt32 = 0
}

// What one check of an input found, before any rendering. The module lists are indexed
// by module id, so a diagnostic's file number reads them directly.
export type CheckedInput {
	file String
	manifest Bool
	// Set when the input could not be loaded; nothing else is filled then.
	failure LoadFailure?
	paths, sources List[String] = []
	// Which modules are bundled standard-library modules.
	stdlib List[Bool] = []
	// The ids of the user modules, in load order.
	user_ids List[Int] = []
	// The directory debug info is relative to.
	dir String = ""
	// The checker's facts; null when the project graph's own diagnostics stopped the
	// check.
	hir HirModule?
	// Ownership analysis facts computed alongside `hir` when checking succeeded
	// cleanly.
	own OwnResult?
	// The graph `hir` was made from and the packages attached to it, for the passes
	// that read both (lint); null with `hir`.
	graph ProjectGraph?
	packages List[Package] = []
	diags List[Diagnostic] = []
	// Active `.msmod` cache keys loaded for this input so `build_unit` pins them
	// alongside `.o` keys during combined LRU pruning.
	mod_keys List[String] = []
}

// Whether the check found something to report.
fn CheckedInput.failed() Bool => self.failure != null or not self.diags.is_empty()

// ms: allow_effect std.env.read
fn load_failure(file &String, missing Bool, message &String) LoadFailure {
	// The path is only shown: when the working directory cannot be read, the path stays
	// as given.
	cwd := working_directory()
	shown := if missing and not lexical_path(file).is_absolute() and not cwd.is_error() {
		lexical_path(cwd.get()).join([file.clone()]).text
	} else {
		file.clone()
	}
	return LoadFailure(shown, file.clone(), message.clone(), "")
}

// Whether `ret` is an allowed return type for `fn main()`: `Void`, `Int`, `Void!`,
// or `Int?!`.
fn main_result_ok(hir &HirModule, ret UInt32) Bool {
	if ret == TY_ERROR or ret == TY_VOID or ret == TY_INT { return true }
	if not is_result_ty(ret) { return false }

	ri := result_idx(ret)
	if (
		ri >= hir.result_oks.length().to_int_wrapping()
		or ri >= hir.result_errs.length().to_int_wrapping()
	) {
		return false
	}

	ok_ty := hir.result_oks[ri]
	err_ty := hir.result_errs[ri]
	err_ok := err_ty == TY_ERROR_VAL or type_show(hir, err_ty) == "Error"
	if not err_ok { return false }
	if ok_ty == TY_VOID { return true }

	return is_nullable_ty(ok_ty) and nullable_inner(ok_ty) == TY_INT
}

// Validates the entry module's `main` declaration. With `declared_only`, a module
// that declares no `main` is left alone (`ms check` of a library or test file).
fn require_entry_main(
	graph &ProjectGraph, hir &HirModule, declared_only Bool
) Diagnostic? {
	if graph.modules.is_empty() { return null }

	entry := graph.modules[0]
	var problem = ""
	var span = Span(entry.id, 0, 0)
	var found = false

	for decl in entry.ast.decls {
		tag := entry.ast.tag(decl)

		if tag == NK_CONST_DECL {
			if entry.ast.strings.get(entry.ast.lhs(decl)) != "main" { continue }

			found = true
			span = entry.ast.span(decl).clone()
			problem = "main is a constant, so rename it and declare 'fn main() Void { ... }'"
			break
		}

		if (
			tag == NK_TYPE_DECL or tag == NK_ENUM_DECL or tag == NK_INTERFACE_DECL
			or tag == NK_TYPE_ALIAS
		) {
			if entry.ast.strings.get(entry.ast.lhs(decl)) != "main" { continue }

			found = true
			span = entry.ast.span(decl).clone()
			problem = "main is declared as a type, so rename it and declare 'fn main() Void { ... }'"
			break
		}

		if tag != NK_FN_DECL { continue }

		ex := entry.ast.rhs(decl).to_int()
		pcount := entry.ast.extra[ex + 2].to_int()
		recv_idx := ex + 3 + pcount * 2 + 1
		has_recv := (
			recv_idx < entry.ast.extra.length().to_int_wrapping()
			and entry.ast.extra[recv_idx] != 0
		)
		if has_recv { continue }
		if entry.ast.strings.get(entry.ast.lhs(decl)) != "main" { continue }

		found = true
		span = entry.ast.span(decl).clone()

		if not entry.ast.type_params(decl).is_empty() {
			problem = "main cannot be generic, so remove its type parameters"
			break
		}

		if pcount > 0 {
			problem = "main takes no parameters, so remove them (read program arguments through the standard cli module)"
			break
		}

		for f in hir.funcs {
			if f.name != "main" or f.span.file != entry.id { continue }

			if not main_result_ok(hir, f.ret_type) {
				shown := type_show(hir, f.ret_type)
				problem = f"main returns {shown}, so return Void, Void! (an error prints and exits 1), Int?!, or an Int exit status"
			}

			break
		}

		break
	}

	if not found {
		if declared_only { return null }

		problem = "no main function is declared, so add 'fn main() Void { ... }'"
	}

	if problem.is_empty() { return null }

	return Diagnostic("type", span, f"entry must declare fn main; {problem}")
}

// `MS_BUILD_TIMES` set to anything other than `0` prints per-phase durations to stderr.
// ms: allow_effect std.env.read
export fn build_times_enabled() Bool {
	env := env_vars().get_or(Map[String, String]())
	raw := (env.get("MS_BUILD_TIMES") or "").trim()
	return not raw.is_empty() and raw != "0"
}

// Prints the elapsed time since `mark` under `label` when `enabled`, and advances
// `mark`.
// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
export fn report_time_step(enabled Bool, label &String, var mark &Instant) Void {
	if not enabled { return }

	now_mark := monotonic()
	raw_ns := now_mark.difference(mark).nanos
	elapsed_ns := if raw_ns < 0 { 0 } else { raw_ns }
	tenths := elapsed_ns / 100000
	whole := tenths / 10
	frac := tenths % 10
	void stderr().write(f"ms build: {label} {whole}.{frac} ms\n").get()
	mark = now_mark
}

// Loads `file` and runs the checks once: the graph's own diagnostics, else the checker
// and the ownership pass. `all_std` also checks every bundled standard-library body.
// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.system.read
export fn check_input(file &String, all_std Bool) CheckedInput => check_input_tests(
	file, all_std, file.ends_with("ms.toml")
)

// As `check_input_tests(file, false, false)`, and requires the entry module to declare
// a usable `fn main()` (for `ms build` and `ms run`).
// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.system.read
export fn check_input_entry(file &String) CheckedInput => check_input_with_entry(
	file, false, false, true, false
)

// As `check_input`; `tests` also loads and checks the discovered tests of a manifest.
// `ms build` and `ms run` of a manifest pass false: their program is the entry alone.
// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.system.read
export fn check_input_tests(file &String, all_std, tests Bool) CheckedInput => (
	check_input_with_entry(file, all_std, tests, false, false)
)

// As `check_input_tests`, but the program's entry runs the `bench` blocks, found the
// same way, instead of the `test` blocks (`ms bench`). A single file loads its own.
// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.system.read
export fn check_input_bench(file &String) CheckedInput => (
	check_input_with_entry(file, false, true, false, true)
)

// A loaded project graph ready either for a `.mslink` manifest lookup or for full
// type and ownership checking via `check_loaded_graph`.
export type LoadedGraph {
	file String
	manifest Bool
	// Non-null when loading, manifest parsing, or graph validation already failed.
	early CheckedInput?
	graph ProjectGraph?
	mod_keys List[String] = []
	wrote_mods Bool = false
	// The entry runs the `bench` blocks.
	bench Bool = false
	deferred_raw List[Bytes] = []
	deferred_headers List[AstHeader] = []
}

fn fill_input_modules(var input &CheckedInput, graph &ProjectGraph) Void {
	var max_id = -1
	for m in graph.modules {
		if m.id.to_int() > max_id { max_id = m.id.to_int() }
	}
	input.paths = [""].repeated((max_id + 1).to_uint64_wrapping())
	input.sources = [""].repeated((max_id + 1).to_uint64_wrapping())
	input.stdlib = [false].repeated((max_id + 1).to_uint64_wrapping())
	input.dir = if graph.modules.is_empty() {
		lexical_path(input.file).dirname().text
	} else {
		lexical_path(graph.modules[0].path).dirname().text
	}

	for m in graph.modules {
		id := m.id.to_int()
		input.paths[id.to_uint64_wrapping()] = m.path.clone()
		input.sources[id.to_uint64_wrapping()] = m.source.clone()
		input.stdlib[id.to_uint64_wrapping()] = m.is_stdlib
		if not m.is_stdlib { input.user_ids.append(id) }
	}
}

// Loads `file`'s project graph and checks manifest/graph diagnostics without running
// type checking or ownership analysis, so builds can probe `.mslink` before checking.
// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.system.read
export fn load_graph_for_build(file &String, tests, prune Bool) LoadedGraph => (
	load_graph(file, tests, prune, false, true)
)

// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.system.read
fn load_graph(file &String, tests, prune, bench, defer_ast Bool) LoadedGraph {
	report := build_times_enabled()
	var mark = monotonic()
	manifest := file.ends_with("ms.toml")
	found := exists(file.clone())

	if found.is_error() {
		message := f"cannot check whether {file} exists: {found.err().message}"
		return LoadedGraph(
			file.clone(),
			manifest,
			CheckedInput(
				file.clone(), manifest,
				LoadFailure(file.clone(), file.clone(), message, "")
			),
			null,
		)
	}

	missing := not found.get()
	var active_mod_keys = List[String]()
	var wrote_mods = false
	var deferred_raw = List[Bytes]()
	var deferred_headers = List[AstHeader]()
	graph_res := load_input(
		file, (manifest and tests) or bench, missing, report, prune, defer_ast,
		active_mod_keys, wrote_mods, deferred_raw, deferred_headers
	)
	report_time_step(report, "  load", mark)

	if graph_res.is_error() {
		msg := if missing {
			f"file not found: {file}; check the path, pass a .ms file or a project ms.toml, and run from the directory that contains it"
		} else {
			graph_res.err().message.clone()
		}
		return LoadedGraph(
			file.clone(), manifest,
			CheckedInput(file.clone(), manifest, load_failure(file, missing, msg)), null
		)
	}

	if graph := graph_res {
		return finish_loaded_graph(
			file, manifest, graph, active_mod_keys, wrote_mods, bench, deferred_raw,
			deferred_headers
		)
	}

	return LoadedGraph(
		file.clone(),
		manifest,
		CheckedInput(
			file.clone(), manifest, load_failure(file, false, "project graph missing")
		),
		null,
	)
}

// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
fn finish_loaded_graph(
	file &String, manifest Bool, graph ProjectGraph, active_mod_keys &List[String],
	wrote_mods, bench Bool, deferred_raw List[Bytes], deferred_headers List[AstHeader]
) LoadedGraph {
	manifest_problems := graph.problems.filter(p => (p.file.ends_with("ms.toml")))

	if not manifest_problems.is_empty() {
		problem := manifest_problems[0].clone()

		// an offset is a byte position in the file, so it is never negative
		offset := problem.offset.to_uint32()
		if offset == null {
			return LoadedGraph(
				file.clone(),
				manifest,
				CheckedInput(
					file.clone(),
					manifest,
					load_failure(
						file,
						false,
						f"{problem.file}: {problem.message} (offset {problem.offset} is negative)",
					),
				),
				null,
			)
		}

		placed := manifest_place(problem.file, offset)
		if placed.is_error() {
			return LoadedGraph(
				file.clone(),
				manifest,
				CheckedInput(
					file.clone(),
					manifest,
					load_failure(
						file, false,
						f"{problem.file}: {problem.message} ({placed.err().message})"
					),
				),
				null,
			)
		}

		place := placed.get()
		return LoadedGraph(
			file.clone(),
			manifest,
			CheckedInput(
				file.clone(),
				manifest,
				LoadFailure(
					problem.file.clone(), problem.file.clone(), problem.message.clone(),
					place.snippet.clone(), place.at.clone(), offset
				),
			),
			null,
		)
	}

	// Clean graphs with no problems, no load diagnostics, and no user import cycles
	// are guaranteed to produce zero `collect_graph_diags` diagnostics, so keep
	// deferred `.msmod` ASTs undecoded for `.mslink` probing.
	if (
		not deferred_raw.is_empty() and graph.problems.is_empty()
		and graph.diags.is_empty() and not has_module_cycle(graph)
	) {
		return LoadedGraph(
			file.clone(), manifest, null, graph, active_mod_keys.clone(), wrote_mods,
			bench, deferred_raw, deferred_headers
		)
	}

	var ready_graph = graph
	var raw_to_hydrate = deferred_raw
	if not raw_to_hydrate.is_empty() {
		void hydrate_deferred_asts(ready_graph, raw_to_hydrate, deferred_headers)
	}

	var graph_diags = collect_graph_diags(ready_graph)

	if not graph_diags.is_empty() {
		var input = CheckedInput(file.clone(), manifest, null)
		input.mod_keys = active_mod_keys.clone()
		fill_input_modules(input, ready_graph)

		tables := input.sources.map(source => build_line_table(source))
		sort_diags_in_place(graph_diags, input.paths, tables, file)
		input.diags = graph_diags
		return LoadedGraph(file.clone(), manifest, input, null)
	}

	return LoadedGraph(
		file.clone(), manifest, null, ready_graph, active_mod_keys.clone(), wrote_mods,
		bench
	)
}

// Adds the ownership facts and diagnostics to `input` when the checker found nothing
// that stops the analysis.
// ms: allow_effect std.system.read
fn attach_ownership(var input &CheckedInput, hir &HirModule) Void {
	if input.diags.any(d => d.late == false) { return }

	tables := input.sources.map(source => build_line_table(source))
	m_res := metrics()
	own_workers := if m_res.is_ok() { m_res.get().available_parallelism } else { 1 }
	own := check_ownership(hir, tables, input.sources, own_workers.to_int_wrapping())

	if not own.diags.is_empty() {
		input.diags = input.diags.filter(
			d => not (d.late and d.message.starts_with("local binding "))
		)
		input.diags.extend(own.diags)
	}

	input.own = own
}

// The check of a test graph whose facts `hir` already holds: its diagnostics, and the
// ownership facts when it has none that stop the analysis.
// ms: allow_effect std.system.read
export fn check_test_facts(
	file &String, graph &ProjectGraph, hir &HirModule
) CheckedInput {
	var input = CheckedInput(file.clone(), false, null)
	fill_input_modules(input, graph)
	input.diags = hir.diags.clone()
	attach_ownership(input, hir)
	return input
}

// Finishes type checking, ownership analysis, and optional entry `main` validation
// on a graph returned by `load_graph_for_build`.
// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.system.read
export fn check_loaded_graph(
	loaded LoadedGraph, all_std, tests, need_main Bool
) CheckedInput {
	early := loaded.early
	if early != null { return early.clone() }

	var loaded_state = loaded
	if loaded_state.graph == null {
		return CheckedInput(
			loaded_state.file.clone(), loaded_state.manifest,
			load_failure(loaded_state.file, false, "project graph missing")
		)
	}

	report := build_times_enabled()
	var mark = monotonic()

	if not loaded_state.deferred_raw.is_empty() {
		raw_g := loaded_state.graph

		if raw_g != null {
			// Deferred modules hold empty placeholder `ast_new()` shells, so cloning
			// before hydration copies zero AST nodes while `loaded_state.deferred_raw`
			// is moved and cleared in place.
			var g = raw_g.clone()
			if hydrate_deferred_asts(
				g, loaded_state.deferred_raw, loaded_state.deferred_headers
			) {
				report_time_step(report, "  hydrate", mark)
			}
			loaded_state.deferred_headers = []
			loaded_state.graph = g
		}
	}

	graph := loaded_state.graph
	if graph == null {
		return CheckedInput(
			loaded_state.file.clone(), loaded_state.manifest,
			load_failure(loaded_state.file, false, "project graph missing")
		)
	}

	var input = CheckedInput(loaded_state.file.clone(), loaded_state.manifest, null)
	input.mod_keys = loaded_state.mod_keys.clone()
	fill_input_modules(input, graph)

	hir := if loaded_state.bench {
		check_project_hir_bench(graph)
	} else if loaded_state.manifest and tests {
		check_project_hir_tests(graph)
	} else if all_std {
		check_project_hir_std(graph)
	} else {
		check_project_hir(graph)
	}
	report_time_step(report, "  check", mark)
	input.diags = hir.diags.clone()
	attach_ownership(input, hir)
	report_time_step(report, "  own", mark)

	if input.diags.is_empty() {
		entry_err := require_entry_main(graph, hir, not need_main)
		if entry_err != null { input.diags.append(entry_err) }
	}

	input.hir = hir
	input.graph = graph.clone()
	input.packages = attached_packages(loaded_state.file)
	return input
}

// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.system.read
fn check_input_with_entry(
	file &String, all_std, tests, need_main, bench Bool
) CheckedInput {
	loaded := load_graph(file, tests, not need_main, bench, false)
	return check_loaded_graph(loaded, all_std, tests, need_main)
}

// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.system.read
export fn check_file_report(
	file &String, json_mode, with_text Bool
) CheckReport => check_file_report_std(file, json_mode, with_text, false)

// As `check_file_report`; `all_std` also checks every bundled standard-library body.
// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.system.read
export fn check_file_report_std(
	file &String, json_mode, with_text, all_std Bool
) CheckReport => render_input(check_input(file, all_std), json_mode, with_text)

// As `check_file_report_std`, with the paths in the text shown relative to `shown_from`
// (when it is not empty) the way a collection of inputs shows them.
// ms: allow_effect std.clock.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.system.read
export fn check_file_report_shown(
	file &String, json_mode, with_text, all_std Bool, shown_from &String
) CheckReport {
	return render_input(check_input(file, all_std), json_mode, with_text, shown_from)
}

// `path` relative to `from` when `from` is given (the way a collection shows paths).
fn shown_path(path, from &String) String {
	return if from.is_empty() { path.clone() } else { display_of(path, from) }
}

// The report of a check: its diagnostics as text, or as the format-1 JSON document.
// ms: allow_effect std.env.read
// ms: allow_effect std.fs.read
export fn render_input(
	input &CheckedInput, json_mode, with_text Bool, shown_from &String = ""
) CheckReport {
	file := input.file.clone()
	failure := input.failure
	if failure != null {
		return resolution_failure(
			failure.shown, failure.file, failure.message, failure.snippet, failure.at,
			failure.offset, json_mode, with_text
		)
	}

	paths := input.paths
	tables := input.sources.map(source => build_line_table(source))
	all_diags := input.diags
	var text_lines = List[String]()
	var compact = List[String]()
	var diag_jsons = List[JsonDiag]()
	var fixes = List[SourceFix]()
	empty_table := build_line_table("")

	for d in all_diags {
		fi := d.span.file.to_int()
		has_mod := fi >= 0 and fi < paths.length().to_int_wrapping()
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
		shown := shown_path(fpath, shown_from)
		compact.append(f"{shown}:{start_lc.line}:{start_lc.column}: {d.message}")
		text_lines.append(
			f"{shown}:{start_lc.line}:{start_lc.column}: {norm_phase}: {d.message}{snip}"
		)

		var entry = JsonDiag(
			code.clone(), norm_phase.clone(), d.message.clone(),
			json_pos(fdisp, start_lc, d.span.start)
		)
		entry.subcode = subcode
		if d.has_end { entry.end = json_pos(fdisp, end_lc, d.span.end) }
		if d.has_fix and has_mod and not input.stdlib[fi] {
			fixes.append(SourceFix(
				fpath.clone(), d.fix_span.start.to_int(), d.fix_span.end.to_int(),
				d.fix_replacement.clone()
			))
		}
		if d.has_fix {
			entry.fix = JsonFix(
				json_pos(fdisp, tbl.line_col(d.fix_span.start), d.fix_span.start),
				json_pos(fdisp, tbl.line_col(d.fix_span.end), d.fix_span.end),
				d.fix_replacement.clone()
			)
		}
		diag_jsons.append(entry)
	}

	ok_check := all_diags.is_empty()
	mod_noun := if input.user_ids.length() == 1 { "module" } else { "modules" }
	shown_file := shown_path(file, shown_from)
	stdout_txt := if ok_check {
		if file.ends_with("ms.toml") {
			f"Checked {shown_file} ({input.user_ids.length()} {mod_noun})\n"
		} else {
			f"Checked {shown_file}\n"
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
		for id in input.user_ids {
			files.append(CheckedFile(paths[id].clone(), input.sources[id].clone()))
		}
	}

	var report = CheckReport(if ok_check { 0 } else { 1 }, "", "")

	if json_mode {
		text JsonText? := if with_text { JsonText(stdout_txt, stderr_txt) } else { null }
		report = CheckReport(
			report.code, render(diagnostics_document(diag_jsons.clone(), text)), "",
			compact, diag_jsons.clone()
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
