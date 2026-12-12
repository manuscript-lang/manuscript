// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write
// ms: allow_effect std.process.read
// ms: allow_effect std.process.run

// Linux glibc 2.28 export table parser, pure-Manuscript ELF64 stub object builder,
// version-script builder, and atomic on-demand stub generator. Mirrors
// src/compiler/link/glibc_table.c & glibc_stubs.c without invoking `clang` or LLVM.
import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	create_directory,
	exists,
	read_file,
	remove,
	rename,
	write_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	process_info, run from "@std/os/process.ms",
)

export type GlibcExport {
	soname, version, name String
	data Bool
	size Int
	alias_of String
}

fn is_arm64(arch &String) Bool {
	return arch == "arm64" or arch == "aarch64"
}

export fn glibc_libraries(arch &String) List[String] {
	loader := if is_arm64(arch) { "ld-linux-aarch64.so.1" } else { "ld-linux-x86-64.so.2" }
	return [
		"libpthread.so.0", "libc.so.6", "libm.so.6", "libdl.so.2", "librt.so.1",
		loader.clone()
	]
}

fn split_fields(line &String) List[String] {
	var out = List[String]()
	raw := line.to_bytes()
	n := raw.length()
	var i = 0

	while i < n.to_int_wrapping() and out.length() < 6 {
		while i < n.to_int_wrapping() and (raw[i] == 32 or raw[i] == 9 or raw[i] == 13) {
			i += 1
		}

		start := i
		while i < n.to_int_wrapping() and raw[i] != 32 and raw[i] != 9 and raw[i] != 13 {
			i += 1
		}

		if i > start {
			part := (
				raw.view(
					start.to_uint64_wrapping(), i.to_uint64_wrapping()
				).decode_utf8()
				or ""
			)
			out.append(part)
		}
	}

	return out
}

fn hex_digit_value(b UInt8) Int {
	if b >= 48 and b <= 57 { return b.to_int() - 48 }
	if b >= 97 and b <= 102 { return b.to_int() - 87 }
	if b >= 65 and b <= 70 { return b.to_int() - 55 }

	return -1
}

fn parse_hex(digits &String) Int {
	raw := digits.to_bytes()
	n := raw.length()
	var i = 0
	if n > 2 and raw[0] == 48 and (raw[1] == 120 or raw[1] == 88) {
		i = 2
	}

	var value = 0

	while i < n.to_int_wrapping() {
		digit := hex_digit_value(raw[i])
		if digit < 0 { break }

		value = value * 16 + digit
		i += 1
	}

	return value
}

export fn parse_glibc_table(text &String) List[GlibcExport] {
	var out = List[GlibcExport]()

	for line in text.lines() {
		fields := split_fields(line)
		if fields.length() < 4 { continue }
		if fields[0].starts_with("#") { continue }

		is_data := fields[3].starts_with("D")
		var size = 0
		var alias_of = ""
		if is_data and fields.length() > 4 {
			size = parse_hex(fields[4])
		}
		if is_data and fields.length() > 5 {
			alias_of = fields[5].clone()
		}
		out.append(GlibcExport(
			soname: fields[0].clone(), version: fields[1].clone(),
			name: fields[2].clone(), data: is_data, size: size, alias_of: alias_of
		))
	}

	return out
}

fn align8(n Int) Int {
	return ((n + 7) / 8) * 8
}

fn push_u16_le(var b &BytesBuilder, val Int) Void {
	b.append((val % 256).to_uint8() or 0)
	b.append(((val / 256) % 256).to_uint8() or 0)
}

fn push_u32_le(var b &BytesBuilder, val Int) Void {
	b.append((val % 256).to_uint8() or 0)
	b.append(((val / 256) % 256).to_uint8() or 0)
	b.append(((val / 65536) % 256).to_uint8() or 0)
	b.append(((val / 16777216) % 256).to_uint8() or 0)
}

fn push_u64_le(var b &BytesBuilder, val Int) Void {
	var cur = val

	for _i in 0..8 {
		b.append((cur % 256).to_uint8() or 0)
		cur /= 256
	}
}

fn pad_to_8(var b &BytesBuilder) Void {
	rem := b.length() % 8
	if rem == 0 { return }

	for _i in 0..(8 - rem) {
		b.append(0)
	}
}

fn push_sym64(var b &BytesBuilder, name_off, info, shndx, value, size Int) Void {
	push_u32_le(b, name_off)
	b.append(info.to_uint8() or 0)
	b.append(0)
	push_u16_le(b, shndx)
	push_u64_le(b, value)
	push_u64_le(b, size)
}

fn push_shdr64(
	var b &BytesBuilder, name_off, sh_type, flags, offset, size, link, info, addralign,
	entsize Int
) Void {
	push_u32_le(b, name_off)
	push_u32_le(b, sh_type)
	push_u64_le(b, flags)
	push_u64_le(b, 0)
	push_u64_le(b, offset)
	push_u64_le(b, size)
	push_u32_le(b, link)
	push_u32_le(b, info)
	push_u64_le(b, addralign)
	push_u64_le(b, entsize)
}

// Emits a minimal 64-bit little-endian ELF relocatable object (`ET_REL`) defining all
// exports for `soname` (`EM_X86_64` or `EM_AARCH64`). Function exports point to a `ret`
// stub in `.text`; data exports occupy 8-byte-aligned slots in `.bss`, and data aliases
// share their target's exact `.bss` offset and size.
export fn build_glibc_stub_elf64(
	exports &List[GlibcExport], soname, arch &String
) Bytes {
	arm64 := is_arm64(arch)
	machine := if arm64 { 183 } else { 62 }
	text_size := if arm64 { 4 } else { 1 }

	// Pass 1: assign non-overlapping 8-byte-aligned `.bss` offsets for primary data
	// symbols.
	var bss_offsets = Map[String, Int]()
	var bss_sizes = Map[String, Int]()
	var bss_size = 0

	for entry in exports {
		if entry.soname != soname { continue }

		if entry.data and entry.alias_of.is_empty() {
			sz := if entry.size > 0 { entry.size } else { 1 }
			bss_offsets[entry.name.clone()] = bss_size
			bss_sizes[entry.name.clone()] = sz
			bss_size = align8(bss_size + sz)
		}
	}

	// Pass 2: build `.strtab` and `.symtab` (entry 0 is STN_UNDEF).
	var strtab = BytesBuilder()
	strtab.append(0)

	var symtab = BytesBuilder()
	push_sym64(symtab, 0, 0, 0, 0, 0)

	for entry in exports {
		if entry.soname != soname { continue }

		name_off := strtab.length()
		strtab.append_bytes(entry.name.to_bytes())
		strtab.append(0)

		if entry.data {
			var sym_val = 0
			var sym_sz = if entry.size > 0 { entry.size } else { 1 }

			if not entry.alias_of.is_empty() {
				found_off := bss_offsets.get(entry.alias_of)
				found_sz := bss_sizes.get(entry.alias_of)

				if found_off != null {
					sym_val = found_off
					if entry.size == 0 and found_sz != null { sym_sz = found_sz }
				} else {
					sym_val = bss_size
					bss_size = align8(bss_size + sym_sz)
				}
			} else {
				sym_val = bss_offsets.get(entry.name) or 0
				sym_sz = bss_sizes.get(entry.name) or sym_sz
			}

			// STB_GLOBAL (1 << 4) | STT_OBJECT (1) = 17, shndx = 2 (.bss)
			push_sym64(symtab, name_off.to_int_wrapping(), 17, 2, sym_val, sym_sz)
		} else {
			// STB_GLOBAL (1 << 4) | STT_FUNC (2) = 18, shndx = 1 (.text)
			push_sym64(symtab, name_off.to_int_wrapping(), 18, 1, 0, text_size)
		}
	}

	strtab_bytes := strtab.build()
	symtab_bytes := symtab.build()

	// `.shstrtab`: "\0.text\0.bss\0.strtab\0.symtab\0.shstrtab\0"
	shstrtab := "\u{0000}.text\u{0000}.bss\u{0000}.strtab\u{0000}.symtab\u{0000}.shstrtab\u{0000}".to_bytes()

	// Compute section offsets (ELF header is 64 bytes).
	text_off := 64
	strtab_off := text_off + text_size
	symtab_off := align8(strtab_off + strtab_bytes.length().to_int_wrapping())
	shstrtab_off := symtab_off + symtab_bytes.length().to_int_wrapping()
	shoff := align8(shstrtab_off + shstrtab.length().to_int_wrapping())
	var out = BytesBuilder()

	// ELF64 header (64 bytes)
	out.append(127)
	out.append_bytes("ELF".to_bytes())
	out.append(2)  // ELFCLASS64
	out.append(1)  // ELFDATA2LSB
	out.append(1)  // EV_CURRENT
	out.append(0)  // ELFOSABI_NONE
	for _i in 0..8 {
		out.append(0)
	}
	push_u16_le(out, 1)  // ET_REL
	push_u16_le(out, machine)
	push_u32_le(out, 1)  // EV_CURRENT
	push_u64_le(out, 0)  // e_entry
	push_u64_le(out, 0)  // e_phoff
	push_u64_le(out, shoff)
	push_u32_le(out, 0)  // e_flags
	push_u16_le(out, 64)  // e_ehsize
	push_u16_le(out, 0)  // e_phentsize
	push_u16_le(out, 0)  // e_phnum
	push_u16_le(out, 64)  // e_shentsize
	push_u16_le(out, 6)  // e_shnum
	push_u16_le(out, 5)  // e_shstrndx

	// Section 1: .text
	if arm64 {
		// aarch64 `ret`: 0xd65f03c0 little-endian
		out.append(192)
		out.append(3)
		out.append(95)
		out.append(214)
	} else {
		// x86_64 `ret`: 0xc3
		out.append(195)
	}

	// Section 3: .strtab
	out.append_bytes(strtab_bytes)
	pad_to_8(out)

	// Section 4: .symtab
	out.append_bytes(symtab_bytes)

	// Section 5: .shstrtab
	out.append_bytes(shstrtab)
	pad_to_8(out)

	// Section Header Table (6 x 64 bytes)
	// 0: SHT_NULL
	push_shdr64(out, 0, 0, 0, 0, 0, 0, 0, 0, 0)

	// 1: .text (SHT_PROGBITS=1, SHF_ALLOC|SHF_EXECINSTR=6)
	push_shdr64(out, 1, 1, 6, text_off, text_size, 0, 0, 4, 0)

	// 2: .bss (SHT_NOBITS=8, SHF_WRITE|SHF_ALLOC=3)
	push_shdr64(out, 7, 8, 3, text_off + text_size, bss_size, 0, 0, 8, 0)

	// 3: .strtab (SHT_STRTAB=3)
	push_shdr64(
		out, 12, 3, 0, strtab_off, strtab_bytes.length().to_int_wrapping(), 0, 0, 1, 0
	)

	// 4: .symtab (SHT_SYMTAB=2, sh_link=3, sh_info=1, entsize=24)
	push_shdr64(
		out, 20, 2, 0, symtab_off, symtab_bytes.length().to_int_wrapping(), 3, 1, 8, 24
	)

	// 5: .shstrtab (SHT_STRTAB=3)
	push_shdr64(
		out, 28, 3, 0, shstrtab_off, shstrtab.length().to_int_wrapping(), 0, 0, 1, 0
	)
	return out.build()
}

export fn build_glibc_version_script(
	exports &List[GlibcExport], soname &String
) String {
	var versions = List[String]()
	var seen = Map[String, Bool]()

	for entry in exports {
		if entry.soname != soname { continue }

		if seen.get(entry.version) == null {
			seen[entry.version.clone()] = true
			versions.append(entry.version.clone())
		}
	}

	var parts = List[String]()

	for ver in versions {
		parts.append(f"{ver} \{ global:")
		for entry in exports {
			if entry.soname == soname and entry.version == ver {
				parts.append(f" {entry.name};")
			}
		}
		parts.append(" };\n")
	}

	return parts.join("")
}

fn build_one_stub(lld, stage, arch, soname &String, exports &List[GlibcExport]) Void! {
	obj_path := lexical_path(stage.clone()).join([f"{soname}.o"]).text
	script_path := lexical_path(stage.clone()).join([f"{soname}.map"]).text
	lib_path := lexical_path(stage.clone()).join([soname.clone()]).text
	obj := build_glibc_stub_elf64(exports, soname, arch)
	script := build_glibc_version_script(exports, soname)
	write_file(obj_path, obj, replace: true).wait()?
	write_file(script_path, script, replace: true).wait()?

	lld_res := run(
		lld,
		[
			"-flavor", "gnu", "-shared", "-soname", soname.clone(), "--version-script",
			script_path.clone(), "-o", lib_path.clone(), obj_path.clone()
		],
	).wait()?
	void remove(obj_path)
	void remove(script_path)

	if lld_res.exit_code != 0 {
		msg := lld_res.stderr.decode_utf8() or "lld failed"
		return error(Error(f"cannot link glibc stub {soname}: {msg}"))
	}
}

fn create_stage_dir(files_dir &String) String! {
	var pid = 0
	info := process_info()
	if info.is_ok() { pid = info.get().pid }

	for attempt in 0..64 {
		candidate := lexical_path(files_dir.clone()).join(
			[f".glibc-{pid}-{attempt}"]
		).text
		if create_directory(candidate).is_ok() {
			return ok(candidate)
		}
	}

	return error(Error(f"cannot create the glibc stubs in {files_dir}"))
}

// Ensures `<files_dir>/glibc` contains the 6 glibc 2.28 stub libraries.
// Fast path: returns immediately when `<files_dir>/glibc/.ok` already exists.
export fn ensure_glibc_stubs(lld, files_dir, arch &String) String! {
	target := lexical_path(files_dir.clone()).join(["glibc"]).text
	done := lexical_path(target.clone()).join([".ok"]).text
	if exists(done).get_or(false) { return ok(target) }

	table_path := lexical_path(files_dir.clone()).join(["glibc.symbols"]).text
	raw := read_file(table_path).wait()?
	text := ok_or(
		raw.decode_utf8(),
		Error(f"cannot read the symbol table for the glibc stubs in {table_path}")
	)?
	exports := parse_glibc_table(text)
	stage := create_stage_dir(files_dir)?

	for soname in glibc_libraries(arch) {
		built := build_one_stub(lld, stage, arch, soname, exports)

		if built.is_error() {
			void remove(stage, recursive: true)
			return error(built.err().clone())
		}
	}

	stage_done := lexical_path(stage.clone()).join([".ok"]).text
	marked := write_file(stage_done, "", replace: true).wait()

	if marked.is_error() {
		void remove(stage, recursive: true)
		return error(marked.err().clone())
	}

	moved := rename(stage, target)

	if moved.is_error() {
		void remove(stage, recursive: true)
		if exists(done).get_or(false) { return ok(target) }

		return error(Error(f"cannot install the glibc stubs in {target}"))
	}

	return ok(target)
}
