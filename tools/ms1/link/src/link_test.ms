// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	read_file, remove, temporary_directory, write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	expect_equal, expect_false, expect_true from "@std/test/test.ms",

	build_glibc_stub_elf64,
	build_glibc_version_script,
	parse_glibc_table from "./glibc_table.ms",
	LinkOptions,
	LinkRequest,
	build_linux_args,
	build_macos_args,
	build_windows_args,
	format_link_advice,
	link_tuning,
	objects_single_dir,
	quote_rsp_arg,
	runtime_link_args from "./link.ms",
	collect_macho_symbols, new_macho_symbols from "./macho.ms",
	write_sdk_stubs from "./sdk_stubs.ms",
)

fn list_contains(xs &List[String], target &String) Bool {
	for x in xs {
		if x == target { return true }
	}
	return false
}

fn read_u16_le(data &Bytes, at Int) Int {
	return data[at].to_int() + data[at + 1].to_int() * 256
}

fn read_u32_le(data &Bytes, at Int) Int {
	b0 := data[at].to_int()
	b1 := data[at + 1].to_int()
	b2 := data[at + 2].to_int()
	b3 := data[at + 3].to_int()
	return b0 + b1 * 256 + b2 * 65536 + b3 * 16777216
}

fn read_u64_le(data &Bytes, at Int) Int {
	return read_u32_le(data, at) + read_u32_le(data, at + 4) * 4294967296
}

fn push_u32_le(var b &BytesBuilder, val Int) Void {
	b.append((val % 256).to_uint8() or 0)
	b.append(((val / 256) % 256).to_uint8() or 0)
	b.append(((val / 65536) % 256).to_uint8() or 0)
	b.append(((val / 16777216) % 256).to_uint8() or 0)
}

fn push_zeros(var b &BytesBuilder, count Int) Void {
	for _i in 0..count {
		b.append(0)
	}
}

fn build_synthetic_macho(with_debug Bool) Bytes {
	// Layout:
	// - 32-byte Mach-O 64 header (2 load commands)
	// - 152-byte LC_SEGMENT_64 (72 header + 1 section of 80 bytes)
	// - 24-byte LC_SYMTAB
	// - 48-byte symbol table (3 x 16-byte nlist_64)
	// - string table: "\0_main\0_printf\0_local\0"
	var b = BytesBuilder()
	push_u32_le(b, 4277009103)
	push_u32_le(b, 0)
	push_u32_le(b, 0)
	push_u32_le(b, 1)
	push_u32_le(b, 2)
	push_u32_le(b, 176)
	push_u32_le(b, 0)
	push_u32_le(b, 0)

	// Command 1: LC_SEGMENT_64 (0x19 = 25), cmdsize = 152, nsects = 1 at offset 64
	push_u32_le(b, 25)
	push_u32_le(b, 152)
	push_zeros(b, 56)
	push_u32_le(b, 1)
	push_u32_le(b, 0)

	if with_debug {
		b.append_bytes("__debug_info".to_bytes())
		push_zeros(b, 68)
	} else {
		b.append_bytes("__text".to_bytes())
		push_zeros(b, 74)
	}

	// Command 2: LC_SYMTAB (2), cmdsize = 24
	strtab := "\u{0000}_main\u{0000}_printf\u{0000}_local\u{0000}".to_bytes()
	push_u32_le(b, 2)
	push_u32_le(b, 24)
	push_u32_le(b, 208)
	push_u32_le(b, 3)
	push_u32_le(b, 256)
	push_u32_le(b, strtab.length().to_int_wrapping())

	// Symbol 0: "_main" (strx=1), type=0x0f (N_SECT | N_EXT), value=0x10 -> defined
	push_u32_le(b, 1)
	b.append(15)
	b.append(1)
	push_zeros(b, 2)
	push_u32_le(b, 16)
	push_u32_le(b, 0)

	// Symbol 1: "_printf" (strx=7), type=0x01 (N_UNDF | N_EXT), value=0 -> undefined
	push_u32_le(b, 7)
	b.append(1)
	b.append(0)
	push_zeros(b, 2)
	push_zeros(b, 8)

	// Symbol 2: "_local" (strx=15), type=0x0e (N_SECT, not N_EXT), value=0x20 ->
	// ignored
	push_u32_le(b, 15)
	b.append(14)
	b.append(1)
	push_zeros(b, 2)
	push_u32_le(b, 32)
	push_u32_le(b, 0)
	b.append_bytes(strtab)
	return b.build()
}

fn pad_right(text &String, width Int) String {
	var out = text.clone()
	while out.length().to_int_wrapping() < width {
		out = f"{out} "
	}
	return out
}

fn wrap_bsd_archive(member_name &String, member &Bytes) Bytes {
	name_bytes := member_name.to_bytes()
	total_size := name_bytes.length() + member.length()
	var b = BytesBuilder()
	b.append_bytes("!<arch>\n".to_bytes())
	b.append_bytes(pad_right(f"#1/{name_bytes.length()}", 16).to_bytes())
	b.append_bytes(pad_right("0", 12).to_bytes())
	b.append_bytes(pad_right("0", 6).to_bytes())
	b.append_bytes(pad_right("0", 6).to_bytes())
	b.append_bytes(pad_right("100644", 8).to_bytes())
	b.append_bytes(pad_right(f"{total_size}", 10).to_bytes())
	b.append_bytes("`\n".to_bytes())
	b.append_bytes(name_bytes)
	b.append_bytes(member)
	if total_size % 2 == 1 {
		b.append(10)
	}
	return b.build()
}

test "linux amd64 and arm64 glibc and musl lld args" {
	req := LinkRequest(
		object: "/tmp/app.o", inputs: ["/rt/libms_runtime.a"], output: "/tmp/app"
	)
	opts_amd64 := LinkOptions(
		lld: "/ms/bin/lld", files: "/ms/files", strip: true, quick: true, musl: false
	)
	args_amd64 := build_linux_args(opts_amd64, req, "amd64", "/ms/files/glibc")
	expect_equal(args_amd64[0], "-flavor")?
	expect_equal(args_amd64[1], "gnu")?
	expect_true(list_contains(args_amd64, "--gc-sections"))?
	expect_true(list_contains(args_amd64, "--eh-frame-hdr"))?
	expect_true(list_contains(args_amd64, "--build-id=sha1"))?
	expect_true(list_contains(args_amd64, "--strip-all"))?
	expect_true(list_contains(args_amd64, "-O0"))?
	expect_true(list_contains(args_amd64, "/lib64/ld-linux-x86-64.so.2"))?
	expect_true(list_contains(args_amd64, "--start-group"))?
	expect_true(list_contains(args_amd64, "/ms/files/libunwind.a"))?
	expect_false(list_contains(args_amd64, "/ms/files/libgcc.a"))?
	expect_true(list_contains(args_amd64, "--as-needed"))?
	expect_true(list_contains(args_amd64, "/ms/files/glibc/libc.so.6"))?
	expect_true(list_contains(args_amd64, "/ms/files/glibc/ld-linux-x86-64.so.2"))?

	opts_arm64 := LinkOptions(lld: "/ms/bin/lld", files: "/ms/files")
	args_arm64 := build_linux_args(opts_arm64, req, "arm64", "/ms/files/glibc")
	expect_true(list_contains(args_arm64, "/lib/ld-linux-aarch64.so.1"))?
	expect_true(list_contains(args_arm64, "/ms/files/libgcc.a"))?
	expect_true(list_contains(args_arm64, "/ms/files/glibc/ld-linux-aarch64.so.1"))?

	opts_musl := LinkOptions(lld: "/ms/bin/lld", files: "/ms/files", musl: true)
	args_musl := build_linux_args(opts_musl, req, "arm64", "")
	expect_true(list_contains(args_musl, "-static"))?
	expect_true(list_contains(args_musl, "--no-dependent-libraries"))?
	expect_true(list_contains(args_musl, "/ms/files/crt1.o"))?
	expect_true(list_contains(args_musl, "/ms/files/crti.o"))?
	expect_true(list_contains(args_musl, "/ms/files/libc.a"))?
	expect_true(list_contains(args_musl, "/ms/files/libgcc.a"))?
	expect_true(list_contains(args_musl, "/ms/files/crtn.o"))?
	expect_false(list_contains(args_musl, "--as-needed"))?
}

test "macos amd64 and arm64 lld args" {
	req := LinkRequest(
		object: "/work/build/app.o", inputs: ["/rt/libms_runtime.a"],
		output: "/work/build/app"
	)
	opts := LinkOptions(lld: "/ms/bin/lld", files: "/ms/files", strip: true)
	args_x64 := build_macos_args(opts, req, "amd64", "/tmp/sdk")
	expect_equal(args_x64[0], "-flavor")?
	expect_equal(args_x64[1], "darwin")?
	expect_equal(args_x64[2], "-arch")?
	expect_equal(args_x64[3], "x86_64")?
	expect_true(list_contains(args_x64, "-dead_strip"))?
	expect_true(list_contains(args_x64, "-ignore_optimization_hints"))?
	expect_true(list_contains(args_x64, "-x"))?
	expect_true(list_contains(args_x64, "-oso_prefix"))?
	expect_true(list_contains(args_x64, "/work/build/"))?
	expect_true(list_contains(args_x64, "-lSystem"))?
	expect_true(list_contains(args_x64, "Security"))?
	expect_true(list_contains(args_x64, "CoreFoundation"))?
	expect_true(list_contains(args_x64, "SystemConfiguration"))?

	args_arm := build_macos_args(opts, req, "arm64", "/tmp/sdk")
	expect_equal(args_arm[3], "arm64")?
}

test "windows amd64 and arm64 lld args" {
	req := LinkRequest(
		object: "C:\\work\\app.o", inputs: ["C:\\rt\\libms_runtime.a"],
		output: "C:\\work\\app"
	)
	opts := LinkOptions(
		lld: "C:\\ms\\bin\\lld.exe", files: "C:\\ms\\files", strip: true
	)
	args_x64 := build_windows_args(opts, req, "amd64")
	expect_equal(args_x64[0], "-flavor")?
	expect_equal(args_x64[1], "gnu")?
	expect_equal(args_x64[2], "-m")?
	expect_equal(args_x64[3], "i386pep")?
	expect_true(list_contains(args_x64, "--gc-sections"))?
	expect_true(list_contains(args_x64, "--subsystem"))?
	expect_true(list_contains(args_x64, "console"))?
	expect_true(list_contains(args_x64, "--no-insert-timestamp"))?
	expect_true(list_contains(args_x64, "--strip-all"))?
	expect_true(list_contains(args_x64, "--start-group"))?
	expect_true(list_contains(args_x64, "--end-group"))?

	args_arm := build_windows_args(opts, req, "arm64")
	expect_equal(args_arm[3], "arm64pe")?
}

test "parse_glibc_table, version script, and ELF64 stub builder" {
	table := """
		# comment line
		libc.so.6 GLIBC_2.2.5 write F
		libc.so.6 GLIBC_2.2.5 stderr D 8
		libc.so.6 GLIBC_2.2.5 _IO_2_1_stderr_ D 0x10 stderr
		libc.so.6 GLIBC_2.2.5 environ D 8
		libc.so.6 GLIBC_2.28 statx F
		libm.so.6 GLIBC_2.2.5 sin F
		short line
	"""
	exports := parse_glibc_table(table)
	expect_equal(exports.length(), 6)?
	expect_equal(exports[0].name, "write")?
	expect_false(exports[0].data)?
	expect_true(exports[1].data)?
	expect_equal(exports[1].size, 8)?
	expect_equal(exports[2].size, 16)?
	expect_equal(exports[2].alias_of, "stderr")?

	script := build_glibc_version_script(exports, "libc.so.6")
	expect_true(script.contains(
		"GLIBC_2.2.5 { global: write; stderr; _IO_2_1_stderr_; environ; };\n"
	))?
	expect_true(script.contains("GLIBC_2.28 { global: statx; };\n"))?

	// Verify x86_64 ELF64 ET_REL stub object
	elf_x64 := build_glibc_stub_elf64(exports, "libc.so.6", "amd64")
	expect_equal(elf_x64[0].to_int(), 127)?
	expect_equal(elf_x64[1].to_int(), 69)?  // 'E'
	expect_equal(elf_x64[2].to_int(), 76)?  // 'L'
	expect_equal(elf_x64[3].to_int(), 70)?  // 'F'
	expect_equal(elf_x64[4].to_int(), 2)?  // ELFCLASS64
	expect_equal(elf_x64[5].to_int(), 1)?  // ELFDATA2LSB
	expect_equal(read_u16_le(elf_x64, 16), 1)?  // ET_REL
	expect_equal(read_u16_le(elf_x64, 18), 62)?  // EM_X86_64
	expect_equal(read_u16_le(elf_x64, 60), 6)?  // 6 sections
	expect_equal(elf_x64[64].to_int(), 195)?  // x86_64 ret (0xc3)

	// Inspect .symtab section header (section 4) and verify symbol entries
	shoff := read_u64_le(elf_x64, 40)
	symtab_sh := shoff + 4 * 64
	symtab_off := read_u64_le(elf_x64, symtab_sh + 24)
	symtab_sz := read_u64_le(elf_x64, symtab_sh + 32)

	// 1 null + 5 libc.so.6 exports = 6 symbols x 24 bytes
	expect_equal(symtab_sz, 6 * 24)?

	// Symbol 1: write (STT_FUNC = 18, shndx=1, val=0, size=1)
	expect_equal(elf_x64[symtab_off + 24 + 4].to_int(), 18)?
	expect_equal(read_u16_le(elf_x64, symtab_off + 24 + 6), 1)?
	expect_equal(read_u64_le(elf_x64, symtab_off + 24 + 16), 1)?

	// Symbol 2: stderr (STT_OBJECT = 17, shndx=2, val=0, size=8)
	stderr_val := read_u64_le(elf_x64, symtab_off + 2 * 24 + 8)
	stderr_sz := read_u64_le(elf_x64, symtab_off + 2 * 24 + 16)
	expect_equal(elf_x64[symtab_off + 2 * 24 + 4].to_int(), 17)?
	expect_equal(read_u16_le(elf_x64, symtab_off + 2 * 24 + 6), 2)?
	expect_equal(stderr_val, 0)?
	expect_equal(stderr_sz, 8)?

	// Symbol 3: _IO_2_1_stderr_ alias of stderr (shares stderr's exact .bss offset!)
	alias_val := read_u64_le(elf_x64, symtab_off + 3 * 24 + 8)
	alias_sz := read_u64_le(elf_x64, symtab_off + 3 * 24 + 16)
	expect_equal(alias_val, stderr_val)?
	expect_equal(alias_sz, 16)?

	// Symbol 4: environ (non-overlapping .bss offset >= 8)
	environ_val := read_u64_le(elf_x64, symtab_off + 4 * 24 + 8)
	expect_equal(environ_val, 8)?

	// Verify aarch64 ELF64 machine & ret instruction
	elf_arm := build_glibc_stub_elf64(exports, "libc.so.6", "arm64")
	expect_equal(read_u16_le(elf_arm, 18), 183)?  // EM_AARCH64
	expect_equal(elf_arm[64].to_int(), 192)?
	expect_equal(elf_arm[65].to_int(), 3)?
	expect_equal(elf_arm[66].to_int(), 95)?
	expect_equal(elf_arm[67].to_int(), 214)?
}

test "macho scanner reads object and BSD archive and debug sections" {
	obj := build_synthetic_macho(true)
	var syms = new_macho_symbols()
	collect_macho_symbols(obj, syms)
	expect_true(syms.debug)?
	expect_equal(syms.defined.length(), 1)?
	expect_equal(syms.defined[0], "_main")?
	expect_equal(syms.undefined.length(), 1)?
	expect_equal(syms.undefined[0], "_printf")?

	ar := wrap_bsd_archive("long_member_name.o", build_synthetic_macho(false))
	var ar_syms = new_macho_symbols()
	collect_macho_symbols(ar, ar_syms)
	expect_false(ar_syms.debug)?
	expect_equal(ar_syms.defined.length(), 1)?
	expect_equal(ar_syms.defined[0], "_main")?
	expect_equal(ar_syms.undefined.length(), 1)?
	expect_equal(ar_syms.undefined[0], "_printf")?
}

test "write_sdk_stubs routes frameworks and filters defined symbols" {
	dir := temporary_directory("ms-sdk-test-")?
	var syms = new_macho_symbols()
	syms.defined.append("_my_fn")
	syms.undefined.append("_my_fn")
	syms.undefined.append("_printf")
	syms.undefined.append("_printf")
	syms.undefined.append("_SecTrustEvaluate")
	syms.undefined.append("_CFRelease")
	syms.undefined.append("_SCNetworkReachabilityCreateWithName")
	write_sdk_stubs(dir, "arm64", syms)?

	sys_raw := read_file(lexical_path(dir.clone()).join(["usr/lib/libSystem.tbd"]).text).wait()?
	sys_text := sys_raw.decode_utf8() or ""
	expect_true(sys_text.contains("targets: [ arm64-macos ]"))?
	expect_true(sys_text.contains("'_printf'"))?
	expect_true(sys_text.contains("'dyld_stub_binder'"))?
	expect_false(sys_text.contains("'_my_fn'"))?

	sec_raw := read_file(
		lexical_path(dir.clone()).join(
			["System/Library/Frameworks/Security.framework/Security.tbd"]
		).text
	).wait()?
	sec_text := sec_raw.decode_utf8() or ""
	expect_true(sec_text.contains("'_SecTrustEvaluate'"))?

	cf_raw := read_file(
		lexical_path(dir.clone()).join(
			[
				"System/Library/Frameworks/CoreFoundation.framework/CoreFoundation.tbd"
			]
		).text
	).wait()?
	cf_text := cf_raw.decode_utf8() or ""
	expect_true(cf_text.contains("'_CFRelease'"))?

	sc_raw := read_file(
		lexical_path(dir.clone())
		.join(
			[
				"System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration.tbd"
			]
		)
		.text
	).wait()?
	sc_text := sc_raw.decode_utf8() or ""
	expect_true(sc_text.contains("'_SCNetworkReachabilityCreateWithName'"))?
	void remove(dir, recursive: true)
}

test "format_link_advice distinguishes foreign vs runtime symbols and glibc hint" {
	foreign := format_link_advice(
		"ld.lld: error: undefined symbol: my_c_func  \n", true, false
	)
	expect_true(foreign.contains("my_c_func is not part of the Manuscript runtime"))?
	expect_true(foreign.contains("glibc 2.28"))?

	runtime_err := format_link_advice(
		"ld.lld: error: undefined symbol: msrt_alloc\n", true, true
	)
	expect_true(runtime_err.contains("reinstall ms"))?
	expect_false(runtime_err.contains("glibc 2.28"))?

	macos_err := format_link_advice(
		"ld64.lld: error: undefined symbol: _custom_sym\n", false, false
	)
	expect_true(macos_err.contains("_custom_sym is not part of the Manuscript runtime"))?
	expect_false(macos_err.contains("glibc 2.28"))?
}

test "runtime_link_args reads archives manifest including glibc compat" {
	dir := temporary_directory("ms-rt-args-")?
	manifest := lexical_path(dir.clone()).join(["archives"]).text
	write_file(
		manifest, "libms_runtime.a\n\n  libms_glibc_compat.a  \nlibms_stdlib.a\n",
		replace: true
	).wait()?

	args := runtime_link_args(dir)?
	expect_equal(args.length(), 3)?
	expect_equal(args[0], lexical_path(dir.clone()).join(["libms_runtime.a"]).text)?
	expect_equal(args[1], lexical_path(dir.clone()).join(["libms_glibc_compat.a"]).text)?
	expect_equal(args[2], lexical_path(dir.clone()).join(["libms_stdlib.a"]).text)?

	missing := runtime_link_args(lexical_path(dir.clone()).join(["nonexistent"]).text)
	expect_true(missing.is_error())?
	void remove(dir, recursive: true)
}

test "build types choose the linker tuning" {
	expect_true(link_tuning("debug").quick)?
	expect_false(link_tuning("debug").strip)?
	expect_false(link_tuning("release").quick)?
	expect_false(link_tuning("release").strip)?
	expect_true(link_tuning("minsizerel").strip)?
	expect_false(link_tuning("minsizerel").quick)?
}

test "quote_rsp_arg escapes POSIX and Windows paths" {
	expect_equal(quote_rsp_arg("/tmp/my app/a.o", false), "\"/tmp/my app/a.o\"")?
	expect_equal(quote_rsp_arg("a\"b\\c", false), "\"a\\\"b\\\\c\"")?
	expect_equal(
		quote_rsp_arg("C:\\Program Files\\ms\\a.o", true),
		"\"C:\\Program Files\\ms\\a.o\""
	)?
	expect_equal(quote_rsp_arg("C:\\dir\\", true), "\"C:\\dir\\\\\"")?
	expect_equal(quote_rsp_arg("a\\\"b", true), "\"a\\\\\\\"b\"")?
}

test "objects_single_dir and multi-dir macOS args omit -oso_prefix" {
	same_dir := LinkRequest(
		object: "/cache/ab/11.o", inputs: ["/cache/ab/22.o", "/rt/libms_runtime.a"],
		output: "/work/app"
	)
	expect_true(objects_single_dir(same_dir))?

	multi_dir := LinkRequest(
		object: "/cache/ab/11.o", inputs: ["/cache/cd/22.o", "/rt/libms_runtime.a"],
		output: "/work/app"
	)
	expect_false(objects_single_dir(multi_dir))?

	opts := LinkOptions(lld: "/ms/bin/lld", files: "/ms/files")
	args := build_macos_args(opts, multi_dir, "arm64", "/tmp/sdk")
	expect_false(list_contains(args, "-oso_prefix"))?
}
