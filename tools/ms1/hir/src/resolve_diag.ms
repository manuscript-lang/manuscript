// Resolution diagnostic formatters & import validation: MS2001 (unknown
// binding/type/member, prelude reuse), MS2002 (imports), MS2003 (redundant prelude).
// Ports
// src/compiler/check/{names_hint,names_habit,resolve,import_errors,import_fix}.c.
import (
	Checker from "./check_state.ms",
	ImportItem, import_fix from "./import_fix.ms",
	import_point, unknown_module_hint from "./resolve_modules.ms",
	is_prelude_type_name from "./resolve_prelude.ms",
	ensure_std_exports from "./std_exports.ms",
	suggest_closest, suggest_list from "./suggest.ms",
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
	Module, ProjectGraph from "@syntax/graph.ms",
	Diagnostic, Span from "@syntax/span.ms",
)

type BindingHabit {
	text String
	edit String?
}

fn lookup_binding_habit(name &String) BindingHabit? {
	if name == "range" {
		return BindingHabit(
			"there is no range function: write start..end for the integers from start up to but excluding end, and count with a while loop for a step",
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
			"there is no Some: a plain value converts where a nullable is expected, so pass it directly",
			null,
		)
	}
	if name == "Ok" {
		return BindingHabit(
			"write the lowercase ok(value) for a successful Result", "ok"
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
			"to make text, interpolate: f\"{value}\", or call value.to_string()", null
		)
	}
	if (
		name == "int" or name == "parseInt" or name == "atoi" or name == "Number"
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
		name == "console" or name == "System" or name == "fmt" or name == "os"
		or name == "println" or name == "printf" or name == "puts" or name == "echo"
	) {
		return BindingHabit(
			f"there is no {name}: use print(value), which writes any value and a newline; for write errors or bytes import stdout from \"@std/io/io.ms\" and call stdout().write(\"text\\n\")",
			null,
		)
	}
	if (
		name == "spawn" or name == "Promise" or name == "Future" or name == "Thread"
		or name == "thread" or name == "setTimeout" or name == "setInterval"
	) {
		return BindingHabit(
			f"there is no free {name}: start concurrent work with promise(() => ...) from \"@std/concurrency/promise.ms\" and call wait() on the returned Promise",
			null,
		)
	}
	if (
		name == "filesystem" or name == "network" or name == "commands"
		or name == "control" or name == "system" or name == "clock"
		or name == "wall_clock" or name == "entropy" or name == "terminal"
		or name == "files"
	) {
		return BindingHabit(
			"host handle getters were removed: import the operation itself, e.g. read_file from \"@std/os/fs.ms\", connect from \"@std/net/net.ms\", run from \"@std/os/process.ms\", now from \"@std/time.ms\"",
			null,
		)
	}

	return null
}

fn lookup_type_habit(name &String) String? {
	if (
		name == "Integer" or name == "long" or name == "Long" or name == "i64"
		or name == "int64" or name == "number" or name == "Number"
	) {
		return "Int"
	}
	if name == "double" or name == "Double" or name == "f64" or name == "float64" {
		return "Float"
	}
	if (
		name == "str" or name == "Str" or name == "string" or name == "char"
		or name == "Char" or name == "Text"
	) {
		return "String"
	}
	if name == "boolean" or name == "Boolean" or name == "bool" { return "Bool" }
	if name == "void" or name == "None" or name == "NoneType" { return "Void" }
	if (
		name == "Vec" or name == "Vector" or name == "Array" or name == "ArrayList"
		or name == "array"
	) {
		return "List"
	}
	if (
		name == "Dict" or name == "Dictionary" or name == "HashMap" or name == "dict"
		or name == "TreeMap"
	) {
		return "Map"
	}
	if name == "HashSet" or name == "TreeSet" { return "Set" }

	return null
}

export fn emit_point_resolution(
	var cx &Checker, file, off UInt32, code, message &String, has_fix Bool,
	fix_span &Span, fix_rep &String
) Void {
	cx.hir.diags.append(Diagnostic(
		"resolution", Span(file, off, off), message.clone(), code: code.clone(),
		has_end: false, has_fix: has_fix, fix_span: fix_span.clone(),
		fix_replacement: fix_rep.clone()
	))
}

export fn report_ambiguous_case(var cx &Checker, span Span, name &String) Void {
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

export fn report_unknown_binding(var cx &Checker, span Span, name &String) Void {
	file := span.file
	off := span.start
	nlen := name.length().to_uint32() or 0
	name_sp := Span(file, off, off + nlen)
	self_lid := cx.locals.get("self")
	has_self := self_lid != null

	// `self` is a known name everywhere; outside a method it has no type, and what
	// uses it is reported where it is used.
	if name == "self" { return }

	if name == "fixture" {
		emit_point_resolution(
			cx,
			file,
			off,
			"MS2001",
			"fixture is available only in tests with a local make_fixture factory; declare fn make_fixture() returning a concrete TestHooks implementer in this file",
			false,
			Span(0, 0, 0),
			"",
		)
		return
	}

	if name == "pass" {
		emit_point_resolution(
			cx,
			file,
			off,
			"MS2001",
			"unknown binding pass; 'pass' is not a keyword, so write 'void' for an empty block or match arm",
			false,
			Span(0, 0, 0),
			"",
		)
		return
	}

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
				cx, file, off, "MS2001", f"unknown binding {name}; {habit.text}", true,
				name_sp, ed.clone()
			)
		} else {
			emit_point_resolution(
				cx, file, off, "MS2001", f"unknown binding {name}; {habit.text}", false,
				Span(0, 0, 0), ""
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

	ensure_std_exports(cx.std_exports)

	std_mod := cx.std_exports.any_map.get(name)

	if std_mod != null {
		emit_point_resolution(
			cx, file, off, "MS2001",
			f"unknown binding {name}; add: import {name} from \"{std_mod}\"", true,
			Span(file, 0, 0), f"import {name} from \"{std_mod}\"\n"
		)
		return
	}

	var cands = cx.locals.keys().filter(k => not k.starts_with("__"))
	cands.extend(cx.scopes[cx.scope_mod].consts.keys())
	cands.extend(cx.scopes[cx.scope_mod].const_exprs.keys())
	cands.extend(cx.fn_names().filter(k => not k.contains("__")))
	cands.extend(["print", "ok_or"])

	near := suggest_closest(name, cands)

	if near != null {
		emit_point_resolution(
			cx, file, off, "MS2001", f"unknown binding {name}; did you mean '{near}'?",
			false, Span(0, 0, 0), ""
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

export fn report_unknown_type(var cx &Checker, span Span, name &String) Void {
	file := span.file
	off := span.start
	ensure_std_exports(cx.std_exports)

	std_mod := cx.std_exports.type_map.get(name)

	if std_mod != null {
		source := if file.to_int() < cx.sources.length().to_int_wrapping() {
			cx.sources[file.to_int()].clone()
		} else {
			""
		}
		at_import := import_point(source).to_uint32() or 0
		emit_point_resolution(
			cx, file, off, "MS2001",
			f"unknown type {name}; add: import {name} from \"{std_mod}\"", true,
			Span(file, at_import, at_import), f"import {name} from \"{std_mod}\"\n"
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
			cx, file, off, "MS2001", f"unknown type {name}; did you mean '{thabit}'?",
			false, Span(0, 0, 0), ""
		)
		return
	}

	var cands = [
		"Int", "Int8", "Int16", "Int32", "Int64", "UInt8", "UInt16", "UInt32", "UInt64", "UInt",
		"Float", "Float32", "Float64", "Bool", "String", "Void", "Equal", "Stringable",
		"Comparable", "Hashable", "Clonable", "Result", "Error", "List", "Map", "Set",
		"ListEntry", "MapEntry"
	]
	cands.extend(cx.scopes[cx.scope_mod].structs.keys())
	cands.extend(cx.scopes[cx.scope_mod].enums.keys())
	cands.extend(cx.scopes[cx.scope_mod].aliases.keys())
	cands.extend(cx.type_subst.keys())

	near := suggest_closest(name, cands)

	if near != null {
		emit_point_resolution(
			cx, file, off, "MS2001", f"unknown type {name}; did you mean '{near}'?",
			false, Span(0, 0, 0), ""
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

fn is_known_type_name(cx &Checker, name &String) Bool {
	if (
		name == "Int" or name == "Int8" or name == "Int16" or name == "Int32"
		or name == "Int64" or name == "UInt8" or name == "UInt16" or name == "UInt32"
		or name == "UInt64" or name == "UInt" or name == "Float" or name == "Float32" or name == "Float64"
		or name == "Bool" or name == "String" or name == "Void" or name == "Never"
		or name == "Promise" or name == "Range" or name == "?" or name == "!"
		or is_prelude_type_name(name)
	) {
		return true
	}
	if cx.type_subst.contains(name) { return true }
	if cx.struct_id(name) != null { return true }
	if cx.enum_id(name) != null { return true }
	if cx.alias_id(name) != null { return true }

	return false
}

export fn check_type_node_unknowns(var cx &Checker, ast &Ast, ty_node UInt32) Void {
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
		if (
			ex + 1 < ast.extra.length().to_int_wrapping()
			and (ast.extra[ex] == 2 or ast.extra[ex] == 3)
		) {
			check_type_node_unknowns(cx, ast, ast.extra[ex + 1])

			// `T!E` names the error type too.
			if ast.extra[ex] == 3 and ex + 2 < ast.extra.length().to_int_wrapping() {
				check_type_node_unknowns(cx, ast, ast.extra[ex + 2])
			}
			return
		}

		if ast.is_union_type(
			ty_node
		) and ex + 1 < ast.extra.length().to_int_wrapping() {
			check_type_node_unknowns(cx, ast, ast.extra[ex])
			check_type_node_unknowns(cx, ast, ast.extra[ex + 1])
		}

		return
	}

	name := ast.strings.get(name_id).clone()
	if not is_known_type_name(cx, name) {
		report_unknown_type(cx, ast.span(ty_node).clone(), name)
	}

	if ex + 1 < ast.extra.length().to_int_wrapping() {
		argc := ast.extra[ex + 1].to_int()
		for i in 0..argc {
			check_type_node_unknowns(cx, ast, ast.extra[ex + 2 + i])
		}
	}
}

// Point span of the `idx`-th comma-separated type parameter in `[...]` after
// `after_end`.
export fn type_param_span_at(source &String, after_end, file UInt32, idx Int) Span {
	bytes := source.view_bytes()
	n := bytes.length()
	var i = after_end.to_int()
	if i < 0 { i = 0 }
	while i < n.to_int_wrapping() and bytes.get(i.to_uint64_wrapping()) != 91 {
		i += 1
	}
	if i >= n.to_int_wrapping() { return Span(file, after_end, after_end) }

	i += 1

	var depth = 0
	var cur = 0

	while i < n.to_int_wrapping() {
		if depth == 0 and cur == idx {
			while i < n.to_int_wrapping() {
				b := bytes.get(i.to_uint64_wrapping()).to_int()
				if b != 32 and b != 9 and b != 10 and b != 13 { break }

				i += 1
			}

			pos := i.to_uint32() or after_end
			return Span(file, pos, pos)
		}

		b := bytes.get(i.to_uint64_wrapping()).to_int()

		if b == 91 or b == 40 or b == 123 {
			depth += 1
		} else if b == 93 or b == 41 or b == 125 {
			if depth == 0 { break }

			depth -= 1
		} else if b == 44 and depth == 0 {
			cur += 1
		}

		i += 1
	}

	return Span(file, after_end, after_end)
}

// Reports any non-defaulted type parameter that follows a defaulted one.
export fn check_default_type_param_order(
	var cx &Checker, source &String, ast &Ast, decl UInt32, skip Int
) Void {
	infos := ast.type_param_info_after(decl, skip)
	if infos.is_empty() { return }

	var seen_default = false
	after_end := ast.name_span(decl).end
	file := ast.span(decl).file

	for idx in 0..infos.length().to_int_wrapping() {
		info := infos[idx]

		if info.default != AST_NONE {
			seen_default = true
		} else if seen_default {
			cx.report(
				type_param_span_at(source, after_end, file, idx),
				"MS3000",
				f"type parameter {info.name} needs a default because an earlier parameter has one; give {info.name} a default or move it before the defaulted parameters",
			)
		}
	}
}

// Reports any type set (union type alias) used in a value-type position.
export fn check_type_node_value_types(var cx &Checker, ast &Ast, ty_node UInt32) Void {
	if ty_node == AST_NONE { return }

	tag := ast.tag(ty_node)

	if tag == NK_TYPE_FN {
		ex := ast.lhs(ty_node).to_int()
		cnt := ast.extra[ex].to_int()
		for i in 0..cnt {
			check_type_node_value_types(cx, ast, ast.extra[ex + 1 + i])
		}
		check_type_node_value_types(cx, ast, ast.rhs(ty_node))
		return
	}

	if tag != NK_TYPE_REF { return }

	name_id := ast.lhs(ty_node)
	ex := ast.rhs(ty_node).to_int()

	if name_id == 0 {
		if (
			ex + 1 < ast.extra.length().to_int_wrapping()
			and (ast.extra[ex] == 2 or ast.extra[ex] == 3)
		) {
			check_type_node_value_types(cx, ast, ast.extra[ex + 1])
			if ast.extra[ex] == 3 and ex + 2 < ast.extra.length().to_int_wrapping() {
				check_type_node_value_types(cx, ast, ast.extra[ex + 2])
			}
		}

		return
	}

	name := ast.strings.get(name_id).clone()
	aid := cx.alias_id(name)

	if aid != null and not cx.type_subst.contains(name) {
		alias := cx.aliases[aid.to_int()]

		if alias.mod_id >= 0 and alias.mod_id < cx.mod_asts.length().to_int_wrapping() {
			alias_ast := cx.mod_asts[alias.mod_id]
			target := alias_ast.rhs(alias.decl)

			if alias_ast.is_union_type(target) {
				sp := ast.span(ty_node)
				cx.report(
					Span(sp.file, sp.start, sp.start),
					"MS3000",
					f"{name} is a type set, which constrains a type parameter and has no values; write fn f[T {name}](...) or use one of its members",
				)
				return
			}
		}
	}

	if ex + 1 < ast.extra.length().to_int_wrapping() {
		argc := ast.extra[ex + 1].to_int()
		for i in 0..argc {
			check_type_node_value_types(cx, ast, ast.extra[ex + 2 + i])
		}
	}
}

fn unmangle_name(mangled &String) String {
	at := mangled.index_of("__")
	if at == null { return mangled.clone() }

	rest := mangled.slice(at + 2, mangled.length())
	mono := rest.index_of("__M")
	if mono != null { return rest.slice(0, mono) }

	return rest
}

fn find_word_in_range(source &String, start, end Int, word &String) Int {
	bytes := source.view_bytes()
	wlen := word.length()
	var i = start

	while (
		i + wlen.to_int_wrapping() <= end
		and i + wlen.to_int_wrapping() <= bytes.length().to_int_wrapping()
	) {
		if (
			source.view(
				i.to_uint64_wrapping(),
				(i + wlen.to_int_wrapping()).to_uint64_wrapping()
			) == word
		) {
			before_ok := (
				i == 0 or not is_word_ch(bytes.get((i - 1).to_uint64_wrapping()))
			)
			after_ok := (
				i + wlen.to_int_wrapping() >= bytes.length().to_int_wrapping()
				or not is_word_ch(
					bytes.get(
						(
							i + wlen.to_int_wrapping()
						).to_uint64_wrapping()
					)
				)
			)
			if before_ok and after_ok { return i }
		}

		i += 1
	}

	return -1
}

fn is_word_ch(b UInt8) Bool {
	return (
		(b >= 65 and b <= 90) or (b >= 97 and b <= 122) or (b >= 48 and b <= 57)
		or b == 95
	)
}

fn collect_module_exports(ast &Ast) List[String] {
	var out = List[String]()

	for decl in ast.decls {
		tag := ast.tag(decl)

		if tag == NK_FN_DECL {
			ex := ast.rhs(decl).to_int()
			pcount := ast.extra[ex + 2].to_int()
			recv_idx := ex + 3 + pcount * 2 + 1
			has_recv := (
				recv_idx < ast.extra.length().to_int_wrapping()
				and ast.extra[recv_idx] != 0
			)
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

fn collect_module_private_decls(ast &Ast) Map[String, Bool] {
	var out = Map[String, Bool]()

	for decl in ast.decls {
		tag := ast.tag(decl)

		if tag == NK_FN_DECL {
			ex := ast.rhs(decl).to_int()
			pcount := ast.extra[ex + 2].to_int()
			recv_idx := ex + 3 + pcount * 2 + 1
			has_recv := (
				recv_idx < ast.extra.length().to_int_wrapping()
				and ast.extra[recv_idx] != 0
			)
			if not has_recv and (ast.extra[ex + 1] % 2) == 0 {
				out[ast.strings.get(ast.lhs(decl)).clone()] = true
			}
		} else if (
			tag == NK_CONST_DECL or tag == NK_TYPE_DECL or tag == NK_ENUM_DECL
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

fn path_stem(path &String) String {
	bytes := path.view_bytes()
	var start = 0
	for i in 0..bytes.length().to_int_wrapping() {
		if bytes.get(i.to_uint64_wrapping()) == 47 { start = (i + 1) }
	}

	base := path.view(start.to_uint64_wrapping(), bytes.length()).clone()
	if base.ends_with(".ms") { return base.slice(0, base.length() - 3) }

	return base
}

export fn check_module_imports(var cx &Checker, graph &ProjectGraph, mi Int) Void {
	mod := graph.modules[mi]
	if mod.is_stdlib { return }

	var seen_imports = Map[String, Bool]()

	for decl in mod.ast.decls {
		if mod.ast.tag(decl) != NK_IMPORT_DECL { continue }

		dsp := mod.ast.span(decl)
		decl_s := dsp.start.to_int()
		decl_e := dsp.end.to_int()
		ex := mod.ast.lhs(decl).to_int()
		if ex >= mod.ast.extra.length().to_int_wrapping() { continue }

		groups := mod.ast.extra[ex].to_int()
		var cursor = ex + 1
		var search_from = decl_s
		var clause_off = decl_s

		for _g in 0..groups {
			if cursor + 1 >= mod.ast.extra.length().to_int_wrapping() { break }

			path_id := mod.ast.extra[cursor]
			nc := mod.ast.extra[cursor + 1].to_int()
			cursor += 2

			spec := if path_id != 0 {
				mod.ast.strings.get(path_id).clone()
			} else {
				""
			}
			dep := mod.spec_to_dep.get(spec)

			for k in 0..nc {
				orig := mod.ast.strings.get(mod.ast.extra[cursor]).clone()
				alias := mod.ast.strings.get(mod.ast.extra[cursor + 1]).clone()
				cursor += 2

				found_at := find_word_in_range(mod.source, search_from, decl_e, orig)
				name_off := if found_at >= 0 { found_at } else { decl_s }
				if found_at >= 0 {
					search_from = found_at + orig.length().to_int_wrapping()
				}
				if k == 0 { clause_off = name_off }

				var local_off = name_off

				if alias != orig {
					alias_at := find_word_in_range(
						mod.source, search_from, decl_e, alias
					)

					if alias_at >= 0 {
						local_off = alias_at
						search_from = alias_at + alias.length().to_int_wrapping()
					}
				}

				name_sp := Span(
					mod.id, name_off.to_uint32() or 0,
					(name_off + orig.length().to_int_wrapping()).to_uint32() or 0
				)

				// MS2002/MS2001: second import binding the same local name in this
				// module
				if seen_imports.contains(alias) {
					earlier_non_prelude := seen_imports.get(alias) or false
					local_sp := Span(
						mod.id, local_off.to_uint32() or 0, local_off.to_uint32() or 0
					)

					if earlier_non_prelude {
						cx.hir.diags.append(Diagnostic(
							"resolution",
							local_sp,
							f"import {alias} collides with another {alias} in this module; rename one with 'import {orig} as other_name from ...'",
							code: "MS2002",
						))
					} else {
						cx.hir.diags.append(Diagnostic(
							"resolution",
							local_sp,
							f"duplicate or intrinsic name {alias}; this name is already declared, imported, or built in, so rename one of them",
							code: "MS2001",
						))
					}
				}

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
						fix := import_fix(
							mod.source,
							ImportItem(mod.id, clause_off, name_off, alias != orig, nc)
						)
						cx.hir.diags.append(Diagnostic(
							"resolution",
							name_sp,
							f"redundant prelude import {orig}; remove {orig} from this import and use its prelude declaration directly",
							code: "MS2003",
							has_end: true,
							has_fix: fix.found,
							fix_span: fix.span.clone(),
							fix_replacement: fix.text.clone(),
						))
						seen_imports[alias.clone()] = false
						continue
					}
				}

				// MS2002: unknown @std/ module
				if spec.starts_with("@std/") and dep == null {
					ensure_std_exports(cx.std_exports)

					if spec == "@std/concurrency/flow.ms" {
						new_spec := "@std/concurrency/resilience.ms"
						old_q := f"\"{spec}\""
						q_at := mod.source.slice(
							decl_s.to_uint64_wrapping(), decl_e.to_uint64_wrapping()
						).index_of(old_q)
						var has_qfix = false
						var qfix_sp = Span(0, 0, 0)

						if q_at != null {
							has_qfix = true
							qfix_sp = Span(
								mod.id,
								(
									decl_s + q_at.to_int_wrapping()
								).to_uint32() or 0,
								(
									decl_s + q_at.to_int_wrapping()
									+ old_q.length().to_int_wrapping()
								).to_uint32() or 0,
							)
						}

						cx.hir.diags.append(Diagnostic(
							"resolution",
							name_sp,
							f"unknown standard module {spec}; it was renamed: import '{new_spec}'",
							code: "MS2002",
							has_end: true,
							has_fix: has_qfix,
							fix_span: qfix_sp,
							fix_replacement: f"\"{new_spec}\"",
						))
						seen_imports[alias.clone()] = false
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

					cx.hir.diags.append(Diagnostic(
						"resolution", name_sp, msg, code: "MS2002", has_end: true
					))
					seen_imports[alias.clone()] = false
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

					if found_exp {
						is_prelude_sym := (
							(
								spec == "@std/core.ms"
								or spec == "@std/collections/collections.ms"
							)
							and is_prelude_type_name(orig)
						)
						seen_imports[alias.clone()] = not is_prelude_sym
						continue
					}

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
							ensure_std_exports(cx.std_exports)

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

					cx.hir.diags.append(Diagnostic(
						"resolution", name_sp, msg, code: "MS2002", has_end: true
					))
				}

				seen_imports[alias.clone()] = false
			}
		}
	}

	check_module_public_exports(cx, mod)
}

fn check_private_type_name(
	var cx &Checker, ast &Ast, name &String, decl_pos &Span, private_types &Set[String],
	private_aliases &Map[String, UInt32], tparams &Set[String], var reported,
	visited_aliases &Set[String]
) Void {
	if tparams.contains(name) { return }

	if private_types.contains(name) {
		if not reported.contains(name) {
			reported.add(name.clone())
			cx.hir.diags.append(Diagnostic(
				"type",
				decl_pos.clone(),
				f"public signature exposes private type {name}; add 'export' to its declaration or keep the function private",
				code: "MS3000",
			))
		}

		return
	}

	alias_rhs := private_aliases.get(name)

	if alias_rhs != null and not visited_aliases.contains(name) {
		visited_aliases.add(name.clone())
		walk_public_type(
			cx, ast, alias_rhs, decl_pos, private_types, private_aliases, Set[String](),
			reported, visited_aliases
		)
	}
}

fn walk_public_type(
	var cx &Checker, ast &Ast, ty_node UInt32, decl_pos &Span,
	private_types &Set[String], private_aliases &Map[String, UInt32],
	tparams &Set[String], var reported, visited_aliases &Set[String]
) Void {
	if ty_node == AST_NONE { return }

	tag := ast.tag(ty_node)

	if tag == NK_TYPE_FN {
		ex := ast.lhs(ty_node).to_int()
		cnt := ast.extra[ex].to_int()
		for i in 0..cnt {
			walk_public_type(
				cx, ast, ast.extra[ex + 1 + i], decl_pos, private_types,
				private_aliases, tparams, reported, visited_aliases
			)
		}
		walk_public_type(
			cx, ast, ast.rhs(ty_node), decl_pos, private_types, private_aliases,
			tparams, reported, visited_aliases
		)
		return
	}

	if tag != NK_TYPE_REF { return }

	name_id := ast.lhs(ty_node)
	ex := ast.rhs(ty_node).to_int()

	if name_id == 0 {
		if (
			ex + 1 < ast.extra.length().to_int_wrapping()
			and (ast.extra[ex] == 2 or ast.extra[ex] == 3)
		) {
			walk_public_type(
				cx, ast, ast.extra[ex + 1], decl_pos, private_types, private_aliases,
				tparams, reported, visited_aliases
			)
			if ast.extra[ex] == 3 and ex + 2 < ast.extra.length().to_int_wrapping() {
				walk_public_type(
					cx, ast, ast.extra[ex + 2], decl_pos, private_types,
					private_aliases, tparams, reported, visited_aliases
				)
			}
			return
		}

		if ast.is_union_type(
			ty_node
		) and ex + 1 < ast.extra.length().to_int_wrapping() {
			walk_public_type(
				cx, ast, ast.extra[ex], decl_pos, private_types, private_aliases,
				tparams, reported, visited_aliases
			)
			walk_public_type(
				cx, ast, ast.extra[ex + 1], decl_pos, private_types, private_aliases,
				tparams, reported, visited_aliases
			)
		}

		return
	}

	name := ast.strings.get(name_id).clone()
	check_private_type_name(
		cx, ast, name, decl_pos, private_types, private_aliases, tparams, reported,
		visited_aliases
	)

	if ex + 1 < ast.extra.length().to_int_wrapping() {
		argc := ast.extra[ex + 1].to_int()
		for i in 0..argc {
			walk_public_type(
				cx, ast, ast.extra[ex + 2 + i], decl_pos, private_types,
				private_aliases, tparams, reported, visited_aliases
			)
		}
	}
}

fn check_public_fn_sig(
	var cx &Checker, ast &Ast, fn_decl UInt32, decl_pos &Span,
	private_types &Set[String], private_aliases &Map[String, UInt32],
	parent_tparams &Set[String]
) Void {
	ex := ast.rhs(fn_decl).to_int()
	pcount := ast.extra[ex + 2].to_int()
	recv_idx := ex + 3 + pcount * 2 + 1
	ret_node_idx := recv_idx + 1
	ptype_base := ret_node_idx + 1
	var tparams = parent_tparams.clone()
	for tp in ast.type_params(fn_decl) {
		tparams.add(tp)
	}

	var reported = Set[String]()
	var visited_aliases = Set[String]()

	if recv_idx < ast.extra.length().to_int_wrapping() and ast.extra[recv_idx] != 0 {
		recv_name := ast.strings.get(ast.extra[recv_idx]).clone()
		check_private_type_name(
			cx, ast, recv_name, decl_pos, private_types, private_aliases, tparams,
			reported, visited_aliases
		)
	}

	for i in 0..pcount {
		if ptype_base + i < ast.extra.length().to_int_wrapping() {
			walk_public_type(
				cx, ast, ast.extra[ptype_base + i], decl_pos, private_types,
				private_aliases, tparams, reported, visited_aliases
			)
		}
	}
	if ret_node_idx < ast.extra.length().to_int_wrapping() {
		walk_public_type(
			cx, ast, ast.extra[ret_node_idx], decl_pos, private_types, private_aliases,
			tparams, reported, visited_aliases
		)
	}
}

fn check_public_site(
	var cx &Checker, ast &Ast, ty_node UInt32, decl_pos &Span,
	private_types &Set[String], private_aliases &Map[String, UInt32],
	tparams &Set[String]
) Void {
	var reported = Set[String]()
	var visited_aliases = Set[String]()
	walk_public_type(
		cx, ast, ty_node, decl_pos, private_types, private_aliases, tparams, reported,
		visited_aliases
	)
}

// A public declaration's signature must not name a private type of its own module.
// Ports src/compiler/check/exports.c.
fn check_module_public_exports(var cx &Checker, mod &Module) Void {
	ast := mod.ast
	var exported_aliases = Set[UInt32]()
	for ea in ast.exported_aliases {
		exported_aliases.add(ea)
	}

	var private_types = Set[String]()
	var private_aliases = Map[String, UInt32]()

	for decl in ast.decls {
		tag := ast.tag(decl)

		if tag == NK_TYPE_DECL or tag == NK_ENUM_DECL or tag == NK_INTERFACE_DECL {
			ex := ast.rhs(decl).to_int()
			if (ast.extra[ex] % 2) == 0 {
				private_types.add(ast.strings.get(ast.lhs(decl)).clone())
			}
		} else if tag == NK_EXTERN_TYPE {
			if (ast.rhs(decl) % 2) == 0 {
				private_types.add(ast.strings.get(ast.lhs(decl)).clone())
			}
		} else if tag == NK_TYPE_ALIAS and not exported_aliases.contains(decl) {
			private_aliases[ast.strings.get(ast.lhs(decl)).clone()] = ast.rhs(decl)
		}
	}

	if private_types.is_empty() and private_aliases.is_empty() { return }

	for decl in ast.decls {
		tag := ast.tag(decl)
		dsp := ast.span(decl)
		decl_pos := Span(mod.id, dsp.start, dsp.start)
		var tparams = Set[String]()
		for tp in ast.type_params(decl) {
			tparams.add(tp)
		}

		if tag == NK_FN_DECL {
			ex := ast.rhs(decl).to_int()
			if (ast.extra[ex + 1] % 2) == 1 {
				check_public_fn_sig(
					cx, ast, decl, decl_pos, private_types, private_aliases,
					Set[String]()
				)
			}
		} else if tag == NK_TYPE_ALIAS {
			if exported_aliases.contains(decl) {
				check_public_site(
					cx, ast, ast.rhs(decl), decl_pos, private_types, private_aliases,
					tparams
				)
			}
		} else if tag == NK_CONST_DECL {
			ex := ast.rhs(decl).to_int()
			if (
				(ast.extra[ex] % 2) == 1
				and ex + 1 < ast.extra.length().to_int_wrapping()
			) {
				check_public_site(
					cx, ast, ast.extra[ex + 1], decl_pos, private_types,
					private_aliases, tparams
				)
			}
		} else if tag == NK_TYPE_DECL {
			ex := ast.rhs(decl).to_int()

			if (ast.extra[ex] % 2) == 1 {
				fcount := ast.extra[ex + 1].to_int()

				for i in 0..fcount {
					ft_idx := ex + 2 + i * 3 + 1
					if ft_idx < ast.extra.length().to_int_wrapping() {
						check_public_site(
							cx, ast, ast.extra[ft_idx], decl_pos, private_types,
							private_aliases, tparams
						)
					}
				}
			}
		} else if tag == NK_ENUM_DECL {
			ex := ast.rhs(decl).to_int()

			if (ast.extra[ex] % 2) == 1 {
				ccount := ast.extra[ex + 1].to_int()
				var cursor = ex + 2

				for _c in 0..ccount {
					if cursor + 1 >= ast.extra.length().to_int_wrapping() { break }

					fc := ast.extra[cursor + 1].to_int()
					cursor += 2

					for _f in 0..fc {
						if cursor + 1 >= ast.extra.length().to_int_wrapping() { break }

						check_public_site(
							cx, ast, ast.extra[cursor + 1], decl_pos, private_types,
							private_aliases, tparams
						)
						cursor += 2
					}
				}
			}
		} else if tag == NK_INTERFACE_DECL {
			ex := ast.rhs(decl).to_int()

			if (ast.extra[ex] % 2) == 1 {
				mcount := ast.extra[ex + 1].to_int()
				for i in 0..mcount {
					if ex + 2 + i < ast.extra.length().to_int_wrapping() {
						check_public_fn_sig(
							cx, ast, ast.extra[ex + 2 + i], decl_pos, private_types,
							private_aliases, tparams
						)
					}
				}
			}
		}
	}
}
