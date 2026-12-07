// ms: allow_effect std.clock.sleep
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
// ms: allow_effect std.random.read
// ms: allow_effect std.system.read

// `ms1`: self-hosted Manuscript compiler CLI (Stage 1a vertical slice).
import (
	Bytes from "@std/bytes.ms",
	Arg, Command, Flag, FlagKind, UsageStyle, command from "@std/cli/command.ms",
	Promise, promise from "@std/concurrency/promise.ms",
	panic from "@std/core.ms",
	JsonValue from "@std/data/json.ms",
	stderr, stdout from "@std/io/io.ms",
	arguments, environment, working_directory from "@std/os/env.ms",
	exists,
	read_file,
	remove,
	stat,
	temporary_directory,
	write_file from "@std/os/fs.ms",
	dirname, join, normalize from "@std/os/path.ms",
	RunOptions, SpawnOptions, Stdio, run, spawn from "@std/os/process.ms",
	Os, metrics, os, system_info from "@std/os/system.ms",
	host_tree, walk from "@std/os/tree.ms",
	Duration,
	Instant,
	milliseconds,
	monotonic,
	nanoseconds,
	now,
	parse_duration from "@std/time.ms",

	BenchOptions,
	BenchOutcome,
	BenchReport,
	BenchRun,
	DEFAULT_TIMEOUT_NS,
	bench_problem,
	compare_baseline,
	describe_limit,
	describe_stats,
	fail_over_of,
	measurement,
	read_baseline,
	unknown_bench_problem from "./bench_report.ms",
	CguKeyIndex,
	build_cgu_key_index,
	cranelift_cgu_key_indexed,
	cranelift_common_key_indexed,
	cranelift_object_key,
	decode_link_manifest,
	encode_link_manifest,
	link_manifest_key,
	llvm_cgu_key_indexed,
	llvm_common_key_indexed,
	llvm_object_key,
	resolve_lib_identity,
	tables_set_key_with_id from "./cache_keys.ms",
	check_command from "./check_command.ms",
	CheckedInput,
	build_times_enabled,
	check_file_report,
	check_input,
	check_input_bench,
	check_input_entry,
	check_loaded_graph,
	json_file_name,
	load_graph_for_build,
	load_input_cached,
	render_input,
	report_time_step from "./check_file.ms",
	clean_command, resolve_cache_root from "./clean_command.ms",
	explain_command, looks_like_code from "./explain_command.ms",
	fmt_command from "./fmt_command.ms",
	dev_command, search_command from "./guide_command.ms",
	help_route from "./help_command.ms",
	init_command from "./init_command.ms",
	resolve_invocation from "./invocation.ms",
	Layout, discover, use_installed_stdlib from "./layout.ms",
	map_command from "./map_command.ms",
	add_command, install_command, remove_command from "./package_commands.ms",
	ProfileRequest,
	discard_bundle,
	new_bundle,
	profile_failure,
	profile_program from "./profile_command.ms",
	DEFAULT_TOP from "./profile_folded.ms",
	BuildArtifact,
	BuildDocument,
	BuildMetadata,
	JsonDiag,
	RunDocument,
	render_build,
	render_run from "./report_json.ms",
	TestOptions,
	decode_test_records,
	empty_report,
	first_fault,
	listing_report,
	no_match_report,
	option_problem,
	report_tests,
	select_names,
	select_tests,
	shuffle_plan,
	test_environment,
	unknown_test_report from "./test_report.ms",
	usage_problem from "./usage.ms",
	MS_VERSION from "./version.ms",
	wait_for_change, watch_loop, watch_signature, watched_paths from "./watch.ms",
	compiler_id from "@cache/binary_id.ms",
	Cache,
	CacheMode,
	cache_link_lookup,
	cache_link_store,
	cache_link_verify_bytes,
	cache_lookup,
	cache_max_bytes_from_env,
	cache_mode_from_env,
	cache_prune,
	cache_store,
	cache_verify_bytes,
	open_cache from "@cache/cache.ms",
	LlvmCguShared,
	emit_llvm_common_cgu_ir,
	emit_llvm_ir,
	emit_llvm_tables_set_ir,
	emit_llvm_worker_cgu_ir,
	prepare_llvm_cgu_shared from "@emit/emit_llvm.ms",
	compile_llvm_ir, compile_llvm_ir_batch from "@emit/llvm_ffi.ms",
	emit_cl_tables_set from "@emit_cl/cl_tables.ms",
	emit_cl_cgu,
	emit_cl_common_cgu,
	emit_cranelift_object_with_debug,
	preload_cranelift from "@emit_cl/emit_cl.ms",
	check_ast from "@hir/check.ms",
	check_project_hir_tests from "@hir/check_project.ms",
	HirModule from "@hir/hir.ms",
	check_workspace from "@hir/workspace.ms",
	link_object_files,
	link_objects,
	link_tuning,
	runtime_link_args from "@link/link.ms",
	lsp_command from "@lsp/command.ms",
	C_ABI_AAPCS64, C_ABI_APPLE_ARM64, C_ABI_SYSV, C_ABI_WIN64 from "@mir/c_call.ms",
	MirCgu, MirCguPlan, build_cgu_plan, should_split_module from "@mir/cgu.ms",
	count_ops from "@mir/count_ops.ms",
	insert_stack_checks from "@mir/depth.ms",
	lower_hir_with_own from "@mir/lower.ms",
	MirModule from "@mir/mir.ms",
	print_mir from "@mir/print.ms",
	reachable_stubs from "@mir/stubs.ms",
	verify_mir from "@mir/verify.ms",
	prune_dead_funcs from "@opt/inline.ms",
	grow_module_strings, optimize_mir from "@opt/opt.ms",
	check_ownership from "@own/check.ms",
	OwnResult from "@own/facts.ms",
	load_project_files_with_tests from "@project/loader.ms",
	find_enclosing_manifest from "@project/manifest.ms",
	ProjectGraph from "@syntax/graph.ms",
	parse from "@syntax/parser.ms",
	JsonPos, render from "@tooling/json_document.ms",
)

fn drops_enabled() Bool => (
	environment().get_or(Map[String, String]()).get("MS_DROPS") != "0"
)

fn note(msg String) Void {
	void stderr().write(f"{msg}\n").get()
}

// The C ABI of the host, which is the target: how a C struct crosses a call.
fn host_c_abi() Int {
	// Windows on arm64 passes non-variadic structs as AAPCS64 does.
	if system_info().architecture == "arm64" {
		return if os() == Os.Macos { C_ABI_APPLE_ARM64 } else { C_ABI_AAPCS64 }
	}
	if os() == Os.Windows { return C_ABI_WIN64 }

	return C_ABI_SYSV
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

// Prints the lowered program: `mir` or `ir` (LLVM IR); to `out_file` when it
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

	if hir.diags.any(d => not d.late) {
		for d in hir.diags {
			if not d.late { note(f"{path}:{d.span.start}: {d.phase}: {d.message}") }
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

	if not hir.diags.is_empty() {
		for d in hir.diags {
			note(f"{path}:{d.span.start}: {d.phase}: {d.message}")
		}
		return 1
	}

	var mir = lower_hir_with_own(hir, own, drops_enabled())
	mir.c_abi = host_c_abi()

	if opt {
		opt_res := optimize_mir(mir)

		if opt_res.is_error() {
			note(opt_res.err().message)
			return 1
		}

		mir = opt_res.get()

		_checked := insert_stack_checks(mir)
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

// A directory under the temporary one, removed whole when its owner is closed, also
// when the command is cancelled, so no run leaves anything behind.
type ScratchDir {
	path String
}

fn move ScratchDir.close() Void! {
	return remove(self.path.clone(), recursive: true)
}

fn scratch_dir(prefix String) ScratchDir! {
	return ok(ScratchDir(temporary_directory(prefix)?))
}

type LoadedUnit {
	hir HirModule
	dwarf_dir String
	file_paths List[String]
	file_sources List[String]
	own OwnResult? = null
	mod_keys List[String] = []
	// Each block counts the operations it runs (`ms bench --ops`).
	count_ops Bool = false
}

// The unit to build from a clean check.
fn unit_of(move input CheckedInput) LoadedUnit {
	return LoadedUnit(
		hir: (input.hir or panic("a clean check has facts")).clone(),
		own: input.own.clone(),
		dwarf_dir: input.dir.clone(),
		file_paths: input.paths.clone(),
		file_sources: input.sources.clone(),
		mod_keys: input.mod_keys.clone(),
	)
}

// The unit of `path`, checked once; a failed check is the error, worded as `ms check`
// words it.
fn load_unit_for(path String) LoadedUnit! {
	if path != "/dev/stdin" {
		input := check_input_entry(path)

		if input.failed() {
			report := render_input(input, false, false)
			return error(Error(report.err.trim_end().clone()))
		}

		return ok(unit_of(input))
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
		return ok(check_project_hir_tests(load_input_cached(path, true, false)?))
	}

	unit := load_unit_for(path)?
	return ok(unit.hir)
}

type JsonBuildResult {
	// Non-ok when lowering, codegen, or linking failed (`build_error`).
	built Result[Void, Error]
	// Non-null when loading or type/ownership checking failed (`compile_error`).
	compile_failed CheckedInput? = null
}

fn force_split_enabled() Bool => (
	(environment().get_or(Map[String, String]()).get("MS_CGU_SPLIT") or "") == "1"
)

fn backend_lib_path(files Layout, level String) String {
	if level == "debug" { return files.cranelift.clone() }
	return files.llvm.clone()
}

fn compute_link_key(
	cache Cache,
	files Layout,
	graph ProjectGraph,
	level String,
	tests,
	need_main Bool,
) String {
	if (
		cache.mode == CacheMode.Off
		or not graph.problems.is_empty()
		or not graph.diags.is_empty()
		or graph.modules.is_empty()
	) {
		return ""
	}

	backend_lib := backend_lib_path(files, level)
	if backend_lib.is_empty() { return "" }

	return link_manifest_key(
		cache.compiler_id,
		resolve_lib_identity(backend_lib),
		host_triple(),
		level,
		tests,
		need_main,
		drops_enabled(),
		force_split_enabled(),
		graph,
	)
}

fn resolve_extra_libs(
	uses_runtime Bool,
	link_libs List[String],
	files Layout,
) List[String]! {
	var extra_libs = List[String]()
	extra_libs.extend(link_libs)

	if uses_runtime {
		rt_env := environment().get_or(Map[String, String]()).get("MS_RUNTIME") or ""

		if not rt_env.is_empty() {
			sep := if os() == Os.Windows { ";" } else { ":" }

			for item in rt_env.split(sep) {
				trimmed := item.trim()
				if not trimmed.is_empty() {
					extra_libs.append(trimmed.clone())
				}
			}
		} else {
			rt_dir := runtime_directory(files.runtime, link_libs.contains("--static"))
			if rt_dir == "" {
				return error(
					Error(
						"the runtime archives were not found; set MS_RUNTIME_DIR, run ms1 from <prefix>/bin with <prefix>/lib/ms beside it, or build it with `make ms1` and run it from the repository"
					)
				)
			}

			rt_res := runtime_link_args(rt_dir)
			if rt_res.is_error() { return error(rt_res.err().clone()) }

			extra_libs.extend(rt_res.get())
		}
	}

	return ok(extra_libs)
}

// Probes `.mslink` and every referenced `.o` file in `obj/`; on a full hit links
// straight via `lld` and returns `ok(true)`, bypassing check/own/lower/opt/emit.
fn try_link_from_manifest(
	cache Cache,
	prog_key,
	output,
	level String,
	link_libs,
	mod_keys List[String],
	wrote_mods Bool,
	files Layout,
	report Bool,
	var mark Instant,
) Bool! {
	if cache.mode != CacheMode.On or prog_key.is_empty() { return ok(false) }

	raw := cache_link_lookup(cache, prog_key)
	if raw == null { return ok(false) }

	manifest := decode_link_manifest(raw)
	if manifest == null { return ok(false) }

	var obj_paths = List[String](reserve: manifest.obj_keys.length())

	for k in manifest.obj_keys {
		hit := cache_lookup(cache, k)
		if hit == null { return ok(false) }

		obj_paths.append(hit)
	}

	extra_libs := resolve_extra_libs(manifest.uses_runtime, link_libs, files)?
	if report { note(f"link cache: hit ({obj_paths.length()} objs)") }
	report_time_step(report, "link-cache", mark)
	link_object_files(obj_paths, output, files.lld, extra_libs, link_tuning(level))?
	report_time_step(report, "link", mark)
	if wrote_mods {
		prune_build_cache(cache, manifest.obj_keys, mod_keys, prog_key)
	}
	return ok(true)
}

// Verifies (in `CacheMode.Verify`) and stores `.mslink` (when every `.o` is cached
// and the cache is writable), then prunes `.ms-cache/` pinning all active keys.
fn finish_link_manifest(
	var cache Cache,
	link_key String,
	uses_runtime Bool,
	obj_keys,
	mod_keys List[String],
	all_objs_cached Bool,
) Void! {
	if cache.mode == CacheMode.Off { return ok(void) }

	if not link_key.is_empty() and not obj_keys.is_empty() {
		payload := encode_link_manifest(uses_runtime, obj_keys)
		if cache.mode == CacheMode.Verify {
			cache_link_verify_bytes(cache, link_key, payload)?
		}
		if all_objs_cached and cache.writable {
			void cache_link_store(cache, link_key, payload)
		}
	}

	prune_build_cache(cache, obj_keys, mod_keys, link_key)
}

// Builds `path` into the executable `output`; the error says why it could not.
fn build_file(path, output, level String, link_libs List[String]) Void! {
	report := build_times_enabled()
	var mark = monotonic()

	if path == "/dev/stdin" {
		unit := load_unit_for(path)?
		report_time_step(report, "frontend", mark)
		return build_unit(unit, path, output, level, link_libs, "")
	}

	loaded := load_graph_for_build(path, false, false)
	early := loaded.early

	if early != null {
		rep := render_input(early, false, false)
		return error(Error(rep.err.trim_end().clone()))
	}

	graph := loaded.graph
	var link_key = ""

	if graph != null and cache_mode_from_env() != CacheMode.Off {
		files := discover()
		cache := open_build_cache(path)
		link_key = compute_link_key(cache, files, graph, level, false, true)
		if try_link_from_manifest(
			cache,
			link_key,
			output,
			level,
			link_libs,
			loaded.mod_keys,
			loaded.wrote_mods,
			files,
			report,
			mark,
		)? {
			return ok(void)
		}
	}

	checked := check_loaded_graph(loaded, false, false, true)

	if checked.failed() {
		rep := render_input(checked, false, false)
		return error(Error(rep.err.trim_end().clone()))
	}

	report_time_step(report, "frontend", mark)
	return build_unit(unit_of(checked), path, output, level, link_libs, link_key)
}

// Like `build_file`, preserving structured `CheckedInput` diagnostics for `--json`
// commands (`ms build --json`, `ms run --json`, `ms run --profile --json`).
fn build_file_json(path, output, level String, link_libs List[String]) JsonBuildResult {
	report := build_times_enabled()
	var mark = monotonic()
	tests := path.ends_with("ms.toml")

	if path == "/dev/stdin" {
		checked := check_input(path, false)
		if checked.failed() { return JsonBuildResult(ok(void), checked) }

		report_time_step(report, "frontend", mark)
		return JsonBuildResult(
			build_unit(
				unit_of(checked),
				path,
				output,
				level,
				link_libs,
				"",
			),
			null,
		)
	}

	loaded := load_graph_for_build(path, tests, false)
	early := loaded.early
	if early != null { return JsonBuildResult(ok(void), early.clone()) }

	graph := loaded.graph
	var link_key = ""

	if graph != null and cache_mode_from_env() != CacheMode.Off {
		files := discover()
		cache := open_build_cache(path)
		link_key = compute_link_key(cache, files, graph, level, tests, false)

		hit_res := try_link_from_manifest(
			cache,
			link_key,
			output,
			level,
			link_libs,
			loaded.mod_keys,
			loaded.wrote_mods,
			files,
			report,
			mark,
		)
		if hit_res.is_error() {
			return JsonBuildResult(error(hit_res.err().clone()), null)
		}
		if hit_res.get() { return JsonBuildResult(ok(void), null) }
	}

	checked := check_loaded_graph(loaded, false, tests, false)
	if checked.failed() { return JsonBuildResult(ok(void), checked) }

	report_time_step(report, "frontend", mark)
	return JsonBuildResult(
		build_unit(unit_of(checked), path, output, level, link_libs, link_key),
		null,
	)
}

fn build_hir(
	move hir HirModule,
	path,
	output,
	level String,
	link_libs List[String],
	count_ops Bool = false,
) Void! {
	fpaths := hir.source_files.clone()
	return build_unit(
		LoadedUnit(
			hir: hir,
			dwarf_dir: ".",
			file_paths: fpaths,
			file_sources: [],
			count_ops: count_ops,
		),
		path,
		output,
		level,
		link_libs,
		"",
	)
}

// The runtime archives for the chosen libc: `runtime-static` sits beside `runtime`.
fn runtime_directory(runtime String, static Bool) String {
	if not static or runtime.is_empty() { return runtime.clone() }
	return join([dirname(runtime), "runtime-static"])
}

fn open_build_cache(path String) Cache {
	mode := cache_mode_from_env()
	if mode == CacheMode.Off {
		return open_cache("", "", CacheMode.Off, 0)
	}

	return open_cache(
		resolve_cache_root(path),
		compiler_id(MS_VERSION),
		mode,
		cache_max_bytes_from_env(),
	)
}

fn prune_build_cache(
	cache Cache,
	obj_keys,
	mod_keys List[String],
	link_key String,
) Void {
	if mod_keys.is_empty() and link_key.is_empty() {
		cache_prune(cache, obj_keys)
		return
	}

	var keep = obj_keys.clone()
	keep.extend(mod_keys)
	if not link_key.is_empty() { keep.append(link_key.clone()) }
	cache_prune(cache, keep)
}

fn build_unit(
	unit LoadedUnit,
	path,
	output,
	level String,
	link_libs List[String],
	link_key String,
) Void! {
	report := build_times_enabled()
	var mark = monotonic()
	var sub_mark = mark.clone()
	hir := unit.hir
	debug := level == "debug"
	if not hir.diags.is_empty() {
		return error(
			Error(
				hir.diags.map(
					d => f"{path}:{d.span.start}: {d.phase}: {d.message}"
				).join("\n")
			)
		)
	}

	own := unit.own.clone() or check_ownership(hir)
	if not own.diags.is_empty() {
		return error(
			Error(
				own.diags.map(
					d => f"{path}:{d.span.start}: {d.phase}: {d.message}"
				).join("\n")
			)
		)
	}

	sub_mark = monotonic()

	var mir = lower_hir_with_own(hir, own, drops_enabled())
	report_time_step(report, "  lower", sub_mark)
	mir.c_abi = host_c_abi()

	// Before the optimizer, which would inline an empty body away.
	stubs := reachable_stubs(mir)
	if not stubs.is_empty() {
		return error(
			Error(
				stubs
				.map(
					s => f"{path}: `{s}` has no lowering in this compiler yet, and the program can call it"
				)
				.join("\n")
			)
		)
	}

	if not debug {
		opt_res := optimize_mir(mir)
		if opt_res.is_error() { return error(opt_res.err().clone()) }

		mir = opt_res.get()
	} else {
		prune_dead_funcs(mir)
		grow_module_strings(mir)
	}

	report_time_step(report, "  opt", sub_mark)
	if unit.count_ops { count_ops(mir) }

	// A stage of every build, not an optimization: Debug skips the optimizer.
	_checked := insert_stack_checks(mir)
	verrs := verify_mir(mir)
	report_time_step(report, "  verify", sub_mark)
	if not verrs.is_empty() {
		return error(
			Error(
				verrs.map(
					e => f"internal mir verify error: {e}"
				).join("\n")
			)
		)
	}

	files := discover()
	lld_path := files.lld.clone()
	extra_libs := resolve_extra_libs(mir.uses_runtime, link_libs, files)?
	triple := host_triple()
	tuning := link_tuning(level)
	multi := should_split_module(mir, not debug, force_split_enabled())

	if debug {
		cl_lib := files.cranelift.clone()
		if cl_lib == "" {
			return error(
				Error(
					"the Cranelift library was not found; set MS_CRANELIFT or install ms1 under a prefix with lib/ms"
				)
			)
		}

		if not multi {
			report_time_step(report, "codegen", mark)

			var cache = open_build_cache(path)
			use_cache := cache.mode != CacheMode.Off
			key := if use_cache {
				cranelift_object_key(
					cache.compiler_id,
					cl_lib,
					triple,
					mir,
					unit.dwarf_dir,
					unit.file_paths,
					unit.file_sources,
				)
			} else {
				""
			}

			if cache.mode == CacheMode.On {
				hit := cache_lookup(cache, key)

				if hit != null {
					if report { note("cache: 1 hit, 0 miss") }
					report_time_step(report, "object", mark)

					linked := link_object_files(
						[hit],
						output,
						lld_path,
						extra_libs,
						tuning,
					)
					report_time_step(report, "link", mark)
					if linked.is_ok() {
						finish_link_manifest(
							cache,
							link_key,
							mir.uses_runtime,
							[key],
							unit.mod_keys,
							true,
						)?
					}
					return linked
				}
			}

			obj_res := emit_cranelift_object_with_debug(
				cl_lib,
				mir,
				unit.dwarf_dir,
				unit.file_paths,
				unit.file_sources,
			)
			if obj_res.is_error() { return error(obj_res.err().clone()) }

			obj_bytes := obj_res.get()
			if cache.mode == CacheMode.Verify {
				cache_verify_bytes(cache, key, obj_bytes)?
			}

			stored := if use_cache { cache_store(cache, key, obj_bytes) } else { null }
			if report and use_cache { note("cache: 0 hit, 1 miss") }
			report_time_step(report, "object", mark)

			var linked Result[Void, Error] = ok(void)

			if stored != null {
				linked = link_object_files(
					[stored.clone()],
					output,
					lld_path,
					extra_libs,
					tuning,
				)
			} else {
				linked = link_objects(obj_bytes, output, lld_path, extra_libs, tuning)
			}

			report_time_step(report, "link", mark)
			if linked.is_ok() and use_cache {
				finish_link_manifest(
					cache,
					link_key,
					mir.uses_runtime,
					[key],
					unit.mod_keys,
					stored != null,
				)?
			}
			return linked
		}

		plan := build_cgu_plan(mir, true)
		report_time_step(report, "codegen", mark)

		var cache = open_build_cache(path)
		use_cache := cache.mode != CacheMode.Off
		var obj_paths = List[String]()
		var active_keys = List[String]()
		var tmp_dir = ""
		var tmp_objs = List[String]()
		var hits = 0
		var misses = 0
		cl_lib_id := if use_cache { resolve_lib_identity(cl_lib) } else { "" }
		var cgu_key_idx = if use_cache {
			build_cgu_key_index(mir, plan, cl_lib_id)
		} else {
			CguKeyIndex(cl_lib_id: "")
		}

		// Unit 0: `__ms_common`
		ckey := if use_cache {
			cranelift_common_key_indexed(
				cgu_key_idx,
				cache.compiler_id,
				triple,
				mir,
				plan,
			)
		} else {
			""
		}
		if use_cache {
			active_keys.append(ckey.clone())
		}

		c_hit := if cache.mode == CacheMode.On {
			cache_lookup(cache, ckey)
		} else {
			null
		}

		if c_hit != null {
			hits += 1
			obj_paths.append(c_hit)
		} else {
			misses += 1

			c_res := emit_cl_common_cgu(cl_lib, mir, plan)

			if c_res.is_error() {
				cleanup_temp_objs(tmp_objs, tmp_dir)
				return error(c_res.err().clone())
			}

			c_bytes := c_res.get()

			if cache.mode == CacheMode.Verify {
				v := cache_verify_bytes(cache, ckey, c_bytes)

				if v.is_error() {
					cleanup_temp_objs(tmp_objs, tmp_dir)
					return v
				}
			}

			stored := if use_cache { cache_store(cache, ckey, c_bytes) } else { null }

			if stored != null {
				obj_paths.append(stored)
			} else {
				tp_res := write_temp_obj(tmp_dir, 0, c_bytes)

				if tp_res.is_error() {
					cleanup_temp_objs(tmp_objs, tmp_dir)
					return error(tp_res.err().clone())
				}

				tp := tp_res.get().clone()
				tmp_objs.append(tp.clone())
				obj_paths.append(tp)
			}
		}

		// Units 1..N: glue shards and per-file CGUs (cache-probe first, then compile
		// misses in parallel across bounded worker batches).
		var cl_table_syms = List[String]()
		var miss_ci = List[Int]()
		var miss_slots = List[Int]()
		var miss_keys = List[String]()

		for ci in 1..plan.cgus.length() {
			cgu := plan.cgus[ci]
			if mir.uses_runtime {
				cl_table_syms.append(cgu.table_symbol.clone())
			}

			k := if use_cache {
				cranelift_cgu_key_indexed(
					cgu_key_idx,
					cache.compiler_id,
					triple,
					mir,
					plan,
					cgu,
					unit.dwarf_dir,
					unit.file_paths,
					unit.file_sources,
				)
			} else {
				""
			}
			if use_cache {
				active_keys.append(k.clone())
			}

			hit := if cache.mode == CacheMode.On { cache_lookup(cache, k) } else { null }

			if hit != null {
				hits += 1
				obj_paths.append(hit)
				continue
			}

			misses += 1
			miss_slots.append(obj_paths.length())
			obj_paths.append("")
			miss_ci.append(ci)
			miss_keys.append(k)
		}

		if not miss_ci.is_empty() {
			objs_res := compile_cl_cgu_misses(
				cl_lib,
				mir,
				plan,
				miss_ci,
				unit.dwarf_dir,
				unit.file_paths,
				unit.file_sources,
			)

			if objs_res.is_error() {
				cleanup_temp_objs(tmp_objs, tmp_dir)
				return error(objs_res.err().clone())
			}

			miss_objs := objs_res.get()

			for mi in 0..miss_ci.length() {
				o_bytes := miss_objs[mi]
				k := miss_keys[mi]
				slot := miss_slots[mi]
				ci := miss_ci[mi]

				if cache.mode == CacheMode.Verify {
					v := cache_verify_bytes(cache, k, o_bytes)

					if v.is_error() {
						cleanup_temp_objs(tmp_objs, tmp_dir)
						return v
					}
				}

				stored := if use_cache { cache_store(cache, k, o_bytes) } else { null }

				if stored != null {
					obj_paths[slot] = stored
				} else {
					tp_res := write_temp_obj(tmp_dir, ci, o_bytes)

					if tp_res.is_error() {
						cleanup_temp_objs(tmp_objs, tmp_dir)
						return error(tp_res.err().clone())
					}

					tp := tp_res.get().clone()
					tmp_objs.append(tp.clone())
					obj_paths[slot] = tp
				}
			}
		}

		// Final unit: ABI 4 `MsTableSet` aggregator
		if mir.uses_runtime {
			tkey := if use_cache {
				tables_set_key_with_id(
					cache.compiler_id,
					cl_lib_id,
					triple,
					"cl",
					cl_table_syms,
				)
			} else {
				""
			}
			if use_cache {
				active_keys.append(tkey.clone())
			}

			t_hit := if cache.mode == CacheMode.On {
				cache_lookup(cache, tkey)
			} else {
				null
			}

			if t_hit != null {
				hits += 1
				obj_paths.append(t_hit)
			} else {
				misses += 1

				t_res := emit_cl_tables_set(cl_lib, cl_table_syms)

				if t_res.is_error() {
					cleanup_temp_objs(tmp_objs, tmp_dir)
					return error(t_res.err().clone())
				}

				t_bytes := t_res.get()

				if cache.mode == CacheMode.Verify {
					v := cache_verify_bytes(cache, tkey, t_bytes)

					if v.is_error() {
						cleanup_temp_objs(tmp_objs, tmp_dir)
						return v
					}
				}

				stored := if use_cache { cache_store(cache, tkey, t_bytes) } else { null }

				if stored != null {
					obj_paths.append(stored)
				} else {
					tp_res := write_temp_obj(tmp_dir, plan.cgus.length(), t_bytes)

					if tp_res.is_error() {
						cleanup_temp_objs(tmp_objs, tmp_dir)
						return error(tp_res.err().clone())
					}

					tp := tp_res.get().clone()
					tmp_objs.append(tp.clone())
					obj_paths.append(tp)
				}
			}
		}

		if report and use_cache { note(f"cache: {hits} hit, {misses} miss") }
		report_time_step(report, "object", mark)

		linked := link_object_files(obj_paths, output, lld_path, extra_libs, tuning)
		cleanup_temp_objs(tmp_objs, tmp_dir)
		report_time_step(report, "link", mark)
		if linked.is_ok() and use_cache {
			finish_link_manifest(
				cache,
				link_key,
				mir.uses_runtime,
				active_keys,
				unit.mod_keys,
				tmp_objs.is_empty(),
			)?
		}
		return linked
	}

	llvm_lib := files.llvm.clone()
	if llvm_lib == "" {
		return error(
			Error(
				"the LLVM library was not found; set MS_LLVM, run ms1 from <prefix>/bin with <prefix>/lib/ms beside it, or build it with `make ms1` and run it from the repository"
			)
		)
	}

	if not multi {
		ir := emit_llvm_ir(mir)
		report_time_step(report, "codegen", mark)

		var cache = open_build_cache(path)
		use_cache := cache.mode != CacheMode.Off
		key := if use_cache {
			llvm_object_key(cache.compiler_id, llvm_lib, triple, "default<O3>", 3, ir)
		} else {
			""
		}

		if cache.mode == CacheMode.On {
			hit := cache_lookup(cache, key)

			if hit != null {
				if report { note("cache: 1 hit, 0 miss") }
				report_time_step(report, "object", mark)

				linked := link_object_files([hit], output, lld_path, extra_libs, tuning)
				report_time_step(report, "link", mark)
				if linked.is_ok() {
					finish_link_manifest(
						cache,
						link_key,
						mir.uses_runtime,
						[key],
						unit.mod_keys,
						true,
					)?
				}
				return linked
			}
		}

		obj_res := compile_llvm_ir(llvm_lib, triple, "default<O3>", 3, ir)
		if obj_res.is_error() { return error(obj_res.err().clone()) }

		obj_bytes := obj_res.get()
		if cache.mode == CacheMode.Verify {
			cache_verify_bytes(cache, key, obj_bytes)?
		}

		stored := if use_cache { cache_store(cache, key, obj_bytes) } else { null }
		if report and use_cache { note("cache: 0 hit, 1 miss") }
		report_time_step(report, "object", mark)

		var linked Result[Void, Error] = ok(void)

		if stored != null {
			linked = link_object_files(
				[stored.clone()],
				output,
				lld_path,
				extra_libs,
				tuning,
			)
		} else {
			linked = link_objects(obj_bytes, output, lld_path, extra_libs, tuning)
		}

		report_time_step(report, "link", mark)
		if linked.is_ok() and use_cache {
			finish_link_manifest(
				cache,
				link_key,
				mir.uses_runtime,
				[key],
				unit.mod_keys,
				stored != null,
			)?
		}
		return linked
	}

	plan := build_cgu_plan(mir, true)
	var cache = open_build_cache(path)
	use_cache := cache.mode != CacheMode.Off
	dbg_on := mir.uses_runtime and not mir.source_files.is_empty()
	n_cgus := plan.cgus.length()
	n_units := n_cgus + (if dbg_on { 1 } else { 0 })
	llvm_lib_id := if use_cache { resolve_lib_identity(llvm_lib) } else { "" }
	var cgu_key_idx = if use_cache {
		build_cgu_key_index(mir, plan, llvm_lib_id)
	} else {
		CguKeyIndex(cl_lib_id: "")
	}
	var keys = List[String](reserve: n_units)
	var obj_paths = (0..n_units).map(_i => "")
	var hits = 0
	var common_miss = false
	var worker_miss_ci = List[Int]()
	var tables_miss = false
	var table_syms = List[String]()
	if dbg_on {
		for cgu in plan.cgus {
			table_syms.append(cgu.table_symbol.clone())
		}
	}

	// Unit 0: `__ms_common`
	if n_cgus > 0 {
		ckey := if use_cache {
			llvm_common_key_indexed(
				cgu_key_idx,
				cache.compiler_id,
				llvm_lib_id,
				triple,
				"default<O3>",
				3,
				mir,
				plan,
			)
		} else {
			""
		}
		keys.append(ckey.clone())

		c_hit := if cache.mode == CacheMode.On {
			cache_lookup(cache, ckey)
		} else {
			null
		}

		if c_hit != null {
			hits += 1
			obj_paths[0] = c_hit
		} else {
			common_miss = true
		}
	}

	// Units 1..N: glue shards and per-file worker CGUs (probe before emitting IR).
	for ci in 1..n_cgus {
		k := if use_cache {
			llvm_cgu_key_indexed(
				cgu_key_idx,
				cache.compiler_id,
				llvm_lib_id,
				triple,
				"default<O3>",
				3,
				mir,
				plan,
				plan.cgus[ci],
			)
		} else {
			""
		}
		keys.append(k.clone())

		hit := if cache.mode == CacheMode.On { cache_lookup(cache, k) } else { null }

		if hit != null {
			hits += 1
			obj_paths[ci] = hit
			continue
		}

		worker_miss_ci.append(ci)
	}

	// Final unit: ABI 4 `MsTableSet` aggregator over ALL CGUs (including CGU 0).
	if dbg_on {
		tkey := if use_cache {
			tables_set_key_with_id(
				cache.compiler_id,
				llvm_lib_id,
				triple,
				"llvm",
				table_syms,
			)
		} else {
			""
		}
		keys.append(tkey.clone())

		t_hit := if cache.mode == CacheMode.On {
			cache_lookup(cache, tkey)
		} else {
			null
		}

		if t_hit != null {
			hits += 1
			obj_paths[n_cgus] = t_hit
		} else {
			tables_miss = true
		}
	}

	var miss_indices = List[Int]()
	var miss_irs = List[String]()

	if common_miss or not worker_miss_ci.is_empty() {
		shared := prepare_llvm_cgu_shared(mir, plan)

		if common_miss {
			miss_indices.append(0)
			miss_irs.append(emit_llvm_common_cgu_ir(shared, mir, plan))
		}

		if not worker_miss_ci.is_empty() {
			worker_irs := emit_llvm_worker_misses(shared, mir, plan, worker_miss_ci)?
			miss_indices.append_all(worker_miss_ci)
			miss_irs.append_all(worker_irs)
		}
	}

	tables_set_ir := if tables_miss {
		emit_llvm_tables_set_ir(table_syms)
	} else {
		""
	}
	report_time_step(report, "codegen", mark)

	var tmp_dir = ""
	var tmp_objs = List[String]()

	if not miss_irs.is_empty() {
		batch_res := compile_llvm_ir_batch(llvm_lib, triple, "default<O3>", 3, miss_irs)

		if batch_res.is_error() {
			cleanup_temp_objs(tmp_objs, tmp_dir)
			return error(batch_res.err().clone())
		}

		batch_objs := batch_res.get()

		for mi in 0..miss_indices.length() {
			idx := miss_indices[mi]
			obj_bytes := batch_objs[mi]

			if cache.mode == CacheMode.Verify {
				v := cache_verify_bytes(cache, keys[idx], obj_bytes)

				if v.is_error() {
					cleanup_temp_objs(tmp_objs, tmp_dir)
					return v
				}
			}

			stored := if use_cache { cache_store(cache, keys[idx], obj_bytes) } else { null }

			if stored != null {
				obj_paths[idx] = stored
			} else {
				tp_res := write_temp_obj(tmp_dir, idx, obj_bytes)

				if tp_res.is_error() {
					cleanup_temp_objs(tmp_objs, tmp_dir)
					return error(tp_res.err().clone())
				}

				tp := tp_res.get().clone()
				tmp_objs.append(tp.clone())
				obj_paths[idx] = tp
			}
		}
	}

	if tables_miss {
		t_idx := n_cgus
		t_res := compile_llvm_ir(llvm_lib, triple, "", 0, tables_set_ir)

		if t_res.is_error() {
			cleanup_temp_objs(tmp_objs, tmp_dir)
			return error(t_res.err().clone())
		}

		t_bytes := t_res.get()

		if cache.mode == CacheMode.Verify {
			v := cache_verify_bytes(cache, keys[t_idx], t_bytes)

			if v.is_error() {
				cleanup_temp_objs(tmp_objs, tmp_dir)
				return v
			}
		}

		stored := if use_cache { cache_store(cache, keys[t_idx], t_bytes) } else { null }

		if stored != null {
			obj_paths[t_idx] = stored
		} else {
			tp_res := write_temp_obj(tmp_dir, t_idx, t_bytes)

			if tp_res.is_error() {
				cleanup_temp_objs(tmp_objs, tmp_dir)
				return error(tp_res.err().clone())
			}

			tp := tp_res.get().clone()
			tmp_objs.append(tp.clone())
			obj_paths[t_idx] = tp
		}
	}

	total_misses := miss_indices.length() + (if tables_miss { 1 } else { 0 })
	if report and use_cache { note(f"cache: {hits} hit, {total_misses} miss") }
	report_time_step(report, "object", mark)

	linked := link_object_files(obj_paths, output, lld_path, extra_libs, tuning)
	cleanup_temp_objs(tmp_objs, tmp_dir)
	report_time_step(report, "link", mark)
	if linked.is_ok() and use_cache {
		finish_link_manifest(
			cache,
			link_key,
			mir.uses_runtime,
			keys,
			unit.mod_keys,
			tmp_objs.is_empty(),
		)?
	}
	return linked
}

type LlvmMissItem {
	pos Int
	ir String
}

fn emit_llvm_worker_batch(
	shared LlvmCguShared,
	mir MirModule,
	positions List[Int],
	cgus List[MirCgu],
) List[LlvmMissItem] {
	var out = List[LlvmMissItem](reserve: positions.length())
	for k in 0..positions.length() {
		out.append(
			LlvmMissItem(
				pos: positions[k],
				ir: emit_llvm_worker_cgu_ir(shared, mir, cgus[k]),
			)
		)
	}
	return out
}

fn emit_llvm_worker_misses(
	shared LlvmCguShared,
	mir MirModule,
	plan MirCguPlan,
	miss_ci List[Int],
) List[String]! {
	n := miss_ci.length()
	m_res := metrics()
	var workers = if m_res.is_ok() { m_res.get().available_parallelism } else { 1 }
	if workers < 1 { workers = 1 }
	if workers > 8 { workers = 8 }

	cap := n / 8
	if workers > cap { workers = cap }

	if workers <= 1 or n < 16 {
		var out = List[String](reserve: n)
		for ci in miss_ci {
			out.append(emit_llvm_worker_cgu_ir(shared, mir, plan.cgus[ci]))
		}
		return ok(out)
	}

	var tasks = List[Promise[List[LlvmMissItem]]]()

	// Spawn `workers - 1` background batches and execute batch 0 on the calling thread
	// so the caller borrows `shared` and `mir` without an extra clone.
	for w in 1..workers {
		var w_pos = List[Int]()
		var w_cgus = List[MirCgu]()
		var i = w

		while i < n {
			w_pos.append(i)
			w_cgus.append(plan.cgus[miss_ci[i]].clone())
			i += workers
		}

		if w_pos.is_empty() { continue }

		shared_c := shared.clone()
		mir_c := mir.clone()
		tasks.append(
			promise(
				() => ok(
					emit_llvm_worker_batch(
						shared_c,
						mir_c,
						w_pos,
						w_cgus,
					)
				)
			)
		)
	}

	var results = (0..n).map(_i => "")
	var local_i = 0

	while local_i < n {
		results[local_i] = emit_llvm_worker_cgu_ir(
			shared,
			mir,
			plan.cgus[miss_ci[local_i]],
		)
		local_i += workers
	}

	for task in tasks {
		done := task.wait()?

		for item in done {
			pos := item.pos
			results[pos] = item.ir
		}
	}

	return ok(results)
}

type ClMissItem {
	pos Int
	obj Bytes
}

fn compile_cl_cgu_worker_batch(
	cl_lib String,
	mir MirModule,
	plan MirCguPlan,
	positions,
	cgu_indices List[Int],
	dwarf_dir String,
	file_paths,
	file_sources List[String],
) List[ClMissItem]! {
	var out = List[ClMissItem]()

	for k in 0..positions.length() {
		obj := emit_cl_cgu(
			cl_lib,
			mir,
			plan,
			cgu_indices[k],
			dwarf_dir,
			file_paths,
			file_sources,
		)?
		out.append(ClMissItem(pos: positions[k], obj: obj))
	}

	return ok(out)
}

fn compile_cl_cgu_misses(
	cl_lib String,
	mir MirModule,
	plan MirCguPlan,
	miss_ci List[Int],
	dwarf_dir String,
	file_paths,
	file_sources List[String],
) List[Bytes]! {
	n := miss_ci.length()
	m_res := metrics()
	var workers = if m_res.is_ok() { m_res.get().available_parallelism } else { 1 }
	if workers < 1 { workers = 1 }
	if workers > 8 { workers = 8 }
	if workers > n { workers = n }

	if workers <= 1 or n < 4 {
		var out = List[Bytes]()

		for ci in miss_ci {
			obj := emit_cl_cgu(
				cl_lib,
				mir,
				plan,
				ci,
				dwarf_dir,
				file_paths,
				file_sources,
			)?
			out.append(obj)
		}

		return ok(out)
	}

	// Load libcranelift once on the calling thread before spawning parallel workers.
	preload_cranelift(cl_lib)?

	var tasks = List[Promise[List[ClMissItem]]]()

	for w in 0..workers {
		var w_pos = List[Int]()
		var w_ci = List[Int]()
		var i = w

		while i < n {
			w_pos.append(i)
			w_ci.append(miss_ci[i])
			i += workers
		}

		if w_pos.is_empty() { continue }

		lib_c := cl_lib.clone()
		mir_c := mir.clone()
		plan_c := plan.clone()
		ddir_c := dwarf_dir.clone()
		fp_c := file_paths.clone()
		fs_c := file_sources.clone()
		tasks.append(
			promise(
				() => compile_cl_cgu_worker_batch(
					lib_c,
					mir_c,
					plan_c,
					w_pos,
					w_ci,
					ddir_c,
					fp_c,
					fs_c,
				)
			)
		)
	}

	var results = (0..n).map(_i => Bytes())

	for task in tasks {
		done := task.wait()?

		for item in done {
			pos := item.pos
			results[pos] = item.obj
		}
	}

	return ok(results)
}

fn write_temp_obj(var tmp_dir String, idx Int, data Bytes) String! {
	if tmp_dir.is_empty() {
		d := temporary_directory("ms1-objs-")
		if d.is_error() {
			return error(Error(f"failed to create temp dir: {d.err().message}"))
		}

		tmp_dir = d.get()
	}

	p := join([tmp_dir.clone(), f"cgu-{idx}.o"])
	w := write_file(p, data).wait()
	if w.is_error() { return error(Error(f"failed to write {p}: {w.err().message}")) }

	return ok(p)
}

fn cleanup_temp_objs(paths List[String], tmp_dir String) Void {
	for p in paths { void remove(p) }
	if not tmp_dir.is_empty() { void remove(tmp_dir, recursive: true) }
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

type DirectoryOptions {
	directory String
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
	opt, tests, json, static Bool
}

type RunFlags {
	file, build_type String
	json, watch, static, profile, allocs Bool
	out_dir String
	top Int
	link List[String]
	args List[String]
}

fn cmd_load(file String) Int {
	graph_res := load_input_cached(file, false, build_times_enabled())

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
		graph_res := load_input_cached(file, false, build_times_enabled())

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
	if static_unsupported(options.static) { return 2 }

	level := level_of(options.build_type) or ""
	if level == "" { return bad_build_type(options.build_type) }

	if options.emit != "" and options.emit != "mir" and options.emit != "ir" {
		note(f"ms build: unknown --emit {options.emit}; use mir or ir")
		return 2
	}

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
		flag := if options.opt { "--opt" } else { "--tests" }
		note(f"unknown option {flag} for ms build; run 'ms help build' for its options")
		return 2
	}

	out_path := if options.output != "" {
		options.output.clone()
	} else if os() == Os.Windows {
		"program.exe"
	} else {
		"program"
	}
	absolute := absolute_path(out_path)
	var built Result[Void, Error] = ok(void)

	if options.json {
		res := build_file_json(
			options.file,
			out_path,
			level,
			link_inputs(options.link, options.static),
		)
		failed := res.compile_failed
		if failed != null {
			return say_build_json(
				options,
				absolute,
				level,
				"compile_error",
				render_input(failed, true, false).diagnostics.clone(),
			)
		}

		built = res.built
	} else {
		built = build_file(
			options.file,
			out_path,
			level,
			link_inputs(options.link, options.static),
		)
	}

	var failure = ""

	if built.is_error() {
		failure = built.err().message.clone()
	} else if not write_build_metadata(absolute, level) {
		failure = f"cannot write build metadata {absolute}.ms-build.json; choose an output path whose directory is writable"
	}

	if options.json {
		reason := if failure.is_empty() { "" } else { "build_error" }
		if not failure.is_empty() { note(failure) }
		return say_build_json(
			options,
			absolute,
			level,
			reason,
			build_problems(options.file, failure),
		)
	}

	if not failure.is_empty() {
		note(failure)
		return 1
	}

	print(f"Built {out_path}")
	return 0
}

// The diagnostics of a build that failed with `message`, none for one that did not.
fn build_problems(file, message String) List[JsonDiag] {
	if message.is_empty() { return [] }
	return [
		JsonDiag(
			"MSN001",
			"build",
			message.clone(),
			JsonPos(json_file_name(absolute_path(file)), 1, 1, 0),
		)
	]
}

// The directory of the file or manifest a test run was asked for.
fn source_root(file String) String => dirname(absolute_path(file))

// The project directory of a file, else the directory of the file.
fn project_root(file String) String {
	absolute := absolute_path(file)
	manifest := find_enclosing_manifest(dirname(absolute))
	if manifest == null { return dirname(absolute) }

	return dirname(manifest)
}

// The path made absolute against the working directory.
fn absolute_path(path String) String {
	if path.starts_with(
		"/"
	) or path.contains(
		":"
	) { return path.clone() }

	here := working_directory().get_or(".")
	return normalize(join([here, path.clone()]))
}

// The build type as the C `ms` names it.
fn build_type_name(level String) String {
	if level == "debug" { return "Debug" }
	if level == "minsizerel" { return "MinSizeRel" }

	return "Release"
}

// The `<output>.ms-build.json` file beside a built executable.
fn write_build_metadata(output, level String) Bool {
	text := f"{render(BuildMetadata(1, MS_VERSION.clone(), "llvm", build_type_name(level)))}\n"
	return not write_file(f"{output}.ms-build.json", text, replace: true).wait().is_error()
}

// What became of a build artifact: made now, left from before, or absent.
fn artifact_state(path String, built Bool) String {
	if built { return "verified" }
	return if exists(path).get_or(false) { "preserved" } else { "missing" }
}

// The `ms build --json` document: the artifact inventory, or the reason the build
// failed.
fn say_build_json(
	options BuildOptions,
	output,
	level,
	reason String,
	diagnostics List[JsonDiag],
) Int {
	root := project_root(options.file)
	done := reason.is_empty()
	print(
		render_build(
			BuildDocument(
				1,
				"build",
				build_type_name(level),
				root,
				output.clone(),
				done,
				if done { 0 } else { 1 },
				[
					BuildArtifact(
						"executable",
						output.clone(),
						artifact_state(output, done),
					),
					BuildArtifact(
						"build_metadata",
						f"{output}.ms-build.json",
						artifact_state(
							f"{output}.ms-build.json",
							done,
						),
					),
				],
				"",
				diagnostics.clone(),
				if done { null } else { reason.clone() },
			)
		)
	)
	return if done { 0 } else { 1 }
}

// The `ms run --json` document; `reason` is empty for a program that ran.
fn say_run_json(
	file String,
	code Int,
	out,
	err,
	reason String,
	diagnostics List[JsonDiag],
) Int {
	root := project_root(file)
	print(
		render_run(
			RunDocument(
				1,
				root,
				code,
				out.clone(),
				err.clone(),
				diagnostics.clone(),
				if reason.is_empty() { null } else { reason.clone() },
			)
		)
	)
	return code
}

// The message for a `--profile` option used without `--profile`, or an empty one.
fn profile_option_misuse(options RunFlags) String {
	hint := "run; run 'ms help run' for its options"
	if options.allocs { return f"--allocs is valid only for ms run --profile, not ms {hint}" }
	if options.top != -1 { return f"--top is valid only for ms run --profile, not ms {hint}" }
	if not options.out_dir.is_empty() {
		return "--out-dir is valid only for ms run --profile, not ms run; use -o for commands that write a file"
	}

	return ""
}

// `ms1 run --profile`: builds into a new bundle directory, runs with the sampling
// profiler on and reports the busiest functions.
fn cmd_profile(options RunFlags, level String) Int {
	if options.watch {
		note(
			"--watch requires check, run, or test, not run --profile; use ms check --only types <file> --watch or ms run <file> --watch"
		)
		return 2
	}

	if not options.link.is_empty() {
		note(
			"--link requires build, run, test, or bench, not run --profile; remove the flag"
		)
		return 2
	}

	if options.static {
		note(
			"--static requires build, run, test, or bench, not run --profile; remove the flag"
		)
		return 2
	}

	if options.top == 0 or options.top < -1 {
		note("invalid --top; use a positive integer")
		return 2
	}

	request := ProfileRequest(
		options.file.clone(),
		build_type_name(level),
		options.json,
		options.allocs,
		if options.top == -1 { DEFAULT_TOP } else { options.top },
		options.args.clone(),
	)
	absolute := absolute_path(
		if options.out_dir.is_empty() { "profile" } else { options.out_dir.clone() }
	)
	made := new_bundle(options.out_dir, absolute)
	if made.is_error() {
		return profile_failure(request, absolute, "artifact", made.err().message, false)
	}

	bundle := made.get()
	var built Result[Void, Error] = ok(void)

	if options.json {
		res := build_file_json(options.file, bundle.program, level, [])
		failed := res.compile_failed

		if failed != null {
			discard_bundle(bundle)
			return say_run_json(
				options.file,
				1,
				"",
				"",
				"compile_error",
				render_input(failed, true, false).diagnostics.clone(),
			)
		}

		built = res.built
	} else {
		built = build_file(options.file, bundle.program, level, [])
	}

	if built.is_error() {
		note(built.err().message)
		discard_bundle(bundle)
		return profile_failure(request, absolute, "build", "the build failed", true)
	}

	if not write_build_metadata(bundle.program, level) {
		return profile_failure(
			request,
			absolute,
			"build",
			"cannot write the build metadata beside the program",
			false,
		)
	}

	stamp := now()
	return profile_program(bundle, request, stamp.seconds * 1000000000 + stamp.nanos)
}

// The path a run builds its program to inside the scratch directory `dir`; Windows only
// runs a file named `.exe`.
fn scratch_program(dir String) String {
	if os() == Os.Windows { return f"{dir}/prog.exe" }
	return f"{dir}/prog"
}

// `ms1 run --watch`: builds and starts the program, and after each saved change stops it and runs
// the new build. A build that fails only reports; the loop ends with the process.
fn watch_run(options RunFlags, level String) Int {
	var reason = "started"

	while true {
		paths := watched_paths(options.file)
		before := watch_signature(paths)
		started := monotonic()
		made := scratch_dir("ms1-run-")

		if made.is_error() {
			note(made.err().message)
			return 1
		}

		folder := made.get()
		bin := scratch_program(folder.path)
		built := build_file(
			options.file,
			bin,
			level,
			link_inputs(options.link, options.static),
		)
		var changed = false
		if built.is_error() { note(built.err().message) }

		if not built.is_error() {
			millis := monotonic().difference(started).nanos / 1000000
			void stderr().write(f"ms: {reason} run in {millis} ms\n").get()
			changed = run_until_change(bin, options.args.clone(), paths, before)
		} else {
			void stderr().write("ms: waiting for changes\n").get()
		}

		if not changed { wait_for_change(paths, before) }
		reason = "restarted"
	}
}

// Runs the program until it exits or a watched file changes (true: it was stopped).
fn run_until_change(bin String, args, paths List[String], before String) Bool {
	started := spawn(
		bin,
		args,
		SpawnOptions(
			stdin: Stdio.Inherit,
			stdout: Stdio.Inherit,
			stderr: Stdio.Inherit,
		),
	)

	if started.is_error() {
		note(started.err().message)
		return false
	}

	var child = started.get()

	while true {
		status := child.wait(timeout: milliseconds(10))

		if not status.is_error() {
			void (
				stderr()
				.write(
					f"ms: exited with status {status.get()}; waiting for changes\n"
				)
				.get()
			)
			return false
		}

		if watch_signature(paths) != before {
			void child.kill()
			void child.wait()
			wait_for_change(paths, before)
			return true
		}
	}
}

fn cmd_run(options RunFlags) Int {
	code := cmd_run_inner(options)
	if code < 0 or code > 125 {
		exit(code.to_uint32() or 1)
	}
	return code
}

fn cmd_run_inner(options RunFlags) Int {
	if static_unsupported(options.static) { return 2 }

	chosen := if options.build_type.is_empty() {
		if options.profile { "release" } else { "debug" }
	} else {
		options.build_type.clone()
	}
	level := level_of(chosen) or ""
	if level == "" { return bad_build_type(chosen) }
	if options.profile { return cmd_profile(options, level) }

	misuse := profile_option_misuse(options)

	if misuse != "" {
		note(misuse)
		return 2
	}

	if options.watch {
		if options.json {
			note("--watch does not take --json")
			return 2
		}

		return watch_run(options, level)
	}

	tmp_res := scratch_dir("ms1-run-")

	if tmp_res.is_error() {
		note(tmp_res.err().message)
		return 1
	}

	folder := tmp_res.get()
	bin := scratch_program(folder.path)
	var built Result[Void, Error] = ok(void)

	if options.json {
		res := build_file_json(
			options.file,
			bin,
			level,
			link_inputs(options.link, options.static),
		)
		failed := res.compile_failed
		if failed != null {
			return say_run_json(
				options.file,
				1,
				"",
				"",
				"compile_error",
				render_input(failed, true, false).diagnostics.clone(),
			)
		}

		built = res.built
	} else {
		built = build_file(
			options.file,
			bin,
			level,
			link_inputs(options.link, options.static),
		)
	}

	if built.is_error() {
		if options.json {
			return say_run_json(
				options.file,
				1,
				"",
				"",
				"build_error",
				build_problems(options.file, built.err().message),
			)
		}

		note(built.err().message)
		return 1
	}

	if not options.json {
		started := spawn(
			bin,
			options.args.clone(),
			SpawnOptions(
				stdin: Stdio.Inherit,
				stdout: Stdio.Inherit,
				stderr: Stdio.Inherit,
			),
		)

		if started.is_error() {
			note(started.err().message)
			return 1
		}

		var child = started.get()
		waited := child.wait()

		if waited.is_error() {
			note(waited.err().message)
			return 1
		}

		return waited.get()
	}

	run_res := run(bin, options.args.clone()).wait()

	if run_res.is_error() {
		note(run_res.err().message)
		return 1
	}

	res := run_res.get()
	return say_run_json(
		options.file,
		res.exit_code,
		res.stdout.decode_utf8() or "",
		res.stderr.decode_utf8() or "",
		"",
		[],
	)
}

fn build_type_flag(fallback String) Flag {
	return Flag(
		"build-type",
		FlagKind.String,
		default: fallback.clone(),
		help: f"Debug (Cranelift), Release or MinSizeRel (LLVM); default {fallback}",
	)
}

// `run` builds Debug, or Release when profiling, unless told otherwise.
fn run_build_type_flag() Flag {
	return Flag(
		"build-type",
		FlagKind.String,
		default: "",
		help: "Debug (Cranelift), Release or MinSizeRel (LLVM); default Debug, Release with --profile",
	)
}

fn link_flag() Flag {
	return Flag(
		"link",
		FlagKind.List,
		help: "Object or static library defining extern symbols (repeatable)",
	)
}

// `--static` links musl, which only Linux has: the usage error C prints elsewhere.
fn static_unsupported(static Bool) Bool {
	if not static or os() == Os.Linux { return false }

	note("--static links static musl, which only Linux has; remove the flag")
	return true
}

fn static_flag() Flag {
	return Flag(
		"static",
		FlagKind.Bool,
		help: "Linux: link a static musl executable instead of the system glibc",
	)
}

// The `--link` files, plus the `--static` marker `link_objects` reads to choose musl.
fn link_inputs(link List[String], static Bool) List[String] {
	var inputs = link.clone()
	if static { inputs.append("--static") }
	return inputs
}

fn bench_flags() List[Flag] {
	return [
		build_type_flag("Release"),
		link_flag(),
		static_flag(),
		Flag(
			"json",
			FlagKind.Bool,
			help: "Emit one versioned result with each bench's statistics",
		),
		Flag(
			"time",
			help: "Target duration of one sample (default 100ms; at least 1ms)",
			default: "",
		),
		Flag(
			"samples",
			help: "Timed samples per bench (default 10)",
			default: "",
		),
		Flag(
			"iterations",
			help: "Fixed iterations per sample; skips calibration",
			default: "",
		),
		Flag(
			"ops",
			FlagKind.Bool,
			help: "Count the MIR operations the program executes and run each bench once",
		),
		Flag(
			"baseline",
			help: "An earlier --json result; fail when a work count rose more than --fail-over",
			default: "",
		),
		Flag(
			"fail-over",
			help: "Rise over the baseline a work count may have, in percent (default 3)",
			default: "",
		),
		Flag(
			"filter",
			help: "Run only benches whose module::name contains text",
			default: "",
		),
		Flag(
			"timeout",
			help: "Fail a bench that runs longer (default 10m; 0 disables)",
			default: "",
		),
		Flag(
			"bench",
			FlagKind.List,
			help: "Select exact module::name (repeatable)",
		),
		Flag(
			"match",
			help: "Include names matching a regular expression",
			default: "",
		),
		Flag(
			"exclude",
			help: "Exclude names matching a regular expression",
			default: "",
		),
		Flag(
			"list",
			FlagKind.Bool,
			help: "List selected benches without running them",
		),
		Flag(
			"fail-fast",
			FlagKind.Bool,
			help: "Stop after the first failed bench",
		),
		Flag(
			"repeat",
			help: "Run the selected benches count times",
			default: "",
		),
	]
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
		usage: UsageStyle(
			unknown_flag: "unknown option {flag} for ms {command}; run 'ms help {command}' for its options",
			missing_value: "{flag} requires a value; run 'ms help {command}' for examples",
			no_hint: true,
		),
		children: [
			fmt_command(),
			init_command(),
			install_command(),
			add_command(),
			remove_command(),
			lsp_command(MS_VERSION),
			check_command(),
			clean_command(),
			map_command(),
			search_command(),
			dev_command(),
			command[BuildOptions](
				name: "build",
				about: "Compile to a native executable",
				flags: [
					build_type_flag("Release"),
					link_flag(),
					static_flag(),
					Flag(
						"json",
						FlagKind.Bool,
						help: "Emit one versioned build result and artifact inventory",
					),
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
						help: "Print the lowered program instead of building: mir or ir",
					),
					Flag(
						"output",
						FlagKind.String,
						"o",
						default: "",
						help: "Executable path (default program); with --emit, the file for the text",
					),
				],
				args: [file_arg()],
				run: o => ok(cmd_build(o)),
			),
			command[RunFlags](
				name: "run",
				about: "Build and run a program",
				flags: [
					run_build_type_flag(),
					link_flag(),
					static_flag(),
					Flag(
						"json",
						FlagKind.Bool,
						help: "Capture output and emit one versioned result",
					),
					Flag(
						"watch",
						FlagKind.Bool,
						help: "Rebuild and restart after each saved source change",
					),
					Flag(
						"profile",
						FlagKind.Bool,
						help: "Run with the sampling profiler and write a profile bundle",
					),
					Flag(
						"out-dir",
						help: "With --profile, the new bundle directory (default ./profile)",
						default: "",
					),
					Flag(
						"top",
						FlagKind.Int,
						help: "With --profile, rows in the text report (default 20)",
						default: "-1",
					),
					Flag(
						"allocs",
						FlagKind.Bool,
						help: "With --profile, also sample allocations",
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
					static_flag(),
					Flag(
						"json",
						FlagKind.Bool,
						help: "Emit a JSON report",
					),
					Flag(
						"filter",
						help: "Run only tests whose module::name contains text",
						default: "",
					),
					Flag(
						"timeout",
						help: "Fail a test that runs longer (default 60s; 0 disables)",
						default: "",
					),
					Flag(
						"test",
						FlagKind.List,
						help: "Select exact module::name (repeatable)",
					),
					Flag(
						"match",
						help: "Include names matching a regular expression",
						default: "",
					),
					Flag(
						"shuffle",
						help: "Shuffle with a reproducible integer seed",
						default: "",
					),
					Flag(
						"fail-fast",
						FlagKind.Bool,
						help: "Stop after the first failed test",
					),
					Flag(
						"exclude",
						help: "Exclude names matching a regular expression",
						default: "",
					),
					Flag(
						"list",
						FlagKind.Bool,
						help: "List selected tests without running them",
					),
					Flag(
						"watch",
						FlagKind.Bool,
						help: "Rebuild and rerun after each saved source change",
					),
					Flag(
						"verbose",
						FlagKind.Bool,
						help: "Print a RUN and PASS line for every test",
					),
					Flag(
						"repeat",
						help: "Run the selected tests count times",
						default: "",
					),
					Flag(
						"runs",
						help: "Cases per property test (default 100)",
						default: "",
					),
					Flag(
						"seed",
						help: "Start property tests at this integer seed",
						default: "",
					),
					Flag(
						"fuzz",
						help: "Run each property for this long instead of a case count",
						default: "",
					),
				],
				args: [file_arg(), program_args()],
				run: o => ok(run_test(o)),
			),
			command[BenchOptions](
				name: "bench",
				about: "Build and run bench blocks",
				flags: bench_flags(),
				args: [file_arg(), program_args()],
				run: o => ok(cmd_bench(o)),
			),
			command[FileOptions](
				name: "load",
				about: "Load a project and print module counts",
				args: [file_arg()],
				run: o => ok(cmd_load(o.file)),
			),
			command[DirectoryOptions](
				name: "parse-dir",
				about: "Parse every .ms file under a directory",
				args: [Arg("directory", help: "The directory")],
				run: o => ok(parse_dir(o.directory)),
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

	if not args.is_empty() and args[0] == "help" and args.length() > 1 {
		if (
			looks_like_code(args[1])
			or (
				args[1] == "--json"
				and args.length() > 2
				and looks_like_code(args[2])
			)
		) {
			return explain_command(args.slice(1, args.length()).get().clone())
		}
	}

	routed := help_route(args)
	if routed != null { return routed }

	root := commands()
	misuse := usage_problem(root, args)

	if misuse != null {
		if misuse.to_stdout {
			void stdout().write(misuse.text.clone()).get()
		} else {
			void (stderr().write(misuse.text.clone()).get())
		}

		return misuse.status
	}

	resolved := resolve_invocation(root, args)

	if resolved.is_error() {
		note(resolved.err().message.trim_end())
		return 2
	}

	return root.execute(resolved.get())
}

// `ms1 test`; with --watch it reruns after each saved change.
fn run_test(options TestOptions) Int {
	if not options.watch { return cmd_test(options) }

	if options.json or options.list {
		note("--watch does not take --json or --list")
		return 2
	}

	again := options.clone()
	watch_loop(options.file, () => void cmd_test(again))
	return 0
}

// The words after the first file, split where the command line had `--`: the files
// before it join the first as roots of the test program, the words after it go to the
// program.
fn split_test_words(words, raw List[String]) List[List[String]] {
	cut := raw.index_of("--") or raw.length() - 1
	after := raw.length() - cut - 1
	head := (words.length() - after).max(0)
	return [(0..head).map(i => words[i].clone()), words.drop(head)]
}

fn cmd_test(given TestOptions) Int {
	parts := split_test_words(given.args, arguments())
	var options = given.clone()
	options.args = parts[1].clone()

	more_files := parts[0].clone()
	if static_unsupported(options.static) { return 2 }

	level := level_of(options.build_type) or ""
	if level == "" { return bad_build_type(options.build_type) }

	problem := option_problem(options)

	if problem != null {
		note(problem)
		return 2
	}

	graph_res := if more_files.is_empty() {
		load_input_cached(options.file, true, build_times_enabled())
	} else {
		load_project_files_with_tests(options.file, more_files)
	}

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
	picked := select_tests(names, options)

	if picked.is_error() {
		note(picked.err().message)
		if options.json {
			print(
				unknown_test_report(picked.err().message).json(
					graph.source_root,
					0,
					1,
				)
			)
		}
		return 1
	}

	var selected = picked.get()

	if not options.shuffle.is_empty() {
		seed := options.shuffle.parse_int()

		if seed == null {
			note(f"--shuffle expects an integer seed, got {options.shuffle}")
			return 1
		}

		selected = shuffle_plan(selected, seed)
		print(f"shuffle seed: {seed}")
	}

	filtered := not (
		options.filter.is_empty()
		and options.test.is_empty()
		and options.match.is_empty()
		and options.exclude.is_empty()
	)

	if selected.is_empty() and filtered {
		report := no_match_report(names.length())

		if options.json {
			print(report.json(graph.source_root, 1, 1))
		} else {
			void stdout().write(report.text.clone()).get()
		}

		return 1
	}

	if options.list {
		report := listing_report(names, selected)

		if options.json {
			print(report.json(graph.source_root, 1, 0))
		} else {
			void stdout().write(report.text.clone()).get()
		}

		return 0
	}

	environment := test_environment(
		options,
		selected.length() < names.length(),
		selected,
	)

	if environment.is_error() {
		note(environment.err().message)
		return 1
	}

	repeat := if options.repeat.is_empty() { 1 } else { options.repeat.parse_int() or 0 }

	if repeat < 1 {
		note(f"--repeat expects a positive count, got {options.repeat}")
		return 1
	}

	if selected.is_empty() {
		report := empty_report(names.length())

		if options.json {
			print(report.json(graph.source_root, repeat, 0))
		} else {
			void stdout().write(report.text.clone()).get()
		}

		return 0
	}

	tmp_res := scratch_dir("ms1-test-")

	if tmp_res.is_error() {
		note(tmp_res.err().message)
		return 1
	}

	folder := tmp_res.get()
	bin := f"{folder.path}/tests"
	records := f"{folder.path}/results"
	built := build_hir(
		hir,
		options.file,
		bin,
		level,
		link_inputs(options.link, options.static),
	)

	if built.is_error() {
		note(built.err().message)
		return 1
	}

	var env = environment.get()
	env.add("MS_TEST_RESULTS", records.clone())

	var status = 0

	for round in 0..repeat {
		void remove(records)

		run_res := run(bin, options.args.clone(), RunOptions(env: env.clone())).wait()

		if run_res.is_error() {
			note(run_res.err().message)
			return 1
		}

		res := run_res.get()
		recorded := read_file(records).wait()
		run_text := if recorded.is_error() {
			""
		} else {
			decode_test_records(recorded.get())
		}
		report := report_tests(
			names,
			selected,
			run_text,
			res.stdout.decode_utf8() or "",
			options.verbose,
			options.fail_fast,
		)
		exit_c := if report.failed == 0 and res.exit_code == 0 { 0 } else { 1 }
		if exit_c != 0 { status = exit_c }

		err_txt := res.stderr.decode_utf8() or ""

		if options.json {
			if round == repeat - 1 {
				print(report.json(graph.source_root, repeat, status))
			}
		} else {
			void stdout().write(report.text.clone()).get()
		}

		if not err_txt.is_empty() {
			void stderr().write(err_txt).get()
		}
		if report.failed > 0 and options.fail_fast { break }

		if res.exit_code < 0 or res.exit_code > 125 {
			void remove(bin)
			void remove(records)

			code := if res.exit_code < 0 { 128 - res.exit_code } else { res.exit_code }
			exit(code.to_uint32() or 1)
		}
	}

	void remove(bin)
	void remove(records)
	return status
}

// The directory a bench runs in: the project directory, or the file's.
fn working_directory_of(file String) String {
	absolute := absolute_path(file)
	if absolute.ends_with("ms.toml") { return dirname(absolute) }

	info := stat(absolute)
	if info.is_ok() and info.get().is_directory() { return absolute }

	return dirname(absolute)
}

// `ms1 bench`: builds the bench entry once, then runs each selected bench in its own
// process and prints its statistics.
fn cmd_bench(options BenchOptions) Int {
	if static_unsupported(options.static) { return 2 }

	level := level_of(options.build_type) or ""
	if level == "" { return bad_build_type(options.build_type) }

	problem := bench_problem(options)

	if problem != null {
		note(problem)
		return 2
	}

	var earlier = Map[String, JsonValue]()

	if not options.baseline.is_empty() {
		// Before the build and the run, which can take minutes.
		bytes := read_file(options.baseline.clone()).wait()
		var text String? = null
		if bytes.is_ok() { text = bytes.get().decode_utf8() }

		if text == null {
			note(
				f"cannot read --baseline {options.baseline}; check that the file exists and can be read"
			)
			return 2
		}

		loaded := read_baseline(text or "", options.baseline)

		if loaded.is_error() {
			note(loaded.err().message)
			return 2
		}

		earlier = loaded.get()
	}

	checked := check_input_bench(options.file)
	root := source_root(options.file)
	if checked.failed() {
		return failed_bench_check(options, checked, root)
	}

	unit := unit_of(checked)
	hir := unit.hir.clone()
	names := hir.test_names.clone()
	var report = BenchReport(
		rows: [],
		available: names.length(),
		repeat: 1,
		exit_code: 1,
		nanos: 0,
		source_root: root.clone(),
		reason: "",
		output: "",
		listed: false,
		completed: false,
	)
	picked := select_names(
		names,
		options.bench,
		options.filter,
		options.match,
		options.exclude,
		"bench",
	)

	if picked.is_error() {
		note(picked.err().message)
		report.reason = "no_match"
		report.problems = [unknown_bench_problem(picked.err().message, "execution", "")]
		report.repeat = 0
		report.available = 0
		if options.json { print(report.json()) }
		return 1
	}

	selected := picked.get()
	filtered := not (
		options.filter.is_empty()
		and options.bench.is_empty()
		and options.match.is_empty()
		and options.exclude.is_empty()
	)
	repeat := if options.list or options.repeat.is_empty() { 1 } else { options.repeat.parse_int() or 1 }
	report.repeat = repeat

	var out = ""

	if selected.is_empty() and filtered {
		out = f"no benches match selection ({names.length()} benches available); use --list to find full module::name identities\n"
		report.reason = "no_match"
		report.completed = true
		return say_bench(options, report, out, 1)
	}

	if options.list {
		out = selected.map(k => f"{names[k]}\n").join("")
		report.rows = (0..selected.length()).map(
			i => BenchRun(
				i,
				0,
				names[selected[i]].clone(),
				"not_run",
				null,
				null,
			)
		)
		report.reason = "listed"
		report.listed = true
		report.completed = true
		return say_bench(options, report, out, 0)
	}

	if selected.is_empty() {
		out = "no bench blocks found: add bench blocks to bench.ms or *_bench.ms files in the project, or pass a .ms file\n0 benches, 0 failed\n"
		report.reason = "no_benches"
		report.completed = true
		return say_bench(options, report, out, 0)
	}

	tmp_res := scratch_dir("ms1-bench-")
	if tmp_res.is_error() {
		return failed_bench_early(options, root, "execution", tmp_res.err().message)
	}

	folder := tmp_res.get()
	bin := f"{folder.path}/bench"
	var program = unit
	program.count_ops = options.ops

	built := build_unit(
		program,
		options.file,
		bin,
		level,
		link_inputs(options.link, options.static),
		"",
	)
	if built.is_error() {
		return failed_bench_early(options, root, "build", built.err().message)
	}

	started := monotonic()
	var failed = 0
	var stopped = false

	for round in 0..repeat {
		for planned in selected {
			if stopped {
				report.rows.append(
					BenchRun(
						report.rows.length(),
						0,
						names[planned].clone(),
						"not_run",
						null,
						null,
					)
				)
				continue
			}

			say_line(options, out, f"RUN {names[planned]}\n")

			began := monotonic()
			outcome := run_one_bench(
				options,
				bin,
				folder.path,
				planned,
				report.rows.length(),
			)
			nanos := monotonic().difference(began).nanos
			index := report.rows.length()

			if outcome.measured {
				stats := outcome.stats or panic("a measured bench has statistics")
				say_line(
					options,
					out,
					f"BENCH {names[planned]}: {describe_stats(stats)}\n",
				)
				report.rows.append(
					BenchRun(
						index,
						nanos,
						names[planned].clone(),
						"passed",
						null,
						stats.clone(),
					)
				)
			} else {
				failed += 1
				say_line(options, out, f"FAIL {names[planned]}: {outcome.message}\n")
				report.rows.append(
					BenchRun(
						index,
						nanos,
						names[planned].clone(),
						"failed",
						outcome.message.clone(),
						null,
					)
				)

				if options.fail_fast {
					report.reason = "fail_fast"
					stopped = true
				}
			}
		}
	}

	report.nanos = monotonic().difference(started).nanos

	var not_run = 0
	for row in report.rows { if row.status == "not_run" { not_run += 1 } }

	var summary = f"{report.rows.length() - not_run} benches, {failed} failed"
	if not_run > 0 { summary = f"{summary}, {not_run} not run" }
	say_line(options, out, f"{summary}\n")

	var status = if failed > 0 { 1 } else { 0 }

	if status == 0 and not options.baseline.is_empty() {
		compared := compare_baseline(report.rows, earlier, fail_over_of(options) or 3.0)
		for line in compared.lines { say_line(options, out, f"{line}\n") }
		if compared.regressed { status = 1 }
	}

	report.completed = true
	return say_bench(options, report, if options.json { out } else { "" }, status)
}

// A bench input that does not check: the diagnostics as text, or in the JSON document.
fn failed_bench_check(options BenchOptions, checked CheckedInput, root String) Int {
	report := render_input(checked, options.json, false)

	if not options.json {
		note(report.err.trim_end())
		return 1
	}

	print(
		BenchReport(
			rows: [],
			available: 0,
			repeat: 0,
			exit_code: 1,
			nanos: 0,
			source_root: root.clone(),
			reason: "compile_error",
			output: "",
			listed: false,
			completed: false,
			problems: report.diagnostics.clone(),
		).json()
	)
	return 1
}

// A run that stopped before any bench ran, in `phase` ("build" or "execution"): the
// message on standard error, and in the JSON document as its one diagnostic.
fn failed_bench_early(options BenchOptions, root, phase, message String) Int {
	note(message)
	if options.json {
		print(
			BenchReport(
				rows: [],
				available: 0,
				repeat: 0,
				exit_code: 1,
				nanos: 0,
				source_root: root.clone(),
				reason: f"{phase}_error",
				output: "",
				listed: false,
				completed: false,
				problems: [
					unknown_bench_problem(
						message,
						phase,
						options.file,
					)
				],
			).json()
		)
	}
	return 1
}

// One line of a run: printed as it happens, or kept for the JSON document.
fn say_line(options BenchOptions, var out String, line String) Void {
	if options.json {
		out = f"{out}{line}"
		return
	}

	void stdout().write(line.clone()).get()
}

// Prints what a bench run wrote, as text or as its JSON document.
fn say_bench(options BenchOptions, report BenchReport, text String, status Int) Int {
	if options.json {
		var finished = report.clone()
		finished.exit_code = status
		finished.output = text.clone()
		print(finished.json())
	} else {
		void stdout().write(text.clone()).get()
	}

	return status
}

// Runs bench `planned` in its own process, which reports only its own statistics.
fn run_one_bench(
	options BenchOptions,
	bin,
	folder String,
	planned,
	round Int,
) BenchOutcome {
	records := f"{folder}/bench-results-{round}"
	var env = Map[String, String]()
	env.add("MS_TEST_SELECT", f"{planned}")
	env.add("MS_TEST_RESULTS", records.clone())
	if not options.time.is_empty() {
		env.add(
			"MS_BENCH_TIME_MS",
			f"{parse_duration(options.time).get().nanos / 1000000}",
		)
	}
	if not options.samples.is_empty() {
		env.add("MS_BENCH_SAMPLES", options.samples.clone())
	}
	if not options.iterations.is_empty() {
		env.add("MS_BENCH_ITERATIONS", options.iterations.clone())
	}

	if options.ops {
		// The counter slows the program, and its count needs one run.
		if options.iterations.is_empty() {
			env.add("MS_BENCH_ITERATIONS", "1")
		}
		if options.samples.is_empty() {
			env.add("MS_BENCH_SAMPLES", "1")
		}
	}

	limit_nanos := if options.timeout.is_empty() {
		DEFAULT_TIMEOUT_NS
	} else {
		parse_duration(options.timeout).get().nanos
	}
	limit Duration? := if limit_nanos > 0 { nanoseconds(limit_nanos) } else { null }
	ran := run(
		bin,
		options.args.clone(),
		RunOptions(
			cwd: working_directory_of(options.file),
			env: env,
			timeout: limit,
		),
	).wait()

	if ran.is_error() {
		if ran.err().kind == "ETIMEDOUT" {
			return BenchOutcome(
				false,
				f"timed out after {describe_limit(limit_nanos)}; the test was cancelled (use --timeout to change the limit, 0 disables it)",
				null,
			)
		}
		return BenchOutcome(false, ran.err().message.clone(), null)
	}

	res := ran.get()
	problem := (res.stderr.decode_utf8() or "").trim_end()

	if res.exit_code != 0 {
		why := if res.exit_code < 0 {
			"test process was terminated by a signal"
		} else {
			f"test process exited with status {res.exit_code}"
		}
		return BenchOutcome(
			false,
			if problem.is_empty() { why } else { problem.clone() },
			null,
		)
	}

	if not problem.is_empty() {
		void stderr().write(f"{problem}\n").get()
	}

	recorded := read_file(records).wait()
	var stats JsonValue? = null
	if recorded.is_ok() { stats = measurement(recorded.get()) }
	void remove(records)

	if stats == null {
		fault := if recorded.is_ok() { first_fault(recorded.get()) } else { null }
		return BenchOutcome(false, fault or "the bench reported no statistics", null)
	}

	return BenchOutcome(true, "", stats)
}

extern fn exit(code UInt32) Void
