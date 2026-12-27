// ms: allow_effect ffi
// ms: allow_effect std.clock.read
// ms: allow_effect std.console.read
// ms: allow_effect std.console.write
// ms: allow_effect std.env.read
// ms: allow_effect std.env.write
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// ms1: compact, idiomatic self-hosted Manuscript compiler CLI.
import (
	stderr, stdout from "@std/io/io.ms",
	create_directory, read_file, remove, temporary_directory,
	write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	args, run, working_directory from "@std/os/process.ms",
	Os, os, system_info from "@std/os/system.ms",

	check_program from "./check.ms",
	DiagBag, format_diags from "./diag.ms",
	emit_cranelift_object from "./emit_cl.ms",
	emit_llvm_ir from "./emit_llvm.ms",
	discover, use_installed_stdlib from "./layout.ms",
	link_objects, link_tuning, runtime_link_args from "./link.ms",
	compile_llvm_ir from "./llvm_ffi.ms",
	lower_program from "./lower.ms",
	print_mir, verify_mir from "./mir.ms",
	optimize_mir from "./opt.ms",
	check_ownership from "./own.ms",
	load_program from "./project.ms",
	format_source, lint_program, search_symbols from "./tooling.ms",
)

VERSION String := "2026.12.1-ms1"

fn note(msg &String) Void {
	void stderr().write(f"{msg}\n").get()
}

fn out_str(msg &String) Void {
	void stdout().write(msg).get()
}

fn host_triple() String {
	arch := system_info().architecture
	is_arm := arch == "arm64" or arch == "aarch64"
	if os() == Os.Macos {
		return if is_arm { "arm64-apple-macosx11.0.0" } else { "x86_64-apple-macosx10.15.0" }
	}
	if os() == Os.Windows {
		return if is_arm { "aarch64-pc-windows-msvc" } else { "x86_64-pc-windows-msvc" }
	}

	return if is_arm { "aarch64-unknown-linux-gnu" } else { "x86_64-unknown-linux-gnu" }
}

type BuildOpts {
	input String = "."
	output String = ""
	build_type String = "Debug"
	emit_kind, only_phase String = ""
	extra_links List[String] = []
	static_link, check_fmt Bool = false
	run_args List[String] = []
}

fn parse_opts(argv &List[String], start UInt) BuildOpts {
	var o = BuildOpts()
	var i = start
	var saw_input = false

	while i < argv.length() {
		a := argv[i]

		if a == "--" {
			i += 1

			while i < argv.length() {
				o.run_args.append(argv[i].clone())
				i += 1
			}

			break
		}

		if a == "-o" and i + 1 < argv.length() {
			o.output = argv[i + 1].clone()
			i += 2
			continue
		}

		if a == "--build-type" and i + 1 < argv.length() {
			o.build_type = argv[i + 1].clone()
			i += 2
			continue
		}

		if a == "--emit" and i + 1 < argv.length() {
			o.emit_kind = argv[i + 1].clone()
			i += 2
			continue
		}

		if a == "--only" and i + 1 < argv.length() {
			o.only_phase = argv[i + 1].clone()
			i += 2
			continue
		}

		if a == "--link" and i + 1 < argv.length() {
			o.extra_links.append(argv[i + 1].clone())
			i += 2
			continue
		}

		if a == "--static" {
			o.static_link = true
			i += 1
			continue
		}

		if a == "--check" {
			o.check_fmt = true
			i += 1
			continue
		}

		if not a.starts_with("-") and not saw_input {
			o.input = a.clone()
			saw_input = true
		}

		i += 1
	}

	return o
}

fn compile_to_exe(opts &BuildOpts, test_mode Bool) String? {
	var diags = DiagBag()
	prog := load_program(opts.input, false, diags)

	if diags.has_errors() {
		note(format_diags(diags.items, prog.sources))
		return null
	}

	checked := check_program(prog, diags)

	if diags.has_errors() {
		note(format_diags(diags.items, prog.sources))
		return null
	}

	drops := check_ownership(prog, checked, diags)

	if diags.has_errors() {
		note(format_diags(diags.items, prog.sources))
		return null
	}

	var mir = lower_program(prog, checked, drops, test_mode)
	ver_errs := verify_mir(mir)

	if not ver_errs.is_empty() {
		for e in ver_errs { note(f"mir verify: {e}") }
		return null
	}

	is_release := (
		opts.build_type.lower() == "release" or opts.build_type.lower() == "minsizerel"
	)
	if is_release { optimize_mir(mir) }

	if opts.emit_kind == "mir" {
		out_str(print_mir(mir))
		return ""
	}

	triple := host_triple()

	if opts.emit_kind == "ir" {
		out_str(emit_llvm_ir(mir, triple))
		return ""
	}

	lay := discover()
	obj_res := if is_release {
		compile_llvm_ir(lay.llvm, triple, "default<O2>", 2, emit_llvm_ir(mir, triple))
	} else {
		emit_cranelift_object(lay.cranelift, triple, mir)
	}

	if obj_res.is_error() {
		note(f"codegen failed: {obj_res.err().message}")
		return null
	}

	tmp := temporary_directory(prefix: "ms1-").get_or("/tmp")
	exe_path := if not opts.output.is_empty() {
		opts.output.clone()
	} else {
		lexical_path(tmp).join(["ms1_out_bin"]).text
	}
	tuning := link_tuning(opts.build_type.lower())
	var inputs = runtime_link_args(lay.runtime).get_or([])
	inputs.extend(opts.extra_links)

	lres := link_objects(obj_res.get(), exe_path, lay.lld, inputs, tuning)

	if lres.is_error() {
		note(lres.err().message)
		return null
	}

	return exe_path
}

fn cmd_check(opts &BuildOpts) Int {
	var diags = DiagBag()
	prog := load_program(opts.input, false, diags)

	if diags.has_errors() {
		note(format_diags(diags.items, prog.sources))
		return 1
	}

	if opts.only_phase == "parse" { return 0 }

	checked := check_program(prog, diags)

	if diags.has_errors() {
		note(format_diags(diags.items, prog.sources))
		return 1
	}

	void check_ownership(prog, checked, diags)
	if opts.only_phase == "lint" or opts.only_phase.is_empty() {
		lint_program(prog, diags)
	}

	if diags.has_errors() {
		note(format_diags(diags.items, prog.sources))
		return 1
	}

	return 0
}

fn cmd_fmt(opts &BuildOpts) Int {
	raw := read_file(opts.input).wait()

	if raw.is_error() {
		note(f"cannot read {opts.input}")
		return 1
	}

	src := raw.get().decode_utf8() or ""
	formatted := format_source(src)

	if opts.check_fmt {
		if formatted != src {
			note(f"Formatting needed: {opts.input}")
			return 1
		}

		return 0
	}

	if write_file(opts.input, formatted, replace: true).wait().is_error() {
		note(f"cannot write {opts.input}")
		return 1
	}

	return 0
}

fn cmd_init(name &String) Int {
	dir := if name.is_empty() or name == "." {
		working_directory().get_or(".")
	} else {
		name.clone()
	}
	void create_directory(lexical_path(dir).join(["src"]).text, recursive: true)

	proj_name := lexical_path(dir).basename()
	toml := f"[project]\nname = \"{proj_name}\"\nsource = \"src\"\nentry = \"src/main.ms\"\n"
	main_ms := "fn main() Void {\n\tprint(\"Hello, Manuscript!\")\n}\n"
	void write_file(lexical_path(dir).join(["ms.toml"]).text, toml, replace: true).wait()
	void write_file(
		lexical_path(dir).join(["src", "main.ms"]).text, main_ms, replace: true
	).wait()
	return 0
}

fn print_usage() Void {
	out_str(
		"ms1 — self-hosted Manuscript compiler\n\n"
		+ "Commands:\n"
		+ "  build <path>   Compile to native executable (LLVM Release / Cranelift Debug)\n"
		+ "  run <path>     Compile and execute\n"
		+ "  test <path>    Compile and run test blocks\n"
		+ "  check <path>   Parse, type-check, ownership-check, and lint\n"
		+ "  fmt <file>     Format Manuscript source\n"
		+ "  search [q]     Search standard library symbols\n"
		+ "  init [dir]     Initialize a new Manuscript project\n"
		+ "  version        Print version\n"
	)
}

fn main() Int {
	use_installed_stdlib()

	argv := args()

	if argv.is_empty() {
		print_usage()
		return 0
	}

	cmd := argv[0]
	opts := parse_opts(argv, 1)

	return match cmd {
		"version" | "--version" | "-V" => {
			out_str(f"Manuscript {VERSION}\n")
			0
		}
		"help" | "--help" | "-h" => {
			print_usage()
			0
		}
		"check" => cmd_check(opts)
		"fmt" => cmd_fmt(opts)
		"init" => cmd_init(opts.input)
		"search" => {
			var diags = DiagBag()
			prog := load_program(".", false, diags)
			q := if argv.length() > 1 { argv[1].clone() } else { "" }
			out_str(search_symbols(prog.config.stdlib_dir, q))
			0
		}
		"build" => {
			exe := compile_to_exe(opts, false)
			if exe == null { return 1 }
			0
		}
		"run" => {
			exe := compile_to_exe(opts, false)
			if exe == null or exe.is_empty() { return 1 }

			res := run(exe.clone(), opts.run_args).wait()
			void remove(exe)
			if res.is_error() { return 1 }

			child := res.get()
			out_str(child.stdout.decode_utf8() or "")

			err_s := child.stderr.decode_utf8() or ""
			if not err_s.is_empty() { note(err_s) }
			child.exit_code
		}
		"test" => {
			exe := compile_to_exe(opts, true)
			if exe == null or exe.is_empty() { return 1 }

			res := run(exe.clone(), []).wait()
			void remove(exe)
			if res.is_error() { return 1 }

			child := res.get()
			out_str(child.stdout.decode_utf8() or "")

			err_s := child.stderr.decode_utf8() or ""
			if not err_s.is_empty() { note(err_s) }
			child.exit_code
		}
		_ => {
			note(f"ms1: unknown command '{cmd}'")
			print_usage()
			1
		}
	}
}
