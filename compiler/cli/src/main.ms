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
	run from "@std/os/process.ms",
	Os, os, system_info from "@std/os/system.ms",
	host_tree, walk from "@std/os/tree.ms",

	emit_llvm_ir from "@emit/emit_llvm.ms",
	compile_llvm_ir from "@emit/llvm_ffi.ms",
	emit_cranelift_object from "@emit_cl/emit_cl.ms",
	check_ast from "@hir/check.ms",
	check_project_hir from "@hir/check_project.ms",
	HirModule from "@hir/hir.ms",
	check_workspace from "@hir/workspace.ms",
	link_objects, runtime_link_args from "@link/link.ms",
	lower_hir from "@mir/lower.ms",
	print_mir from "@mir/print.ms",
	verify_mir from "@mir/verify.ms",
	optimize_mir from "@opt/opt.ms",
	check_ownership from "@own/check.ms",
	load_project from "@project/loader.ms",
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

fn load_hir_for(path String) HirModule! {
	if path != "/dev/stdin" {
		graph := load_project(path)?

		if not graph.diags.is_empty() {
			for d in graph.diags { note(d) }
			return error(Error("project load failed"))
		}

		return ok(check_project_hir(graph))
	}

	src := read_source(path)?
	return ok(check_ast(parse(0, src)))
}

fn build_file(path, output String, debug Bool, link_libs List[String]) Int {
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

	if debug and not mir.uses_runtime {
		cl_lib := env_or("MS_CRANELIFT", "")

		if cl_lib == "" {
			note("MS_CRANELIFT is not set")
			return 1
		}

		obj_res := emit_cranelift_object(cl_lib, mir)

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
		if file.ends_with("ms.toml") {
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

		return compile_to_object(file, debug, "check")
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

	note(f"unknown command `{cmd}`")
	return 2
}

extern fn exit(code UInt32) Void
