// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.process.run
// ms: allow_effect std.system.read

// Native executable linker using child `lld` across all 6 targets
// (Linux amd64/arm64 glibc + static musl, macOS amd64/arm64, Windows amd64/arm64).
// Mirrors src/compiler/link/{link,link_job,link_linux,link_macos,link_windows}.c.
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	HashAlgorithm from "@std/crypto/crypto.ms",
	hex_encode from "@std/data/encoding.ms",
	canonicalize,
	create_directory,
	exists,
	read_file,
	remove,
	rename,
	temporary_directory,
	write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	RunOptions, process_info, run from "@std/os/process.ms",
	Os, os, system_info from "@std/os/system.ms",

	ensure_glibc_stubs, glibc_libraries from "./glibc_table.ms",
	collect_macho_symbols, new_macho_symbols from "./macho.ms",
	write_sdk_stubs from "./sdk_stubs.ms",
)

export type LinkOptions {
	lld, files String
	strip, quick, musl Bool = false
	target_os Os? = null
	target_arch String? = null
}

// What a build type asks of the linker: MinSizeRel strips the symbols, and Debug links
// with `-O0` (lld's default `-O1` merges strings across the archives, slowing a link
// the program's author runs after every edit).
export type LinkTuning {
	strip, quick Bool = false
}

export fn link_tuning(level &String) LinkTuning {
	return LinkTuning(strip: level == "minsizerel", quick: level == "debug")
}

export type LinkRequest {
	object String
	inputs List[String]
	output String
	temporary Bool = false
}

fn is_arm64(arch &String) Bool {
	return arch == "arm64" or arch == "aarch64"
}

fn darwin_arch_name(arch &String) String {
	if is_arm64(arch) { return "arm64" }
	return "x86_64"
}

fn directory_with_separator(path &String) String {
	slash := path.last_index_of("/")
	if slash == null { return "" }

	return path.view(0, slash + 1).clone()
}

fn has_extension(path &String) Bool {
	name := lexical_path(path).basename()
	return name.index_of(".") != null
}

fn is_runtime_symbol(name &String) Bool {
	return name.starts_with("msrt_") or name.starts_with("msstd_")
}

// Formats actionable linker failure advice from `lld` output (mirrors link_job.c &
// link_linux.c).
export fn format_link_advice(detail &String, is_linux, musl Bool) String {
	marker := "undefined symbol: "
	marker_len := marker.length()
	var pos = 0
	var foreign = ""
	detail_len := detail.length()

	while pos < detail_len.to_int_wrapping() {
		rest := detail.view(pos.to_uint64_wrapping(), detail_len)
		found := rest.index_of(marker)
		if found == null { break }

		start := pos + found.to_int_wrapping() + marker_len.to_int_wrapping()
		var end = start
		raw := detail.to_bytes()
		while end < detail_len.to_int_wrapping() and raw[end] != 10 and raw[end] != 13 {
			end += 1
		}

		var trimmed_end = end
		while trimmed_end > start and raw[trimmed_end - 1] == 32 {
			trimmed_end -= 1
		}

		name := detail.view(
			start.to_uint64_wrapping(), trimmed_end.to_uint64_wrapping()
		).clone()
		pos = end

		if not name.is_empty() and not is_runtime_symbol(name) {
			foreign = name
			break
		}
	}

	advice := if not foreign.is_empty() {
		f"{foreign} is not part of the Manuscript runtime; if an extern fn declares it, pass the object or static library that defines it with --link <file>"
	} else {
		"A missing symbol or library usually means the Manuscript runtime does not match this compiler, not a mistake in your source; reinstall ms"
	}
	if is_linux and not musl {
		return f"{advice}. Programs link against glibc 2.28, so an object built against a newer glibc may need symbols it lacks; pass --static to link musl instead"
	}

	return advice
}

// Builds `lld` argument vector for Linux amd64/arm64 (glibc 2.28 stubs or static musl).
export fn build_linux_args(
	options &LinkOptions, req &LinkRequest, arch, stubs_dir &String
) List[String] {
	var args = [
		"-flavor", "gnu", "--gc-sections", "--eh-frame-hdr", "--build-id=sha1", "-o",
		req.output.clone()
	]
	if options.strip {
		args.append("--strip-all")
	}
	if options.quick { args.append("-O0") }

	if options.musl {
		args.append("-static")
		args.append("--no-dependent-libraries")
		args.append(lexical_path(options.files.clone()).join(["crt1.o"]).text)
		args.append(lexical_path(options.files.clone()).join(["crti.o"]).text)
	} else {
		loader := if is_arm64(arch) {
			"/lib/ld-linux-aarch64.so.1"
		} else {
			"/lib64/ld-linux-x86-64.so.2"
		}
		args.append("--dynamic-linker")
		args.append(loader.clone())
		args.append("-z")
		args.append("now")
		args.append("-z")
		args.append("relro")
	}

	args.append(req.object.clone())
	args.append("--start-group")
	args.extend(req.inputs.clone())
	args.append(lexical_path(options.files.clone()).join(["libunwind.a"]).text)
	if is_arm64(arch) {
		args.append(lexical_path(options.files.clone()).join(["libgcc.a"]).text)
	}
	if options.musl {
		args.append(lexical_path(options.files.clone()).join(["libc.a"]).text)
	}
	args.append("--end-group")

	if options.musl {
		args.append(lexical_path(options.files.clone()).join(["crtn.o"]).text)
		return args
	}

	args.append("--as-needed")
	for lib in glibc_libraries(arch) {
		args.append(lexical_path(stubs_dir.clone()).join([lib.clone()]).text)
	}
	return args
}

// Checks whether all object inputs live in the same parent directory.
export fn objects_single_dir(req &LinkRequest) Bool {
	first := directory_with_separator(req.object)
	for input in req.inputs {
		if input.ends_with(".o") and directory_with_separator(input) != first {
			return false
		}
	}
	return true
}

// Builds `lld` argument vector for macOS amd64/arm64 using generated TBD v4 SDK stubs.
export fn build_macos_args(
	options &LinkOptions, req &LinkRequest, arch, scratch_dir &String
) List[String] {
	var args = [
		"-flavor", "darwin", "-arch", darwin_arch_name(arch), "-platform_version",
		"macos", "12.0", "12.0", "-syslibroot", scratch_dir.clone(), "-dead_strip",
		"-ignore_optimization_hints"
	]
	if options.strip {
		args.append("-x")
	}

	if objects_single_dir(req) {
		oso := directory_with_separator(req.object)

		if not oso.is_empty() {
			args.append("-oso_prefix")
			args.append(oso)
		}
	}

	args.append("-o")
	args.append(req.output.clone())
	args.append(req.object.clone())
	args.extend(req.inputs.clone())
	args.append("-lSystem")
	args.append("-framework")
	args.append("Security")
	args.append("-framework")
	args.append("CoreFoundation")
	args.append("-framework")
	args.append("SystemConfiguration")
	return args
}

fn windows_libraries() List[String] {
	return [
		"libmingw32.a", "libunwind.a", "libmoldname.a", "libmingwex.a", "libucrt.a",
		"libadvapi32.a", "libbcrypt.a", "libcrypt32.a", "libdbghelp.a", "libntdll.a",
		"libsecur32.a", "libshell32.a", "libuser32.a", "libuserenv.a", "libiphlpapi.a",
		"libpsapi.a", "libole32.a", "libws2_32.a", "libsynchronization.a",
		"libclang_rt.builtins.a", "libkernel32.a"
	]
}

// Builds `lld` argument vector for Windows amd64/arm64 over mingw-w64 CRT and import
// libs.
export fn build_windows_args(
	options &LinkOptions, req &LinkRequest, arch &String
) List[String] {
	machine := if is_arm64(arch) { "arm64pe" } else { "i386pep" }
	var args = [
		"-flavor", "gnu", "-m", machine.clone(), "--gc-sections", "--subsystem",
		"console", "--no-insert-timestamp", "-o", req.output.clone()
	]
	if options.strip {
		args.append("--strip-all")
	}
	args.append(lexical_path(options.files.clone()).join(["crt2.o"]).text)
	args.append(req.object.clone())
	args.append("--start-group")
	args.extend(req.inputs.clone())
	for lib in windows_libraries() {
		args.append(lexical_path(options.files.clone()).join([lib.clone()]).text)
	}
	args.append("--end-group")
	return args
}

// Quotes one argument for lld's response-file parser (Windows vs POSIX rules).
export fn quote_rsp_arg(arg &String, windows Bool) String {
	raw := arg.to_bytes()
	var out = BytesBuilder()
	out.append(34)

	if windows {
		var slashes = 0

		for i in 0..raw.length().to_int_wrapping() {
			b := raw.get(i.to_uint64_wrapping())

			if b == 92 {
				slashes += 1
			} else if b == 34 {
				for _s in 0..(slashes * 2 + 1) { out.append(92) }
				out.append(34)
				slashes = 0
			} else {
				for _s in 0..slashes { out.append(92) }
				slashes = 0
				out.append(b)
			}
		}

		for _s in 0..(slashes * 2) { out.append(92) }
	} else {
		for i in 0..raw.length().to_int_wrapping() {
			b := raw.get(i.to_uint64_wrapping())
			if b == 34 or b == 92 {
				out.append(92)
			}
			out.append(b)
		}
	}

	out.append(34)
	return out.build().decode_utf8() or arg.clone()
}

fn run_lld(lld &String, args &List[String], output &String, is_linux, musl Bool) Void! {
	var run_args = args.clone()
	var rsp_path = ""
	total_bytes := args.map(a => a.length() + 1).sum()

	if args.length() > 64 or total_bytes > 8192 {
		// Keep `-flavor <kind>` before `@rsp` so lld selects the right driver before
		// expanding.
		prefix := if args.length() >= 2 and args[0] == "-flavor" { 2 } else { 0 }
		windows := os() == Os.Windows
		rest := args.slice(prefix.to_uint64_wrapping(), args.length())?
		lines := rest.map(a => quote_rsp_arg(a, windows))
		rsp_path = f"{output}.link.rsp"
		write_file(rsp_path, f"{lines.join("\n")}\n", replace: true).wait()?
		run_args = args.slice(0, prefix.to_uint64_wrapping())?.clone()
		run_args.append(f"@{rsp_path}")
	}

	res := run(lld, run_args).wait()
	if not rsp_path.is_empty() { void remove(rsp_path) }

	out := res?
	if out.exit_code == 0 { return ok(void) }

	var detail = out.stderr.decode_utf8() or ""
	if detail.is_empty() {
		detail = out.stdout.decode_utf8() or "linker failed"
	}
	detail = f"the bundled linker failed: {detail.trim_end()}"

	advice := format_link_advice(detail, is_linux, musl)
	return error(
		Error(f"linking failed; the linker output follows. {advice}:\n{detail}")
	)
}

fn absolute_posix(path &String) String {
	if path.starts_with("/") { return path.clone() }

	cwd := canonicalize(".").get_or(".")
	return lexical_path(cwd).join([path.clone()]).text
}

// Copies `path` into `dir` under the hash of its bytes, so the same object has the same
// name wherever it was built.
fn stage_object(dir, path &String) String! {
	bytes := read_file(path).wait()?
	staged := lexical_path(dir.clone()).join(
		[f"{hex_encode(HashAlgorithm.Sha256.digest(bytes))}.o"]
	).text
	write_file(staged, bytes, replace: true).wait()?
	return ok(staged)
}

// The debug map of a Mach-O binary names the object files its DWARF lives in. Objects
// from a build cache sit in a directory that depends on the compiler, which would make
// the binary differ between two builds of the same program. Staging them in one
// directory under content names lets `-oso_prefix` leave only those names in the
// binary.
fn stage_debug_objects(scratch &String, req &LinkRequest) LinkRequest! {
	dir := lexical_path(scratch.clone()).join(["objects"]).text
	create_directory(dir, recursive: true)?

	object := stage_object(dir, req.object)?
	var inputs = List[String]()
	for input in req.inputs {
		inputs.append(
			if input.ends_with(".o") {
				stage_object(dir, input)?
			} else {
				input.clone()
			}
		)
	}
	return ok(LinkRequest(
		object: object, inputs: inputs, output: req.output.clone(),
		temporary: req.temporary
	))
}

fn link_macos(options &LinkOptions, req &LinkRequest, arch &String) Void! {
	scratch := temporary_directory("ms-sdk-")?
	var symbols = new_macho_symbols()
	obj_bytes := read_file(req.object).wait()

	if obj_bytes.is_error() {
		void remove(scratch, recursive: true)
		return error(Error(f"cannot read {req.object}"))
	}

	collect_macho_symbols(obj_bytes.get(), symbols)

	for input in req.inputs {
		in_bytes := read_file(input).wait()

		if in_bytes.is_error() {
			void remove(scratch, recursive: true)
			return error(Error(f"cannot read {input}"))
		}

		collect_macho_symbols(in_bytes.get(), symbols)
	}

	wrote := write_sdk_stubs(scratch, darwin_arch_name(arch), symbols)

	if wrote.is_error() {
		void remove(scratch, recursive: true)
		return error(wrote.err().clone())
	}

	var linking = req.clone()

	if symbols.debug and not req.temporary and not objects_single_dir(req) {
		staged := stage_debug_objects(scratch, req)

		if staged.is_error() {
			void remove(scratch, recursive: true)
			return error(staged.err().clone())
		}

		linking = staged.get().clone()
	}

	abs_obj := absolute_posix(linking.object)
	abs_out := absolute_posix(linking.output)
	abs_inputs := linking.inputs.map(input => absolute_posix(input))
	abs_req := LinkRequest(
		object: abs_obj.clone(), inputs: abs_inputs, output: abs_out.clone(),
		temporary: req.temporary
	)
	args := build_macos_args(options, abs_req, arch, scratch)
	linked := run_lld(options.lld, args, abs_out, false, false)

	if linked.is_error() {
		void remove(scratch, recursive: true)
		return error(linked.err().clone())
	}

	if symbols.debug and not req.temporary {
		companion := f"{abs_out}.dSYM"
		dsym_cwd := if objects_single_dir(abs_req) {
			lexical_path(abs_obj).dirname().text
		} else {
			"/"
		}
		dsym := run(
			"dsymutil", [abs_out.clone(), "-o", companion],
			options: RunOptions(cwd: dsym_cwd.clone())
		).wait()

		if dsym.is_ok() and dsym.get().exit_code != 0 {
			void remove(scratch, recursive: true)

			msg := dsym.get().stderr.decode_utf8() or "dsymutil failed"
			return error(Error(f"dsymutil failed: {msg}"))
		}
	}

	void remove(scratch, recursive: true)
}

fn link_windows(options &LinkOptions, req &LinkRequest, arch &String) Void! {
	args := build_windows_args(options, req, arch)
	run_lld(options.lld, args, req.output, false, false)?

	if not exists(req.output).get_or(false) and not has_extension(req.output) {
		suffixed := f"{req.output}.exe"

		if exists(suffixed).get_or(false) {
			renamed := rename(suffixed, req.output)
			if renamed.is_error() {
				return error(Error(f"cannot place the executable {req.output}"))
			}
		}
	}
}

// Links `req.object` and `req.inputs` into `req.output` using child `lld`.
export fn link_executable(options &LinkOptions, req &LinkRequest) Void! {
	target_os := options.target_os or os()
	target_arch := options.target_arch.clone() or system_info().architecture
	if target_os == Os.Macos {
		return link_macos(options, req, target_arch)
	}
	if target_os == Os.Windows {
		return link_windows(options, req, target_arch)
	}

	stubs_dir := if not options.musl {
		ensure_glibc_stubs(options.lld, options.files, target_arch)?
	} else {
		""
	}
	args := build_linux_args(options, req, target_arch, stubs_dir)
	return run_lld(options.lld, args, req.output, true, options.musl)
}

// Reads `<runtime_dir>/archives` and returns runtime archive paths for `lld`.
export fn runtime_link_args(runtime_dir &String) List[String]! {
	manifest := lexical_path(runtime_dir.clone()).join(["archives"]).text
	if not exists(manifest).get_or(false) {
		return error(Error(f"runtime archives manifest not found: {manifest}"))
	}

	raw := read_file(manifest).wait()?
	text := ok_or(raw.decode_utf8(), Error(f"invalid UTF-8 in {manifest}"))?
	var args = List[String]()

	for line in text.lines() {
		name := line.trim()
		if not name.is_empty() {
			args.append(lexical_path(runtime_dir.clone()).join([name.clone()]).text)
		}
	}

	return ok(args)
}

fn lld_filename() String {
	if os() == Os.Windows { return "lld.exe" }
	return "lld"
}

fn upward_ms_root(start &String) String? {
	var dir = canonicalize(start).get_or(start.clone())

	for _step in 0..32 {
		candidate := lexical_path(dir.clone()).join(
			[".artifacts", "bootstrap", "ms", "lib", "ms"]
		).text
		if exists(lexical_path(candidate.clone()).join(["files"]).text).get_or(false) {
			return candidate
		}

		parent := lexical_path(dir).dirname().text
		if parent == dir or parent.is_empty() { return null }

		dir = parent
	}

	return null
}

fn discover_ms_root() String? {
	info := process_info()

	if info.is_ok() {
		bin := lexical_path(info.get().executable).dirname().text
		installed := lexical_path(lexical_path(bin).dirname().text).join(
			["lib", "ms"]
		).text
		if exists(lexical_path(installed.clone()).join(["files"]).text).get_or(false) {
			return installed
		}

		found := upward_ms_root(bin)
		if found != null { return found }
	}

	return upward_ms_root(".")
}

fn resolve_lld(lld_path &String) String {
	if not lld_path.is_empty() {
		if os() == Os.Windows and not exists(lld_path).get_or(false) {
			with_exe := f"{lld_path}.exe"
			if exists(with_exe).get_or(false) { return with_exe }
		}

		return lld_path.clone()
	}

	root := discover_ms_root()

	if root != null {
		candidate := lexical_path(root.clone()).join(["bin", lld_filename()]).text
		if exists(candidate).get_or(false) { return candidate }
	}

	return lld_filename()
}

fn resolve_files_dir(lld &String, inputs &List[String]) String {
	if lld.contains("/") or lld.contains("\\") {
		from_lld := lexical_path(
			lexical_path(lexical_path(lld).dirname().text).dirname().text
		).join(["files"]).text
		if exists(from_lld).get_or(false) { return from_lld }
	}

	for item in inputs {
		if item.contains("/") or item.contains("\\") {
			from_input := lexical_path(
				lexical_path(
					lexical_path(item).dirname().text
				).dirname().text
			).join(["files"]).text
			if exists(from_input).get_or(false) { return from_input }
		}
	}

	root := discover_ms_root()
	if root != null { return lexical_path(root.clone()).join(["files"]).text }

	return ""
}

fn has_glibc_compat(inputs &List[String]) Bool {
	for item in inputs {
		if item.ends_with("libms_glibc_compat.a") { return true }
	}
	return false
}

// Links one or more object files already on disk (such as cached `.o` entries) into
// `output`.
export fn link_object_files(
	objects &List[String], output, lld_path &String, extra_libs &List[String],
	tuning &LinkTuning
) Void! {
	if objects.is_empty() {
		return error(Error("link_object_files: at least one object file is required"))
	}

	var musl = false
	var inputs = objects.slice(1, objects.length())?.clone()

	for item in extra_libs {
		if item == "--static" {
			musl = true
		} else {
			inputs.append(item.clone())
		}
	}

	lld := resolve_lld(lld_path)
	files_dir := resolve_files_dir(lld, inputs)

	// When a program has `uses_runtime == false`, `tools/ms1/cli` omits
	// `runtime_link_args`. On Linux glibc we still need `libms_glibc_compat.a` to
	// define `_start`; `--gc-sections` drops everything else.
	if (
		os() == Os.Linux and not musl and not has_glibc_compat(inputs)
		and not files_dir.is_empty()
	) {
		compat := lexical_path(lexical_path(files_dir).dirname().text).join(
			["runtime", "libms_glibc_compat.a"]
		).text
		if exists(compat).get_or(false) {
			inputs.append(compat)
		}
	}

	return link_executable(
		LinkOptions(
			lld: lld, files: files_dir, strip: tuning.strip, quick: tuning.quick,
			musl: musl
		),
		LinkRequest(
			object: objects[0].clone(), inputs: inputs, output: output.clone()
		),
	)
}

// Backwards-compatible wrapper called by `tools/ms1/cli/src/main.ms`. `extra_libs`
// holds the files to link, plus the `--static` marker that chooses musl.
export fn link_objects(
	obj &Bytes, output, lld_path &String, extra_libs &List[String], tuning &LinkTuning
) Void! {
	obj_path := f"{output}.o"
	write_file(obj_path, obj, replace: true).wait()?

	res := link_object_files([obj_path.clone()], output, lld_path, extra_libs, tuning)
	void remove(obj_path)
	return res
}

export fn link_object(obj &Bytes, output, lld_path &String) Void! => link_objects(
	obj, output, lld_path, List[String](), LinkTuning()
)
