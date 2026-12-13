// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

// Generates `src/abi/abi.h` and `src/stdlib/internal/abi/types.ms` from
// `src/abi/abi.def`. Run `ms run tools/abi-gen.ms` to rewrite both files, or `--check`
// to verify they match.

import (
	read_file, write_file from "@std/os/fs.ms",
	args from "@std/os/process.ms",
)

type FieldDef {
	c_name, ms_name, kind String
}

type StructDef {
	name String
	fields List[FieldDef]
}

type EnumItem {
	name, value String
}

type EnumDef {
	c_name, c_prefix, ms_prefix, count_name String
	items List[EnumItem]
}

type OpaqueDef {
	name String
	c_fwd Bool
}

type AbiSchema {
	structs List[StructDef]
	enums List[EnumDef]
	opaques List[OpaqueDef]
}

type TypeInfo {
	c_type, ms_type String
	size, align UInt
}

fn scalar_type_info(kind &String) TypeInfo? {
	return match kind {
		"ptr_u8" => TypeInfo("uint8_t *", "UInt", 8, 8)
		"u64" => TypeInfo("uint64_t", "UInt", 8, 8)
		"i64" => TypeInfo("int64_t", "Int", 8, 8)
		"i64_uint" => TypeInfo("int64_t", "UInt", 8, 8)
		"f64" => TypeInfo("double", "Float", 8, 8)
		"bool" => TypeInfo("uint8_t", "Bool", 1, 1)
		_ => null
	}
}

fn type_info(kind &String) TypeInfo {
	found := scalar_type_info(kind)
	if found != null { return found }

	return match kind {
		"string" => TypeInfo("MsString", "String", 16, 8)
		"bytes" => TypeInfo("MsBytes", "Bytes", 24, 8)
		"list_bytes" => TypeInfo("MsList", "List[Bytes]", 24, 8)
		"list_string" => TypeInfo("MsList", "List[String]", 24, 8)
		"list_dn" => TypeInfo("MsList", "List[MsDnEntry]", 24, 8)
		_ => TypeInfo("int64_t", "Int", 8, 8)
	}
}

fn align_up(v, a UInt) UInt {
	return (v + a - 1) / a * a
}

fn words_of(line &String) List[String] {
	return line.trim().split(" ").filter(part => not part.is_empty()).map(
		part => part.clone()
	)
}

type ParseState {
	schema AbiSchema
	in_struct, in_enum Bool
	cur_struct StructDef
	cur_enum EnumDef
}

fn finish_block(var st &ParseState) Void {
	if st.in_struct {
		st.schema.structs.append(st.cur_struct.clone())
		st.cur_struct = StructDef("", [])
		st.in_struct = false
	} else if st.in_enum {
		st.schema.enums.append(st.cur_enum.clone())
		st.cur_enum = EnumDef("", "", "", "", [])
		st.in_enum = false
	}
}

fn start_enum(var st &ParseState, parts &List[String]) Void {
	st.in_enum = true

	count_name := if parts.length() >= 6 and parts[4] == "count" {
		parts[5].clone()
	} else {
		""
	}
	st.cur_enum = EnumDef(
		parts[1].clone(), parts[2].clone(), parts[3].clone(), count_name, []
	)
}

fn parse_line(var st &ParseState, parts &List[String]) Void {
	head := parts[0]

	if head == "struct" {
		st.in_struct = true
		st.cur_struct = StructDef(parts[1].clone(), [])
	} else if head == "enum" {
		start_enum(st, parts)
	} else if head == "opaque" {
		c_fwd := parts.length() >= 3 and parts[2] == "c_fwd"
		st.schema.opaques.append(OpaqueDef(parts[1].clone(), c_fwd))
	} else if head == "end" {
		finish_block(st)
	} else if st.in_struct {
		ms_name := if parts.length() >= 3 { parts[2].clone() } else { parts[0].clone() }
		st.cur_struct.fields.append(
			FieldDef(parts[0].clone(), ms_name, parts[1].clone())
		)
	} else if st.in_enum {
		st.cur_enum.items.append(EnumItem(parts[0].clone(), parts[1].clone()))
	}
}

fn parse_schema(text &String) AbiSchema {
	var st = ParseState(
		AbiSchema([], [], []), false, false, StructDef("", []),
		EnumDef("", "", "", "", [])
	)

	for raw in text.split("\n") {
		trimmed := raw.trim()
		if trimmed.is_empty() or trimmed.starts_with("#") { continue }

		parse_line(st, words_of(trimmed))
	}

	return st.schema
}

fn append_c_struct(var lines &List[String], s &StructDef) Void {
	lines.append(f"typedef struct {s.name} \{")

	var off UInt = 0
	var max_align UInt = 1
	var checks = List[String](reserve: s.fields.length())

	for f in s.fields {
		ti := type_info(f.kind)
		off = align_up(off, ti.align)
		if ti.align > max_align { max_align = ti.align }

		sep := if ti.c_type.ends_with("*") { "" } else { " " }
		lines.append(f"  {ti.c_type}{sep}{f.c_name};")
		checks.append(f"offsetof({s.name}, {f.c_name}) == {off}")
		off += ti.size
	}

	total := align_up(off, max_align)
	lines.append(f"\} {s.name};")
	lines.append(f"_Static_assert(sizeof({s.name}) == {total}, \"{s.name} size\");")
	for chk in checks { lines.append(f"_Static_assert({chk}, \"{s.name} layout\");") }
	lines.append("")
}

fn append_c_enum(var lines &List[String], e &EnumDef) Void {
	var entries = e.items.map(item => f"{e.c_prefix}{item.name} = {item.value}")
	if not e.count_name.is_empty() {
		entries.append(f"{e.count_name} = {e.items.length()}")
	}

	one_line := f"typedef enum {e.c_name} \{ {entries.join(", ")} \} {e.c_name};"

	if one_line.length() <= 120 {
		lines.append(one_line)
	} else {
		lines.append(f"typedef enum {e.c_name} \{")

		n := entries.length()

		for i in 0..n {
			comma := if i + 1 < n { "," } else { "" }
			lines.append(f"  {entries[i]}{comma}")
		}

		lines.append(f"\} {e.c_name};")
	}

	lines.append("")
}

fn render_c_header(schema &AbiSchema) String {
	var lines List[String] = [
		"/* Generated from src/abi/abi.def by `ms run tools/abi-gen.ms`. Do not edit by hand. */",
		"#ifndef MS_ABI_ABI_H",
		"#define MS_ABI_ABI_H",
		"",
		"#include <stddef.h>",
		"#include <stdint.h>",
		"#include \"base/bytes.h\"",
		"#include \"base/desc.h\"",
		"#include \"base/list.h\"",
		"#include \"base/map.h\"",
		"#include \"base/string.h\"",
		"",
		"_Static_assert(offsetof(MsString, tagged) == 8 && sizeof(MsString) == 16, \"MsString layout\");",
		"_Static_assert(offsetof(MsList, len) == 8 && offsetof(MsList, cap) == 16 && sizeof(MsList) == 24, \"MsList layout\");",
		"_Static_assert(sizeof(MsBytes) == sizeof(MsList), \"MsBytes layout\");",
		"_Static_assert(offsetof(MsMap, slots) == 0 && offsetof(MsMap, index) == 8 && offsetof(MsMap, len) == 16 &&",
		"                   offsetof(MsMap, used) == 24 && offsetof(MsMap, cap) == 32 && offsetof(MsMap, mask) == 40 &&",
		"                   sizeof(MsMap) == 48,",
		"               \"MsMap layout\");",
		"",
	]
	for s in schema.structs { append_c_struct(lines, s) }
	for e in schema.enums { append_c_enum(lines, e) }
	for op in schema.opaques {
		if op.c_fwd { lines.append(f"typedef struct {op.name} {op.name};") }
	}
	lines.append("")
	lines.append("#endif")
	return lines.join("\n") + "\n"
}

fn append_ms_struct(var lines &List[String], s &StructDef) Void {
	lines.append(f"export type {s.name} \{")

	var i UInt = 0
	n := s.fields.length()

	while i < n {
		ty := type_info(s.fields[i].kind).ms_type
		var group List[String] = [s.fields[i].ms_name.clone()]
		i += 1

		while i < n and type_info(s.fields[i].kind).ms_type == ty {
			group.append(s.fields[i].ms_name.clone())
			i += 1
		}

		lines.append(f"\t{group.join(", ")} {ty}")
	}

	lines.append("}")
	lines.append("")
}

fn render_ms_types(schema &AbiSchema) String {
	var lines List[String] = [
		"// Generated from src/abi/abi.def by `ms run tools/abi-gen.ms`. Do not edit by hand.",
		"",
		"import Bytes from \"@std/bytes.ms\"",
		"",
	]
	for s in schema.structs { append_ms_struct(lines, s) }
	for e in schema.enums {
		for item in e.items {
			lines.append(f"export {e.ms_prefix}{item.name} := {item.value}")
		}
	}
	lines.append("")

	for op in schema.opaques {
		lines.append(f"export extern type {op.name}")
		lines.append("")
	}

	return lines.join("\n").trim() + "\n"
}

fn read_utf8(path &String) String! {
	raw := read_file(path).wait()?
	return ok(raw.decode_utf8() or "")
}

fn main() Void! {
	check_only := args().any(a => a == "--check")
	def_text := read_utf8("src/abi/abi.def")?
	schema := parse_schema(def_text)
	want_c := render_c_header(schema)
	want_ms := render_ms_types(schema)

	if check_only {
		got_c := read_utf8("src/abi/abi.h")?
		got_ms := read_utf8("src/stdlib/internal/abi/types.ms")?
		if got_c != want_c or got_ms != want_ms {
			return error(Error(
				"abi-gen: src/abi/abi.h or src/stdlib/internal/abi/types.ms is out of date; run `ms run tools/abi-gen.ms`"
			))
		}

		return ok()
	}

	write_file("src/abi/abi.h", want_c.view_bytes(), replace: true).wait()?
	write_file("src/stdlib/internal/abi/types.ms", want_ms.view_bytes(), replace: true).wait()?
}
