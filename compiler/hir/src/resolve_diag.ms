// ms: allow_effect std.fs.read

// Resolution diagnostic formatters & import validation: MS2001 (unknown
// binding/type/member, prelude reuse), MS2002 (imports), MS2003 (redundant prelude).
// Ports
// src/compiler/check/{names_hint,names_habit,resolve,members,import_errors,import_fix}.c.
import (
	Checker from "./check_state.ms",
	ensure_std_exports from "./std_exports.ms",
	suggest_closest, suggest_list from "./suggest.ms",
	TY_BOOL,
	TY_BYTES,
	TY_FLOAT32,
	TY_FLOAT64,
	TY_STRING,
	TY_VOID,
	enum_idx,
	is_enum_ty,
	is_int_type,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_result_ty,
	is_struct_ty,
	nullable_inner,
	struct_idx,
	type_display from "./types.ms",
	AST_NONE,
	Ast,
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_EXTERN_TYPE,
	NK_FN_DECL,
	NK_IMPORT_DECL,
	NK_INTERFACE_DECL,
	NK_TYPE_ALIAS,
	NK_TYPE_DECL,
	NK_TYPE_FN,
	NK_TYPE_REF from "@syntax/ast.ms",
	ProjectGraph from "@syntax/graph.ms",
	Diagnostic, Span from "@syntax/span.ms",
)

// Exact MS_PRELUDE_TYPES list from src/abi/prelude.h.
export fn is_prelude_type_name(name String) Bool {
	return (
		name == "Equal"
		or name == "Stringable"
		or name == "Comparable"
		or name == "Hashable"
		or name == "Clonable"
		or name == "Optional"
		or name == "Result"
		or name == "Error"
		or name == "List"
		or name == "Map"
		or name == "Set"
		or name == "ListEntry"
		or name == "MapEntry"
	)
}

export fn is_intrinsic_name(name String) Bool {
	return (
		name == "Bool"
		or name == "Int"
		or name == "Float"
		or name == "Int8"
		or name == "Int16"
		or name == "Int32"
		or name == "Int64"
		or name == "UInt8"
		or name == "UInt16"
		or name == "UInt32"
		or name == "UInt64"
		or name == "Float32"
		or name == "Float64"
		or name == "String"
		or name == "Void"
		or name == "Never"
	)
}

export fn report_intrinsic_reuse(var cx Checker, move span Span, name String) Void {
	pt := Span(span.file, span.start, span.start)
	cx.hir.diags.append(
		Diagnostic(
			"resolution",
			pt,
			f"duplicate or intrinsic name {name}; this name is already declared, imported, or built in, so rename one of them",
			code: "MS2001",
		)
	)
}

export fn report_prelude_reuse(var cx Checker, move span Span, name String) Void {
	pt := Span(span.file, span.start, span.start)
	cx.hir.diags.append(
		Diagnostic(
			"resolution",
			pt,
			f"declaration {name} reuses a prelude name; rename it, because {name} always refers to the standard declaration",
			code: "MS2001",
		)
	)
}

type BindingHabit {
	text String
	edit String?
}

fn lookup_binding_habit(name String) BindingHabit? {
	if name == "range" {
		return BindingHabit(
			"there is no range function: write start..end for the integers from start up to but excluding end, or range_by from \"@std/collections/collections.ms\" for a stepped list",
			null,
		)
	}
	if name == "nil" or name == "none" or name == "None" or name == "undefined" {
		return BindingHabit(
			"Manuscript writes absence as null: a nullable `T?` is a `T` or null, and a present value is just the value, which converts where a nullable is expected",
			"null",
		)
	}
	if name == "Some" {
		return BindingHabit(
			"there is no Some: a plain value converts where an Optional is expected, so pass it directly",
			null,
		)
	}
	if name == "Ok" {
		return BindingHabit(
			"write the lowercase ok(value) for a successful Result",
			"ok",
		)
	}
	if name == "Err" or name == "err" or name == "Error" {
		return BindingHabit(
			"write error(cause) for a failed Result, where cause has the Result's error type",
			"error",
		)
	}
	if name == "True" {
		return BindingHabit("booleans are lowercase: write true and false", "true")
	}
	if name == "False" {
		return BindingHabit("booleans are lowercase: write true and false", "false")
	}
	if name == "len" {
		return BindingHabit(
			"there is no len() function: call the length member, e.g. xs.length() (String length is bytes; scalar_length counts scalars)",
			null,
		)
	}
	if name == "str" or name == "toString" or name == "repr" or name == "sprintf" {
		return BindingHabit(
			"to make text, interpolate: f\"{value}\", or call value.to_string()",
			null,
		)
	}
	if (
		name == "int"
		or name == "parseInt"
		or name == "atoi"
		or name == "Number"
		or name == "parse_int"
	) {
		return BindingHabit(
			"parse text with text.parse_int(), which returns Int?; Float has truncate_to_int()",
			null,
		)
	}
	if name == "float" or name == "parseFloat" or name == "parse_float" {
		return BindingHabit(
			"parse text with parse_float (import parse_float from \"@std/math/math.ms\"), which returns a Result; an Int converts with value.to_float()",
			null,
		)
	}
	if name == "Object" or name == "Array" or name == "dict" or name == "list" {
		return BindingHabit(
			"use the prelude List[T] and Map[K, V] types without imports; read a Map with m.keys(), m.values() or m.entries()",
			null,
		)
	}
	if name == "Math" or name == "math" {
		return BindingHabit(
			"the math functions (floor, sqrt, pow, ...) are in \"@std/math/math.ms\": import floor from \"@std/math/math.ms\"",
			null,
		)
	}
	if (
		name == "console"
		or name == "System"
		or name == "fmt"
		or name == "os"
		or name == "println"
		or name == "printf"
		or name == "puts"
		or name == "echo"
	) {
		return BindingHabit(
			f"there is no {name}: use print(value), which writes any value and a newline; for write errors or bytes import stdout from \"@std/io/io.ms\" and call stdout().write(\"text\\n\")",
			null,
		)
	}
	if (
		name == "spawn"
		or name == "Promise"
		or name == "Future"
		or name == "Thread"
		or name == "thread"
		or name == "setTimeout"
		or name == "setInterval"
	) {
		return BindingHabit(
			f"there is no free {name}: start concurrent work with promise(() => ...) from \"@std/concurrency/promise.ms\" and call wait() on the returned Promise",
			null,
		)
	}
	if (
		name == "filesystem"
		or name == "network"
		or name == "commands"
		or name == "control"
		or name == "system"
		or name == "clock"
		or name == "wall_clock"
		or name == "entropy"
		or name == "terminal"
		or name == "files"
	) {
		return BindingHabit(
			"host handle getters were removed: import the operation itself, e.g. read_file from \"@std/os/fs.ms\", connect from \"@std/net/net.ms\", run from \"@std/os/process.ms\", now from \"@std/time.ms\"",
			null,
		)
	}

	return null
}

fn lookup_type_habit(name String) String? {
	if (
		name == "Integer"
		or name == "long"
		or name == "Long"
		or name == "i64"
		or name == "int64"
		or name == "number"
		or name == "Number"
	) {
		return "Int"
	}
	if name == "double" or name == "Double" or name == "f64" or name == "float64" {
		return "Float"
	}
	if (
		name == "str"
		or name == "Str"
		or name == "string"
		or name == "char"
		or name == "Char"
		or name == "Text"
	) {
		return "String"
	}
	if name == "boolean" or name == "Boolean" or name == "bool" { return "Bool" }
	if name == "void" or name == "None" or name == "NoneType" { return "Void" }
	if (
		name == "Vec"
		or name == "Vector"
		or name == "Array"
		or name == "ArrayList"
		or name == "array"
	) {
		return "List"
	}
	if (
		name == "Dict"
		or name == "Dictionary"
		or name == "HashMap"
		or name == "dict"
		or name == "TreeMap"
	) {
		return "Map"
	}
	if name == "HashSet" or name == "TreeSet" { return "Set" }

	return null
}

fn emit_point_resolution(
	var cx Checker,
	file,
	off UInt32,
	code,
	message String,
	has_fix Bool,
	fix_span Span,
	fix_rep String,
) Void {
	cx.hir.diags.append(
		Diagnostic(
			"resolution",
			Span(file, off, off),
			message.clone(),
			code: code.clone(),
			has_end: false,
			has_fix: has_fix,
			fix_span: fix_span.clone(),
			fix_replacement: fix_rep.clone(),
		)
	)
}

export fn report_ambiguous_case(var cx Checker, move span Span, name String) Void {
	emit_point_resolution(
		cx,
		span.file,
		span.start,
		"MS2001",
		f"ambiguous alternative case {name}; qualify it with its type, e.g. Type.{name}",
		false,
		Span(span.file, 0, 0),
		"",
	)
}

export fn report_unknown_binding(var cx Checker, move span Span, name String) Void {
	file := span.file
	off := span.start
	nlen := name.length().to_uint32() or 0
	name_sp := Span(file, off, off + nlen)
	self_lid := cx.locals.get("self")
	has_self := self_lid != null

	if name == "this" {
		if has_self {
			emit_point_resolution(
				cx,
				file,
				off,
				"MS2001",
				"unknown binding this; the receiver in a method is 'self'; write self instead of this",
				true,
				name_sp,
				"self",
			)
		} else {
			emit_point_resolution(
				cx,
				file,
				off,
				"MS2001",
				"unknown binding this; there is no 'this'; inside a method the receiver is 'self'",
				false,
				Span(0, 0, 0),
				"",
			)
		}

		return
	}

	habit := lookup_binding_habit(name)

	if habit != null {
		ed := habit.edit

		if ed != null {
			emit_point_resolution(
				cx,
				file,
				off,
				"MS2001",
				f"unknown binding {name}; {habit.text}",
				true,
				name_sp,
				ed.clone(),
			)
		} else {
			emit_point_resolution(
				cx,
				file,
				off,
				"MS2001",
				f"unknown binding {name}; {habit.text}",
				false,
				Span(0, 0, 0),
				"",
			)
		}

		return
	}

	if self_lid != null {
		sty := cx.local_types[self_lid.to_int()]

		if cx.find_field(sty, name) >= 0 {
			emit_point_resolution(
				cx,
				file,
				off,
				"MS2001",
				f"unknown binding {name}; {name} is a field of this method's receiver, so write self.{name}",
				true,
				name_sp,
				f"self.{name}",
			)
			return
		}
	}

	ensure_std_exports(cx.std_exports, cx.stdlib_root)

	std_mod := cx.std_exports.any_map.get(name)

	if std_mod != null {
		emit_point_resolution(
			cx,
			file,
			off,
			"MS2001",
			f"unknown binding {name}; add: import {name} from \"{std_mod}\"",
			true,
			Span(file, 0, 0),
			f"import {name} from \"{std_mod}\"\n",
		)
		return
	}

	var cands = cx.locals.keys().filter(k => not k.starts_with("__"))
	cands.extend(cx.scopes[cx.scope_mod].consts.keys())
	cands.extend(cx.scopes[cx.scope_mod].const_exprs.keys())
	cands.extend(cx.fn_names().filter(k => not k.contains("__")))
	cands.extend(cx.scopes[cx.scope_mod].structs.keys())
	cands.extend(cx.scopes[cx.scope_mod].enums.keys())

	near := suggest_closest(name, cands)

	if near != null {
		emit_point_resolution(
			cx,
			file,
			off,
			"MS2001",
			f"unknown binding {name}; did you mean '{near}'?",
			false,
			Span(0, 0, 0),
			"",
		)
		return
	}

	emit_point_resolution(
		cx,
		file,
		off,
		"MS2001",
		f"unknown binding {name}; declare it with '{name} := ...' before use, define 'fn {name}(...) T \{ ... \}', or import it from a module",
		false,
		Span(0, 0, 0),
		"",
	)
}

// The module name below `@std/` without its package folder and extension: `net/http.ms`
// is `http`.
fn module_stem(name String) String {
	path := if name.ends_with(".ms") {
		name.slice(0, name.length() - 3)
	} else {
		name.clone()
	}
	if path == "test/test" or path == "test/bench" { return after_last_slash(path) }

	for package in [
		"collections/", "concurrency/", "data/", "io/", "math/", "net/", "os/"
	] {
		if path.starts_with(package) {
			return path.slice(package.length(), path.length())
		}
	}
	return path
}

fn after_last_slash(text String) String {
	at := text.last_index_of("/")
	if at == null { return text.clone() }

	return text.slice(at + 1, text.length())
}

// The bundled module a missing module path most likely meant: the same file under
// another folder, else the one whose stem is closest. `written` is the path below
// `@std/`.
fn suggest_module(cx Checker, written String) String? {
	names := cx.std_exports.modules.map(sm => sm.slice(5, sm.length()).clone())
	stems := names.map(n => module_stem(n))
	closest := suggest_closest(module_stem(written), stems)
	base := after_last_slash(written)
	for n in names {
		if after_last_slash(n) == base { return n.clone() }
	}
	if closest == null { return null }

	for n in names {
		if module_stem(n) == closest { return n.clone() }
	}
	return null
}

// What follows "unknown standard module" for a path no bundled module has, when `name`
// was imported from it: the module that fits it, else the one that exports `name`.
fn unknown_module_hint(cx Checker, spec, name String) String {
	written := if spec.starts_with("@std/") {
		spec.slice(5, spec.length())
	} else {
		spec.clone()
	}
	chosen := suggest_module(cx, written)
	var fits = false
	if chosen != null {
		fits = (cx.std_exports.exported.get(f"@std/{chosen}") or Set[String]()).contains(
			name
		)
	}

	elsewhere := cx.std_exports.any_map.get(name)
	if not fits and elsewhere != null and not is_prelude_type_name(name) {
		return f"; {name} is exported by another standard module, so write: import {name} from \"{elsewhere}\""
	}
	if chosen != null { return f"; did you mean '@std/{chosen}'?" }

	return ""
}

export fn report_unknown_type(var cx Checker, move span Span, name String) Void {
	file := span.file
	off := span.start
	ensure_std_exports(cx.std_exports, cx.stdlib_root)

	std_mod := cx.std_exports.type_map.get(name)

	if std_mod != null {
		emit_point_resolution(
			cx,
			file,
			off,
			"MS2001",
			f"unknown type {name}; add: import {name} from \"{std_mod}\"",
			true,
			Span(file, 0, 0),
			f"import {name} from \"{std_mod}\"\n",
		)
		return
	}

	if name == "Callable" or name == "Function" or name == "Func" or name == "Fn" {
		emit_point_resolution(
			cx,
			file,
			off,
			"MS2001",
			f"unknown type {name}; function types are written fn(Int) Int: parameter types in parentheses, then the result type",
			false,
			Span(0, 0, 0),
			"",
		)
		return
	}

	if name == "Option" or name == "Maybe" {
		emit_point_resolution(
			cx,
			file,
			off,
			"MS2001",
			f"unknown type {name}; an optional type is written T?, e.g. Int? or (fn(Int) Int)?",
			false,
			Span(0, 0, 0),
			"",
		)
		return
	}

	thabit := lookup_type_habit(name)

	if thabit != null {
		emit_point_resolution(
			cx,
			file,
			off,
			"MS2001",
			f"unknown type {name}; did you mean '{thabit}'?",
			false,
			Span(0, 0, 0),
			"",
		)
		return
	}

	var cands = [
		"Int", "Int8", "Int16", "Int32", "Int64", "UInt8", "UInt16", "UInt32", "UInt64",
		"Float", "Float32", "Float64", "Bool", "String", "Void", "Equal", "Stringable",
		"Comparable", "Hashable", "Clonable", "Result", "Error", "List", "Map", "Set",
		"ListEntry", "MapEntry"
	]
	cands.extend(cx.scopes[cx.scope_mod].structs.keys())
	cands.extend(cx.scopes[cx.scope_mod].enums.keys())
	cands.extend(cx.type_subst.keys())

	near := suggest_closest(name, cands)

	if near != null {
		emit_point_resolution(
			cx,
			file,
			off,
			"MS2001",
			f"unknown type {name}; did you mean '{near}'?",
			false,
			Span(0, 0, 0),
			"",
		)
		return
	}

	emit_point_resolution(
		cx,
		file,
		off,
		"MS2001",
		f"unknown type {name}; declare it with 'type {name}:' / 'enum {name}:' / 'interface {name}:', declare it as a type parameter, or import it",
		false,
		Span(0, 0, 0),
		"",
	)
}

fn is_known_type_name(cx Checker, name String) Bool {
	if (
		name == "Int"
		or name == "Int8"
		or name == "Int16"
		or name == "Int32"
		or name == "Int64"
		or name == "UInt8"
		or name == "UInt16"
		or name == "UInt32"
		or name == "UInt64"
		or name == "Float"
		or name == "Float32"
		or name == "Float64"
		or name == "Bool"
		or name == "String"
		or name == "Void"
		or name == "Never"
		or name == "Promise"
		or name == "Range"
		or name == "?"
		or name == "!"
		or is_prelude_type_name(name)
	) {
		return true
	}
	if cx.type_subst.contains(
		name
	) { return true }
	if cx.struct_id(
		name
	) != null { return true }
	if cx.enum_id(
		name
	) != null { return true }
	if cx.alias_id(name) != null { return true }

	return false
}

export fn check_type_node_unknowns(var cx Checker, ast Ast, ty_node UInt32) Void {
	if ty_node == AST_NONE { return }

	tag := ast.tag(ty_node)

	if tag == NK_TYPE_FN {
		ex := ast.lhs(ty_node).to_int()
		cnt := ast.extra[ex].to_int()
		for i in 0..cnt {
			check_type_node_unknowns(cx, ast, ast.extra[ex + 1 + i])
		}
		check_type_node_unknowns(cx, ast, ast.rhs(ty_node))
		return
	}

	if tag != NK_TYPE_REF { return }

	name_id := ast.lhs(ty_node)
	ex := ast.rhs(ty_node).to_int()

	if name_id == 0 {
		if ex + 1 < ast.extra.length() and (ast.extra[ex] == 2 or ast.extra[ex] == 3) {
			check_type_node_unknowns(cx, ast, ast.extra[ex + 1])

			// `T!E` names the error type too.
			if ast.extra[ex] == 3 and ex + 2 < ast.extra.length() {
				check_type_node_unknowns(cx, ast, ast.extra[ex + 2])
			}
			return
		}

		if ast.is_union_type(ty_node) and ex + 1 < ast.extra.length() {
			check_type_node_unknowns(cx, ast, ast.extra[ex])
			check_type_node_unknowns(cx, ast, ast.extra[ex + 1])
		}

		return
	}

	name := ast.strings.get(name_id).clone()
	if not is_known_type_name(cx, name) {
		report_unknown_type(cx, ast.span(ty_node).clone(), name)
	}

	if ex + 1 < ast.extra.length() {
		argc := ast.extra[ex + 1].to_int()
		for i in 0..argc {
			check_type_node_unknowns(cx, ast, ast.extra[ex + 2 + i])
		}
	}
}

fn unmangle_name(mangled String) String {
	at := mangled.index_of("__")
	if at == null { return mangled.clone() }

	rest := mangled.slice(at + 2, mangled.length())
	mono := rest.index_of("__M")
	if mono != null { return rest.slice(0, mono) }

	return rest
}

fn show_receiver_ty(cx Checker, ty UInt32) String {
	if is_result_ty(ty) {
		ok_s := show_receiver_ty(cx, cx.result_ok(ty))
		err_ty := cx.result_err(ty)
		if err_ty == cx.hir.error_struct_ty { return f"{ok_s}!" }

		return f"Result[{ok_s}, {show_receiver_ty(cx, err_ty)}]"
	}

	if is_nullable_ty(ty) { return f"{show_receiver_ty(cx, nullable_inner(ty))}?" }

	if is_struct_ty(ty) {
		idx := struct_idx(ty)
		if idx >= 0 and idx < cx.hir.structs.length() {
			return unmangle_name(cx.hir.structs[idx].name)
		}
	}

	if is_enum_ty(ty) {
		idx := enum_idx(ty)
		if idx >= 0 and idx < cx.hir.enums.length() {
			return unmangle_name(cx.hir.enums[idx].name)
		}
	}

	return type_display(ty)
}

export fn report_unknown_member(
	var cx Checker,
	move span Span,
	recv_ty UInt32,
	member String,
) Void {
	tname := show_receiver_ty(cx, recv_ty)
	var members = List[String]()

	if is_struct_ty(recv_ty) {
		idx := struct_idx(recv_ty)

		if idx >= 0 and idx < cx.hir.structs.length() {
			st := cx.hir.structs[idx]
			members.extend(st.field_names.clone())

			prefix := f"{st.name}__"
			for fk in cx.fn_names() {
				if fk.starts_with(prefix) {
					members.append(fk.slice(prefix.length(), fk.length()))
				}
			}
		}
	} else if is_enum_ty(recv_ty) {
		idx := enum_idx(recv_ty)

		if idx >= 0 and idx < cx.hir.enums.length() {
			en := cx.hir.enums[idx]
			prefix := f"{en.name}__"
			for fk in cx.fn_names() {
				if fk.starts_with(prefix) {
					members.append(fk.slice(prefix.length(), fk.length()))
				}
			}
		}
	} else if is_int_type(recv_ty) {
		members.extend(
			[
				"abs", "clamp", "compare", "max", "min", "sign", "to_float", "to_int",
				"to_int8", "to_int16", "to_int32", "to_int64", "to_string", "to_uint8",
				"to_uint16", "to_uint32", "to_uint64"
			]
		)
	} else if recv_ty == TY_FLOAT64 or recv_ty == TY_FLOAT32 {
		members.extend(
			[
				"abs", "ceil", "clamp", "compare", "floor", "is_finite", "is_nan",
				"max", "min", "round", "sign", "to_string", "truncate_to_int"
			]
		)
	} else if recv_ty == TY_STRING {
		members.extend(
			[
				"chars", "compare", "contains", "ends_with", "find_char", "index_of",
				"is_empty", "length", "lower", "parse_int", "replace", "reverse",
				"scalar_length", "scalar_values", "slice", "split", "starts_with",
				"to_bytes", "trim", "trim_end", "trim_start", "upper", "view",
				"view_bytes"
			]
		)
	} else if recv_ty == TY_BOOL {
		members.extend(["compare", "to_string"])
	} else if recv_ty == TY_BYTES {
		members.extend(
			[
				"decode_utf8", "get", "is_empty", "length", "slice", "to_string"
			]
		)
	} else if is_list_ty(recv_ty) {
		members.extend(
			[
				"all", "any", "append", "append_all", "clone", "concat", "contains",
				"distinct", "drop", "extend", "filter", "find", "first", "get",
				"is_empty", "join", "last", "length", "map", "pop", "remove", "reverse",
				"reversed", "slice", "sort", "sorted", "take"
			]
		)
	} else if is_map_ty(recv_ty) {
		members.extend(
			[
				"add", "clear", "clone", "contains", "entries", "get", "is_empty",
				"keys", "length", "remove", "values"
			]
		)
	}

	var hint = ""

	if recv_ty == TY_VOID or members.is_empty() {
		hint = "; this type has no fields or operations"
	} else {
		near := suggest_closest(member, members)
		avail := available_members(members, member)

		if near != null {
			hint = f"; did you mean '{near}'?{avail}"
		} else {
			hint = avail
		}
	}

	emit_point_resolution(
		cx,
		span.file,
		span.start,
		"MS2001",
		f"unknown or ambiguous member {member} on {tname}{hint}",
		false,
		Span(0, 0, 0),
		"",
	)
}

fn find_word_in_range(source String, start, end Int, word String) Int {
	bytes := source.view_bytes()
	wlen := word.length()
	var i = start

	while i + wlen <= end and i + wlen <= bytes.length() {
		if source.view(i, i + wlen) == word {
			before_ok := i == 0 or not is_word_ch(bytes.get(i - 1))
			after_ok := (
				i + wlen >= bytes.length()
				or not is_word_ch(bytes.get(i + wlen))
			)
			if before_ok and after_ok { return i }
		}

		i += 1
	}

	return -1
}

fn is_word_ch(b UInt8) Bool {
	return (
		(b >= 65 and b <= 90)
		or (b >= 97 and b <= 122)
		or (b >= 48 and b <= 57)
		or b == 95
	)
}

fn find_quoted_spec_end(source String, start, limit Int, spec String) Int {
	quoted := f"\"{spec}\""
	qlen := quoted.length()
	bytes := source.view_bytes()
	var i = start

	while i + qlen <= limit and i + qlen <= bytes.length() {
		if source.view(i, i + qlen) == quoted { return i + qlen }

		i += 1
	}

	return -1
}

fn build_remove_import_fix(
	source String,
	file UInt32,
	decl_start,
	decl_end,
	name_off,
	name_len,
	total_names,
	group_names Int,
	spec String,
) Span {
	bytes := source.view_bytes()
	n := bytes.length()
	q_end := find_quoted_spec_end(source, name_off, n, spec)

	if total_names == 1 {
		var s = decl_start
		while s > 0 and (bytes.get(s - 1) == 32 or bytes.get(s - 1) == 9) { s -= 1 }

		stmt_end := if q_end >= 0 { q_end } else { decl_end }
		var e = stmt_end
		while e < n and (bytes.get(e) == 32 or bytes.get(e) == 9) { e += 1 }

		if e >= n or bytes.get(e) == 10 or bytes.get(e) == 13 {
			if e < n and bytes.get(
				e
			) == 13 { e += 1 }
			if e < n and bytes.get(e) == 10 { e += 1 }
			return Span(file, s.to_uint32() or 0, e.to_uint32() or 0)
		}

		return Span(file, s.to_uint32() or 0, stmt_end.to_uint32() or 0)
	}

	if group_names == 1 and q_end >= 0 {
		var s = name_off
		while s > 0 and (bytes.get(s - 1) == 32 or bytes.get(s - 1) == 9) { s -= 1 }

		var e = q_end
		while e < n and (bytes.get(e) == 32 or bytes.get(e) == 9) { e += 1 }
		if e < n and bytes.get(e) == 44 { e += 1 }
		while e < n and (bytes.get(e) == 32 or bytes.get(e) == 9) { e += 1 }
		if e < n and bytes.get(
			e
		) == 13 { e += 1 }
		if e < n and bytes.get(e) == 10 { e += 1 }
		return Span(file, s.to_uint32() or 0, e.to_uint32() or 0)
	}

	var e = name_off + name_len
	while e < n and (bytes.get(e) == 32 or bytes.get(e) == 9) { e += 1 }

	if e < n and bytes.get(e) == 44 {
		e += 1
		while e < n and (bytes.get(e) == 32 or bytes.get(e) == 9) { e += 1 }
		if e < n and bytes.get(e) == 10 { e += 1 }
		return Span(file, name_off.to_uint32() or 0, e.to_uint32() or 0)
	}

	var s = name_off
	while s > 0 and (bytes.get(s - 1) == 32 or bytes.get(s - 1) == 9) { s -= 1 }
	if s > 0 and bytes.get(s - 1) == 44 { s -= 1 }
	return Span(file, s.to_uint32() or 0, (name_off + name_len).to_uint32() or 0)
}

fn collect_module_exports(ast Ast) List[String] {
	var out = List[String]()

	for decl in ast.decls {
		tag := ast.tag(decl)

		if tag == NK_FN_DECL {
			ex := ast.rhs(decl).to_int()
			pcount := ast.extra[ex + 2].to_int()
			recv_idx := ex + 3 + pcount * 2 + 1
			has_recv := recv_idx < ast.extra.length() and ast.extra[recv_idx] != 0
			if not has_recv and (ast.extra[ex + 1] % 2) == 1 {
				out.append(ast.strings.get(ast.lhs(decl)).clone())
			}
		} else if tag == NK_CONST_DECL {
			ex := ast.rhs(decl).to_int()
			if (ast.extra[ex] % 2) == 1 {
				out.append(ast.strings.get(ast.lhs(decl)).clone())
			}
		} else if tag == NK_TYPE_DECL or tag == NK_ENUM_DECL or tag == NK_INTERFACE_DECL {
			ex := ast.rhs(decl).to_int()
			if (ast.extra[ex] % 2) == 1 {
				out.append(ast.strings.get(ast.lhs(decl)).clone())
			}
		} else if tag == NK_EXTERN_TYPE {
			out.append(ast.strings.get(ast.lhs(decl)).clone())
		} else if tag == NK_TYPE_ALIAS {
			for ea in ast.exported_aliases {
				if ea == decl {
					out.append(ast.strings.get(ast.lhs(decl)).clone())
					break
				}
			}
		}
	}

	return out
}

fn collect_module_private_decls(ast Ast) Map[String, Bool] {
	var out = Map[String, Bool]()

	for decl in ast.decls {
		tag := ast.tag(decl)

		if tag == NK_FN_DECL {
			ex := ast.rhs(decl).to_int()
			pcount := ast.extra[ex + 2].to_int()
			recv_idx := ex + 3 + pcount * 2 + 1
			has_recv := recv_idx < ast.extra.length() and ast.extra[recv_idx] != 0
			if not has_recv and (ast.extra[ex + 1] % 2) == 0 {
				out[ast.strings.get(ast.lhs(decl)).clone()] = true
			}
		} else if (
			tag == NK_CONST_DECL
			or tag == NK_TYPE_DECL
			or tag == NK_ENUM_DECL
			or tag == NK_INTERFACE_DECL
		) {
			ex := ast.rhs(decl).to_int()
			if (ast.extra[ex] % 2) == 0 {
				out[ast.strings.get(ast.lhs(decl)).clone()] = true
			}
		}
	}

	return out
}

fn path_stem(path String) String {
	bytes := path.view_bytes()
	var start = 0
	for i in 0..bytes.length() {
		if bytes.get(i) == 47 { start = i + 1 }
	}

	base := path.view(start, bytes.length()).clone()
	if base.ends_with(".ms") { return base.slice(0, base.length() - 3) }

	return base
}

export fn check_module_imports(var cx Checker, graph ProjectGraph, mi Int) Void {
	mod := graph.modules[mi]
	if mod.is_stdlib { return }

	for decl in mod.ast.decls {
		if mod.ast.tag(decl) != NK_IMPORT_DECL { continue }

		dsp := mod.ast.span(decl)
		decl_s := dsp.start.to_int()
		decl_e := dsp.end.to_int()
		ex := mod.ast.lhs(decl).to_int()
		if ex >= mod.ast.extra.length() { continue }

		groups := mod.ast.extra[ex].to_int()
		var cursor = ex + 1
		var total_names = 0
		var scan_c = ex + 1

		for _g0 in 0..groups {
			if scan_c + 1 >= mod.ast.extra.length() { break }

			nc0 := mod.ast.extra[scan_c + 1].to_int()
			total_names += nc0
			scan_c += 2 + nc0 * 2
		}

		var search_from = decl_s

		for _g in 0..groups {
			if cursor + 1 >= mod.ast.extra.length() { break }

			path_id := mod.ast.extra[cursor]
			nc := mod.ast.extra[cursor + 1].to_int()
			cursor += 2

			spec := if path_id != 0 {
				mod.ast.strings.get(path_id).clone()
			} else {
				""
			}
			dep := mod.spec_to_dep.get(spec)

			for _k in 0..nc {
				orig := mod.ast.strings.get(mod.ast.extra[cursor]).clone()
				alias := mod.ast.strings.get(mod.ast.extra[cursor + 1]).clone()
				cursor += 2

				found_at := find_word_in_range(mod.source, search_from, decl_e, orig)
				name_off := if found_at >= 0 { found_at } else { decl_s }
				if found_at >= 0 { search_from = found_at + orig.length() }

				name_sp := Span(
					mod.id,
					name_off.to_uint32() or 0,
					(name_off + orig.length()).to_uint32() or 0,
				)

				// MS2003: redundant prelude import (only when target module actually
				// exports orig)
				if (
					dep != null
					and orig == alias
					and (
						spec == "@std/core.ms"
						or spec == "@std/collections/collections.ms"
					)
					and is_prelude_type_name(orig)
				) {
					target_exports := collect_module_exports(
						graph.modules[dep.to_int()].ast
					)
					var exported_here = false

					for te in target_exports {
						if te == orig {
							exported_here = true
							break
						}
					}

					if exported_here {
						fix_sp := build_remove_import_fix(
							mod.source,
							mod.id,
							decl_s,
							decl_e,
							name_off,
							orig.length(),
							total_names,
							nc,
							spec,
						)
						cx.hir.diags.append(
							Diagnostic(
								"resolution",
								name_sp,
								f"redundant prelude import {orig}; remove {orig} from this import and use its prelude declaration directly",
								code: "MS2003",
								has_end: true,
								has_fix: true,
								fix_span: fix_sp,
								fix_replacement: "",
							)
						)
						continue
					}
				}

				// MS2002: unknown @std/ module
				if spec.starts_with("@std/") and dep == null {
					ensure_std_exports(cx.std_exports, cx.stdlib_root)

					if spec == "@std/concurrency/flow.ms" {
						new_spec := "@std/concurrency/resilience.ms"
						old_q := f"\"{spec}\""
						q_at := mod.source.slice(decl_s, decl_e).index_of(old_q)
						var has_qfix = false
						var qfix_sp = Span(0, 0, 0)

						if q_at != null {
							has_qfix = true
							qfix_sp = Span(
								mod.id,
								(
									decl_s
									+ q_at
								).to_uint32() or 0,
								(
									decl_s
									+ q_at
									+ old_q.length()
								).to_uint32() or 0,
							)
						}

						cx.hir.diags.append(
							Diagnostic(
								"resolution",
								name_sp,
								f"unknown standard module {spec}; it was renamed: import '{new_spec}'",
								code: "MS2002",
								has_end: true,
								has_fix: has_qfix,
								fix_span: qfix_sp,
								fix_replacement: f"\"{new_spec}\"",
							)
						)
						continue
					}

					var msg = f"unknown standard module {spec}"
					var has_with_ms = false

					if not spec.ends_with(".ms") {
						with_ms := f"{spec}.ms"

						for sm in cx.std_exports.modules {
							if sm == with_ms {
								has_with_ms = true
								break
							}
						}
					}

					if has_with_ms {
						msg = f"unknown standard module {spec}; did you mean '{spec}.ms'? Import paths end in .ms"
					} else {
						msg = f"{msg}{unknown_module_hint(cx, spec, orig)}"
					}

					cx.hir.diags.append(
						Diagnostic(
							"resolution",
							name_sp,
							msg,
							code: "MS2002",
							has_end: true,
						)
					)
					continue
				}

				// MS2002: module does not export <orig>
				if dep != null {
					target_mod := graph.modules[dep.to_int()]
					exports := collect_module_exports(target_mod.ast)
					var found_exp = false

					for e in exports {
						if e == orig {
							found_exp = true
							break
						}
					}

					if found_exp { continue }

					privs := collect_module_private_decls(target_mod.ast)
					var msg = f"module does not export {orig}"

					if not target_mod.is_stdlib and privs.contains(orig) {
						msg = f"module does not export {orig}; it is declared in {spec} but not exported, so write 'export' before its declaration"
					} else if orig == path_stem(spec) and not exports.is_empty() {
						elist := suggest_list(exports, 12)
						msg = f"module does not export {orig}; {spec} is that module, and namespace imports are unsupported, so import what it exports by name: {elist}"
					} else {
						near_exp := suggest_closest(orig, exports)

						if near_exp != null {
							msg = f"module does not export {orig}; did you mean '{near_exp}'?"
						} else {
							ensure_std_exports(cx.std_exports, cx.stdlib_root)

							elsewhere := cx.std_exports.any_map.get(orig)

							if elsewhere != null {
								msg = f"module does not export {orig}; another standard module exports it, so replace this import with: import {orig} from \"{elsewhere}\""
							} else if exports.is_empty() {
								msg = f"module does not export {orig}; {spec} exports nothing; namespace imports are unsupported, so import individual exported declarations"
							} else {
								elist := suggest_list(exports, 12)
								msg = f"module does not export {orig}; {spec} exports: {elist}; namespace imports are unsupported, so import individual exports with 'import Name, OtherName from \"{spec}\"'"
							}
						}
					}

					cx.hir.diags.append(
						Diagnostic(
							"resolution",
							name_sp,
							msg,
							code: "MS2002",
							has_end: true,
						)
					)
				}
			}
		}
	}
}

// C's wording for the member list: everything up to 40 names, otherwise the
// names sharing the written name's first letter and the total count.
fn available_members(members List[String], member String) String {
	total := members.distinct().length()
	all := f"; available: {suggest_list(members, 40)}"
	if total <= 40 {
		return all
	}

	first := member.slice(0, 1)
	same := members.filter(n => n.starts_with(first))
	if same.is_empty() { return all }

	return f"; available starting with '{first}': {suggest_list(same, same.length() + 1)}; {total} members in total"
}
