import (
	Bytes from "@std/bytes.ms",
	expect_equal, expect_true from "@std/test/test.ms",

	AST_NONE,
	NK_ENUM_DECL,
	NK_FN_DECL,
	NK_IMPORT_DECL,
	NK_INTERFACE_DECL,
	NK_TYPE_DECL,
	NK_TYPE_FN,
	NK_TYPE_REF from "./ast.ms",
	LineCol,
	build_line_table,
	classify_diag,
	classify_subcode,
	explain_diag_code,
	normalize_diag_phase,
	render_snippet from "./diag.ms",
	lossy_utf8 from "./lex_helpers.ms",
	parse from "./parser.ms",
	DiagNote, Diagnostic, Span from "./span.ms",
)

test "parses arrow function and block function with control flow" {
	src := """
		fn add(a Int, b Int) Int => a + b

		fn main() Int {
			var acc = 0
			var i = 0
			while i < 5 {
				acc += add(i, 1)
				i += 1
			}
			return acc
		}
	"""
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 0)?
	expect_equal(ast.decls.length(), 2)?
	expect_true(ast.tag(ast.decls[0]) == NK_FN_DECL)?
	expect_true(ast.tag(ast.decls[1]) == NK_FN_DECL)?
}

test "parses full Manuscript declarations and expressions" {
	src := """
		import (
			a,
			b as c,
		) from "@std/core.ms"

		export type Box[T = Int] {
			value T
			label String = "default"
		}

		export enum Shape {
			Circle(r Float)
			Empty
		}

		export interface Named {
			fn name() String
		}

		export fn move(x Int, f (fn(Int) Bool)? = null) Int {
			box := Box(value: x)
			var out = box.value
			match Shape.Empty {
				Circle(_) => out += 1
				Empty => void
			}
			_cb := (var s) => s
			_fn := fn(v Int) => return v + 1
			return out
		}
	"""
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 0)?
	expect_equal(ast.decls.length(), 5)?
	expect_true(ast.tag(ast.decls[0]) == NK_IMPORT_DECL)?
	expect_true(ast.tag(ast.decls[1]) == NK_TYPE_DECL)?
	expect_true(ast.tag(ast.decls[2]) == NK_ENUM_DECL)?
	expect_true(ast.tag(ast.decls[3]) == NK_INTERFACE_DECL)?
	expect_true(ast.tag(ast.decls[4]) == NK_FN_DECL)?
}

test "parses decimals, compound bounds, and extern structs" {
	src := """
		extern type Opaque {
			id Int
			...
		}

		fn var hold Box[T Hashable & Clonable].update(var hold cursor Int) Void {
			var (
				price = 12.50d
				pos = +1
			)
			_g := fn(v) Void { return }
			_h := mapped[Key(0, "lookup")]
			_m := map_from_entries[Int, Int]
			void price
			void pos
		}
	"""
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 0)?
	expect_equal(ast.decls.length(), 2)?
}

test "destructuring patterns are rejected where a binding, a loop or a closure takes one" {
	forms := [
		"fn f(xs List[Int]) Void {\n\t[a, b] := xs\n\tvoid a\n}\n",
		"fn f(p Pair) Void {\n\t{x, y} := p\n\tvoid x\n}\n",
		"fn f(xs List[Int]) Void {\n\tvar [a, b] = xs\n\tvoid a\n}\n",
		"fn f(xs List[List[Int]]) Void {\n\tfor [a, b] in xs {\n\t\tvoid a\n\t}\n}\n",
		"fn f() Void {\n\t_g := ([p, q]) => void p\n}\n"
	]

	for form in forms {
		ast := parse(0, form)
		expect_equal(ast.diags.length(), 1)?
		expect_true(ast.diags[0].message.starts_with("there is no destructuring"))?
	}
}

test "Diagnostic defaults code and notes and accepts explicit values" {
	d_default := Diagnostic("parse", Span(0, 1, 2), "unexpected token")
	expect_equal(d_default.phase, "parse")?
	expect_equal(d_default.code, "")?
	expect_equal(d_default.notes.length(), 0)?

	note := DiagNote(Span(0, 0, 1), "opened here")
	d_full := Diagnostic(
		phase: "type", span: Span(1, 10, 15), message: "type mismatch", code: "MS3001",
		notes: [note]
	)
	expect_equal(d_full.phase, "type")?
	expect_equal(d_full.code, "MS3001")?
	expect_equal(d_full.notes.length(), 1)?
	expect_equal(d_full.notes[0].message, "opened here")?

	diags := [d_default, d_full]
	cloned := diags.clone()
	expect_equal(cloned.length(), 2)?
	expect_equal(cloned[1].code, "MS3001")?
	expect_equal(cloned[1].notes.length(), 1)?
}

test "classify_diag covers all 22 families, stripping, and ownership normalization" {
	expect_equal(normalize_diag_phase("ownership"), "type")?
	expect_equal(normalize_diag_phase("parse"), "parse")?
	expect_equal(classify_diag("unknown", "anything"), "MS0000")?
	expect_equal(classify_diag("parse", "expected `{`"), "MS1000")?
	expect_equal(
		classify_diag("parse", "string-literal match patterns are not supported"),
		"MS1000"
	)?
	expect_equal(classify_diag("parse", "invalid escape in string"), "MS1001")?
	expect_equal(classify_diag("parse", "unterminated string literal"), "MS1001")?
	expect_equal(classify_diag("parse", "invalid UTF-8 byte"), "MS1001")?
	expect_equal(classify_diag("parse", "bad unicode scalar"), "MS1001")?
	expect_equal(classify_diag("parse", "bad indent in block"), "MS1002")?
	expect_equal(classify_diag("parse", "empty suite"), "MS1002")?
	expect_equal(classify_diag("parse", "mix of spaces and tabs"), "MS1002")?
	expect_equal(classify_diag("resolution", "unknown binding x"), "MS2001")?
	expect_equal(
		classify_diag("resolution", "unknown standard module @std/foo"), "MS2002"
	)?
	expect_equal(classify_diag("resolution", "unknown import alias @foo"), "MS2002")?
	expect_equal(classify_diag("resolution", "bad path"), "MS2002")?
	expect_equal(classify_diag("resolution", "redundant prelude import Int"), "MS2003")?
	expect_equal(classify_diag("type", "x is never read"), "MS3000")?
	expect_equal(classify_diag("type", "expected Int, found String"), "MS3001")?
	expect_equal(
		classify_diag("type", "must have the same independently known type"), "MS3001"
	)?
	expect_equal(classify_diag("type", "duplicate argument x"), "MS3002")?
	expect_equal(classify_diag("type", "missing argument x"), "MS3003")?
	expect_equal(classify_diag("type", "unknown argument x"), "MS3004")?
	expect_equal(classify_diag("type", "overlapping implementation of Foo"), "MS3010")?
	expect_equal(
		classify_diag("type", "receiver must be nominal source data"), "MS3012"
	)?
	expect_equal(classify_diag("type", "key must implement Hashable"), "MS3021")?
	expect_equal(classify_diag("ownership", "captured value moved"), "MS3030")?
	expect_equal(classify_diag("type", "recursive type cycle"), "MS3040")?
	expect_equal(classify_diag("type", "match is not exhaustive"), "MS3050")?
	expect_equal(
		classify_diag("ownership", "cannot mutate immutable binding"), "MS3060"
	)?
	expect_equal(
		classify_diag("type", "Int literal is outside signed 64-bit range"), "MS3070"
	)?
	expect_equal(classify_diag("type", "cannot infer type parameter T"), "MS3080")?
	expect_equal(classify_diag("type", "generic arity mismatch"), "MS3080")?
	expect_equal(classify_diag("lowering", "unsupported lowering op"), "MS4000")?

	// Strip "; " repair hint and " (in ...)" use-site suffix before matching rules.
	expect_equal(classify_diag("type", "x is moved; use a literal"), "MS3000")?
	expect_equal(classify_diag("type", "bad call (in literal context)"), "MS3000")?
}

test "classify_subcode and explain_diag_code match C tables" {
	expect_equal(
		classify_subcode("MS2001", "unknown binding x; declare it") or "", "MS2001.1"
	)?
	expect_equal(classify_subcode("MS2001", "unknown type Foo") or "", "MS2001.2")?
	expect_equal(
		classify_subcode("MS2002", "unknown standard module @std/nope") or "",
		"MS2002.1"
	)?
	expect_equal(
		classify_subcode("MS3000", "x is moved here but used again") or "", "MS3000.2"
	)?
	expect_equal(
		classify_subcode("MS3001", "expected Int, found Bool") or "", "MS3001.1"
	)?
	expect_equal(
		classify_subcode(
			"MS3060", "x is an immutable binding; declare with var"
		) or "",
		"MS3060.2",
	)?
	expect_true(classify_subcode("MS1000", "expected `{`") == null)?

	info_family := explain_diag_code("ms3050")
	expect_true(info_family != null)?

	if info_family != null {
		expect_equal(info_family.code, "MS3050")?
		expect_equal(info_family.family, "Exhaustiveness")?
	}

	info_sub := explain_diag_code("ms2001.1")
	expect_true(info_sub != null)?

	if info_sub != null {
		expect_equal(info_sub.code, "MS2001.1")?
		expect_equal(info_sub.family, "Unknown name")?
	}

	expect_true(explain_diag_code("MS9999") == null)?
}

test "LineTable computes leading-tab columns and renders caret snippets" {
	src := "fn main() Int {\r\n\t\tx := a\tb\r\n}\n"
	tbl := build_line_table(src)
	expect_equal(tbl.line_text(1), "fn main() Int {")?
	expect_equal(tbl.line_text(2), "\t\tx := a\tb")?
	expect_equal(tbl.line_text(3), "}")?

	// Line 2 starts at byte 17 ("\t\tx := a\tb"): two leading tabs = 8 cols -> 'x' is
	// at col 9.
	lc_x := tbl.line_col(19)
	expect_equal(lc_x.line, 2)?
	expect_equal(lc_x.column, 9)?

	// Non-leading tab after 'a' (byte 25) counts as 1 col -> 'b' (byte 26) is at col
	// 16.
	lc_b := tbl.line_col(26)
	expect_equal(lc_b.line, 2)?
	expect_equal(lc_b.column, 16)?

	snip1 := render_snippet(tbl, LineCol(2, 9), LineCol(2, 9), false)
	expect_equal(snip1, "\n   |\n 2 |         x := a    b\n   |         ^")?

	snip4 := render_snippet(tbl, LineCol(2, 9), LineCol(2, 13), true)
	expect_equal(snip4, "\n   |\n 2 |         x := a    b\n   |         ^^^^")?
}

test "parse_radix handles max UInt64 hex literal without overflow" {
	src := "export fn main() Int {\n\tx := 0xFFFF_FFFF_FFFF_FFFF\n\treturn x\n}\n"
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 0)?
	expect_equal(ast.decls.length(), 1)?
}

test "type parameters keep their bounds and defaults" {
	src := """
		type Box[T Clonable & Equatable, U = Int] {
			value T
		}

		fn Map[K Hashable, V].get[D Data = Void](key K) V? => null

		interface Reader[T] {
			fn read() T
		}
	"""
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 0)?

	box := ast.type_param_info(ast.decls[0])
	expect_equal(box.length(), 2)?
	expect_equal(box[0].name, "T")?
	expect_equal(box[0].bounds.length(), 2)?
	expect_equal(box[0].default, AST_NONE)?
	expect_equal(box[1].name, "U")?
	expect_equal(box[1].bounds.length(), 0)?
	expect_true(box[1].default != AST_NONE)?

	get := ast.type_param_info(ast.decls[1])
	expect_equal(get.length(), 3)?
	expect_equal(get[0].name, "K")?
	expect_equal(get[0].bounds.length(), 1)?
	expect_equal(get[1].name, "V")?
	expect_equal(get[1].bounds.length(), 0)?
	expect_equal(get[2].name, "D")?
	expect_equal(get[2].bounds.length(), 1)?
	expect_true(get[2].default != AST_NONE)?

	reader := ast.type_param_info(ast.decls[2])
	expect_equal(reader.length(), 1)?
	expect_equal(reader[0].bounds.length(), 0)?
}

test "records opaque declarations and receiver type parameter counts" {
	src := """
		export opaque type Handle {
		}

		export type Plain {
			x Int
		}

		fn Map[K Hashable, V].get[D Data](key K) V? => null

		fn free[T](x T) T => x

		export type Numbers = Int | Float

		type Hidden = Int

		export extern type Native[T] {
			size Int
		}

		extern type Handle2[K Hashable, V]
	"""
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 0)?
	expect_true(ast.is_exported_alias(ast.decls[4]))?
	expect_true(not ast.is_exported_alias(ast.decls[5]))?
	expect_equal(ast.type_param_info(ast.decls[7]).length(), 2)?
	expect_true(ast.is_union_type(ast.rhs(ast.decls[4])))?
	expect_true(not ast.is_union_type(ast.rhs(ast.decls[5])))?
	expect_true(ast.is_extern_decl(ast.decls[6]))?
	expect_true(not ast.is_extern_decl(ast.decls[1]))?
	expect_true(ast.is_opaque(ast.decls[0]))?
	expect_true(not ast.is_opaque(ast.decls[1]))?
	expect_equal(ast.receiver_type_param_count(ast.decls[2]), 2)?
	expect_equal(ast.receiver_type_param_count(ast.decls[3]), 0)?
	expect_equal(ast.type_param_info(ast.decls[2]).length(), 3)?
}

test "records parameter passing modes of functions and function types" {
	src := """
		fn f(move a Int, hold b String, var c Int, d Int) Void {
			return
		}

		type Handler = fn(move Int, var String, hold Bool, Int) Void
	"""
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 0)?
	expect_equal(ast.fn_param_mode(ast.decls[0], 0), 1)?
	expect_equal(ast.fn_param_mode(ast.decls[0], 1), 2)?
	expect_equal(ast.fn_param_mode(ast.decls[0], 2), 0)?
	expect_equal(ast.fn_param_mode(ast.decls[0], 3), 0)?
	expect_equal(
		src.slice(
			ast.fn_param_start(ast.decls[0], 1).to_int().to_uint64_wrapping(),
			(1 + ast.fn_param_start(ast.decls[0], 1).to_int()).to_uint64_wrapping()
		),
		"b",
	)?

	fn_type := ast.rhs(ast.decls[1])
	expect_equal(ast.fn_type_param_mode(fn_type, 0), 1)?
	expect_equal(ast.fn_type_param_mode(fn_type, 1), 4)?
	expect_equal(ast.fn_type_param_mode(fn_type, 2), 2)?
	expect_equal(ast.fn_type_param_mode(fn_type, 3), 0)?
}

test "records source offsets of fields, cases and case fields" {
	src := """
		type Point {
			x, y Int
			z Int
		}

		enum Shape {
			Dot
			Rect(w Int,
				h Int)
		}
	"""
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 0)?

	word := fn(at UInt32) String => src.slice(
		at.to_int().to_uint64_wrapping(), (at.to_int() + 1).to_uint64_wrapping()
	)
	expect_equal(word(ast.type_field_start(ast.decls[0], 0)), "x")?
	expect_equal(word(ast.type_field_start(ast.decls[0], 1)), "y")?
	expect_equal(word(ast.type_field_start(ast.decls[0], 2)), "z")?
	expect_equal(word(ast.enum_member_start(ast.decls[1], 0, -1)), "D")?
	expect_equal(word(ast.enum_member_start(ast.decls[1], 1, -1)), "R")?
	expect_equal(word(ast.enum_member_start(ast.decls[1], 1, 0)), "w")?
	expect_equal(word(ast.enum_member_start(ast.decls[1], 1, 1)), "h")?
}

test "interface methods keep their leading mode word" {
	src := """
		interface Walker {
			var fn next() Int
			move fn close() Void
			hold fn peek() Int
			fn size() Int
		}
	"""
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 0)?

	ex := ast.rhs(ast.decls[0]).to_int()
	expect_equal(ast.interface_method_mode(ast.extra[ex + 2]), 4)?
	expect_equal(ast.interface_method_mode(ast.extra[ex + 3]), 8)?
	expect_equal(ast.interface_method_mode(ast.extra[ex + 4]), 0)?
	expect_equal(ast.interface_method_mode(ast.extra[ex + 5]), 0)?

	at := ast.interface_method_start(ast.extra[ex + 4]).to_int()
	expect_equal(
		src.slice(at.to_uint64_wrapping(), (at + 4).to_uint64_wrapping()), "hold"
	)?
}

test "parses arrow function and arrow lambda with bare return" {
	src := """
		fn noop() Void => return
		fn main() Void {
			cb := fn() Void => return
			cb()
		}
	"""
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 0)?
	expect_equal(ast.decls.length(), 2)?
}

test "lexer stops on first error and reports delimiter and character diagnostics with fixes" {
	mismatched0 := parse(0, "fn f() Void { ) }\n")
	expect_equal(mismatched0.diags.length(), 1)?
	expect_true(not mismatched0.diags[0].has_end)?
	expect_true(
		mismatched0.diags[0].message.starts_with(
			"mismatched closing delimiter ')'"
		)
	)?

	unmatched2 := parse(0, ")\n")
	expect_equal(unmatched2.diags.length(), 1)?
	expect_true(unmatched2.diags[0].has_end)?
	expect_true(
		unmatched2.diags[0].message.starts_with(
			"unmatched closing delimiter ')'"
		)
	)?

	mismatched := parse(0, "fn f() Void { ( ] }\n")
	expect_equal(mismatched.diags.length(), 1)?
	expect_true(not mismatched.diags[0].has_end)?
	expect_true(
		mismatched.diags[0].message.starts_with(
			"mismatched closing delimiter ']'"
		)
	)?

	unterm := parse(0, "fn f() Void {\n\tx := (1 + 2\n")
	expect_equal(unterm.diags.length(), 1)?
	expect_true(not unterm.diags[0].has_end)?
	expect_true(unterm.diags[0].message.starts_with("unterminated delimiter '('"))?

	semi := parse(0, "fn f() Int {\n\treturn 1;\n}\n")
	expect_equal(semi.diags.length(), 1)?
	expect_true(semi.diags[0].has_end)?
	expect_true(semi.diags[0].has_fix)?
	expect_equal(semi.diags[0].fix_replacement, "")?

	bang := parse(0, "fn f(a Bool) Bool => !a\n")
	expect_equal(bang.diags.length(), 1)?
	expect_true(bang.diags[0].has_fix)?
	expect_equal(bang.diags[0].fix_replacement, "not ")?

	non_ascii := parse(0, "fn café() Void => return\n")
	expect_equal(non_ascii.diags.length(), 1)?
	expect_true(not non_ascii.diags[0].has_end)?
	expect_true(non_ascii.diags[0].message.contains("non-ASCII characters"))?
}

test "lexer reports MS1001 string, escape, and number literal errors" {
	unterm_str := parse(0, "fn f() String => \"abc\n")
	expect_equal(unterm_str.diags.length(), 1)?
	expect_equal(
		classify_diag(unterm_str.diags[0].phase, unterm_str.diags[0].message), "MS1001"
	)?

	bad_esc := parse(0, "fn f() String => \"\\q\"\n")
	expect_equal(bad_esc.diags.length(), 1)?
	expect_equal(
		classify_diag(bad_esc.diags[0].phase, bad_esc.diags[0].message), "MS1001"
	)?

	lead_zero := parse(0, "fn f() Int => 042\n")
	expect_equal(lead_zero.diags.length(), 1)?
	expect_equal(
		classify_diag(lead_zero.diags[0].phase, lead_zero.diags[0].message), "MS1001"
	)?

	bad_hex := parse(0, "fn f() Int => 0x\n")
	expect_equal(bad_hex.diags.length(), 1)?
	expect_equal(
		classify_diag(bad_hex.diags[0].phase, bad_hex.diags[0].message), "MS1001"
	)?
}

test "parser reports removed syntax, fixes, the pipe, and empty blocks" {
	impl_ast := parse(0, "impl Foo {\n\tfn bar() Void => return\n}\n")
	expect_equal(impl_ast.diags.length(), 1)?
	expect_true(impl_ast.diags[0].message.starts_with("'impl' was removed:"))?

	colon_ast := parse(0, "fn f(x: Int) Int => x\n")
	expect_equal(colon_ast.diags.length(), 1)?
	expect_true(colon_ast.diags[0].has_fix)?
	expect_equal(colon_ast.diags[0].fix_replacement, "")?
	expect_true(colon_ast.diags[0].message.starts_with("remove the ':' between 'x'"))?

	try_ast := parse(0, "fn f() Int! => try g(1)\n")
	expect_equal(try_ast.diags.length(), 1)?
	expect_true(try_ast.diags[0].has_fix)?
	expect_equal(try_ast.diags[0].fix_replacement, "g(1)?")?

	arrow_ast := parse(0, "fn f() -> Int => 1\n")
	expect_equal(arrow_ast.diags.length(), 1)?
	expect_true(arrow_ast.diags[0].has_fix)?
	expect_equal(arrow_ast.diags[0].fix_replacement, "")?

	empty_ast := parse(0, "fn f() Void {}\n")
	expect_equal(empty_ast.diags.length(), 1)?
	expect_true(empty_ast.diags[0].message.starts_with("a block cannot be empty;"))?

	pipe_ast := parse(0, "fn f(x Int) Int => x | 1\n")
	expect_equal(pipe_ast.diags.length(), 1)?
	expect_true(pipe_ast.diags[0].message.starts_with("there is no pipe operator"))?

	or_ast := parse(0, "fn f(a, b Bool) Bool => a || b\n")
	expect_equal(or_ast.diags.length(), 1)?
	expect_true(or_ast.diags[0].has_fix)?
	expect_equal(or_ast.diags[0].fix_replacement, "or")?
}

test "lexer enforces MS1002 layout rules for mid-line tabs and lone carriage returns" {
	ok_indent := parse(0, "fn f() Int {\r\n\treturn 1\r\n}\r\n")
	expect_equal(ok_indent.diags.length(), 0)?

	mid_tab := parse(0, "fn f() Void {\n\tx :=\t1\n\tvoid x\n}\n")
	expect_equal(mid_tab.diags.length(), 1)?
	expect_true(not mid_tab.diags[0].has_end)?
	expect_equal(
		classify_diag(mid_tab.diags[0].phase, mid_tab.diags[0].message), "MS1002"
	)?
	expect_true(
		mid_tab.diags[0].message.starts_with(
			"tabs are allowed only in indentation"
		)
	)?

	lone_cr := parse(0, "fn f() Void {\r\treturn\n}\n")
	expect_equal(lone_cr.diags.length(), 2)?
	expect_true(not lone_cr.diags[0].has_end)?
	expect_equal(
		classify_diag(lone_cr.diags[0].phase, lone_cr.diags[0].message), "MS1002"
	)?
	expect_true(
		lone_cr.diags[0].message.starts_with(
			"tabs are allowed only in indentation"
		)
	)?
	expect_true(lone_cr.diags[1].message.starts_with("unmatched closing delimiter '}'"))?
}

test "recovers after a parse error: one report per broken statement, in source order" {
	src := "fn f() Int {\n\tx := * 1\n\ty := / 2\n\treturn 3\n}\nfn g() Int {\n\treturn * 1\n}\n"
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 3)?
	expect_equal(ast.diags[0].span.start < ast.diags[1].span.start, true)?
	expect_equal(ast.diags[1].span.start < ast.diags[2].span.start, true)?
}

test "a broken declaration is skipped and the next one is still parsed" {
	src := "fn broken(\nvalue Int\n) Int {\n\treturn value +\n}\nfn good() Int {\n\treturn 1\n}\nfn alsogood() Int {\n\treturn 2 +\n}\n"
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 2)?
	expect_equal(ast.decls.length() >= 2, true)?
}

test "an error inside a nested block does not repeat in the statement around it" {
	src := "fn f() Int {\n\treturn apply(\n\t\tfn(v Int) Int {\n\t\t\treturn v +,\n\t\t}\n\t\t3\n\t)\n}\n"
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 1)?
}

test "a lexical error and a parse error in one function are both reported, in source order" {
	src := "fn f() Int {\n\tx := 1 $\n\ty := 2 +\n\treturn 3\n}\n"
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 2)?
	expect_true(ast.diags[0].message.starts_with("unexpected source character"))?
	expect_equal(ast.diags[0].span.start < ast.diags[1].span.start, true)?
}

test "a stray line inside a chunk does not unbalance the brackets after it" {
	src := "fn f() Int {\n\tprint(0o17)\n\treturn 1\n}\nfn g() Int {\n\tx := (1 $)\n\treturn 2\n}\n"
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 2)?
}

test "a bare value is not a statement, but an if statement, a match and a void operand are" {
	bad := parse(0, "fn f() Void {\n\t1\n}\n")
	expect_equal(bad.diags.length(), 1)?
	expect_true(bad.diags[0].message.starts_with("only a call"))?

	ok := parse(
		0, "fn f(a Bool) Void {\n\tif a { void g() }\n\tvoid a\n}\nfn g() Int => 1\n"
	)
	expect_equal(ok.diags.length(), 0)?

	value_if := parse(
		0,
		"fn f(a, b Bool) String {\n\tc := if a {\n\t\tif b { \"x\" } else { \"y\" }\n\t} else {\n\t\t\"z\"\n\t}\n\treturn c\n}\n",
	)
	expect_equal(value_if.diags.length(), 0)?
}

test "habits from other languages get their own message" {
	cases := [
		"fn f() Void {\n\tg(a = 1)\n}\n", "fn f() Void {\n\tg(var a)\n}\n",
		"fn f() Void {\n\ti := 0\n\ti++\n}\n",
		"fn f(a, b, c Int) Bool {\n\treturn a < b < c\n}\n",
		"fn f() Int {\n\treturn (1, 2)\n}\n",
		"fn f(xs List[Int]) Int {\n\treturn xs[0:1]\n}\n",
		"import { a } from \"b.ms\"\n"
	]
	prefixes := [
		"argument labels use a colon", "a call does not write `var`",
		"Manuscript has no '++' operator", "comparison operators cannot chain",
		"Manuscript has no tuples", "there is no slice syntax", "imports take no braces"
	]

	for i in 0..cases.length().to_int_wrapping() {
		ast := parse(0, cases[i])
		expect_equal(ast.diags.length(), 1)?
		expect_true(ast.diags[0].message.starts_with(prefixes[i]))?
	}
}

test "closure, interface and type body mistakes get their own message" {
	cases := [
		"fn f() Void {\n\tn := [1].map(fn(x) => x + 1)\n}\n",
		"fn f() Void {\n\tn := [1].map((x Int) => x + 1)\n}\n",
		"interface Shape {\n\tfn area() Int {\n\t}\n}\n",
		"interface Shape {\n\tx Int\n}\n", "interface Shape {\n}\n",
		"type List[T] {\n\tfn get() T {\n\t}\n}\n"
	]
	prefixes := [
		"a closure without parameter types", "a closure with parameter types",
		"an interface operation has no body",
		"an interface contains only operation signatures",
		"declaration body cannot be empty",
		"a type declares only fields; write its methods after it as 'fn List[T].name"
	]

	for i in 0..cases.length().to_int_wrapping() {
		ast := parse(0, cases[i])
		expect_equal(ast.diags.length(), 1)?
		expect_true(ast.diags[0].message.starts_with(prefixes[i]))?
	}
}

test "arm value must be its final expression" {
	src := "fn f(x Int?) Int {\n    return match x {\n        n => {\n            n\n            n + 1\n        }\n        null => 0\n    }\n}\n"
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 1)?
	expect_equal(ast.diags[0].message, "an arm value must be its final expression")?
	expect_true(not ast.diags[0].has_end)?
}

test "bare fn block closure reports closure diagnostic" {
	src := "fn run() Void {\n    start(fn {\n        work()\n    })\n}\n"
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 1)?
	expect_true(
		ast.diags[0].message.starts_with(
			"a closure without parameter types is written without 'fn': x => { ... }"
		)
	)?
}

test "const declaration with type produces full rewrite fix" {
	src := "const NAME: String = \"a\"\n"
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 1)?
	expect_true(ast.diags[0].has_fix)?
	expect_equal(ast.diags[0].fix_replacement, "NAME: String :=")?
	expect_equal(ast.diags[0].span.start, 0)?
	expect_equal(ast.diags[0].span.end, 20)?
}

test "partial recovery splits declarations and blanks broken statements" {
	unterm := parse(0, "fn broken(\nfn later(\n")
	expect_equal(unterm.diags.length(), 2)?
	expect_true(
		unterm.diags[0].message.starts_with(
			"unterminated delimiter '(' opened at line 1:10"
		)
	)?
	expect_true(
		unterm.diags[1].message.starts_with(
			"unterminated delimiter '(' opened at line 2:9"
		)
	)?

	indented := parse(0, "   type a struct {}\n   func b() { x(); y() }\n")
	expect_equal(indented.diags.length(), 1)?
	expect_true(
		indented.diags[0].message.starts_with("unexpected source character ';'")
	)?

	lex_and_brace := parse(
		0, "test \"bad\" {\n    if not (\"\\q\" == \"\") {\n        work()\n    }\n}\n"
	)
	expect_equal(lex_and_brace.diags.length(), 2)?
	expect_true(lex_and_brace.diags[0].message.starts_with("unknown text escape \\q"))?
	expect_true(
		lex_and_brace.diags[1].message.starts_with(
			"unmatched closing delimiter '}'"
		)
	)?

	mismatched := parse(
		0,
		"fn work() Int {\n    return f(\n        match? 0 {\n            _ => 1\n        }\n    )\n}\n",
	)
	expect_equal(mismatched.diags.length(), 2)?
	expect_true(
		mismatched.diags[0].message.starts_with(
			"expected an expression, found '?'"
		)
	)?
	expect_true(
		mismatched.diags[1].message.starts_with(
			"mismatched closing delimiter '}'"
		)
	)?
}

test "unterminated delimiter reports at EOF after later declaration diagnostics" {
	src := "fn broken(\nfn later(first: Int) Int {\n    return first\n}\n"
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 2)?
	expect_true(
		ast.diags[0].message.starts_with(
			"remove the ':' between 'first' and its type"
		)
	)?
	expect_true(
		ast.diags[1].message.starts_with(
			"unterminated delimiter '(' opened at line 1:10"
		)
	)?
	expect_equal(ast.diags[1].span.start.to_int(), src.length().to_int_wrapping())?

	solo_src := "fn unfinished(\nfn valid() Int {\n    return 1\n}\n"
	solo := parse(0, solo_src)
	expect_equal(solo.diags.length(), 1)?
	expect_true(
		solo.diags[0].message.starts_with(
			"unterminated delimiter '(' opened at line 1:14"
		)
	)?
	expect_equal(solo.diags[0].span.start.to_int(), solo_src.length().to_int_wrapping())?
}

test "statement let call recovers after mismatched brace in var group" {
	src := "fn main() Void {\n    var (\n        a = 10\n        b = fn(x: Int) Int {\n            return x + 1\n        }\n    )\n    let (\n        c = 11\n        d = \"Hi\"\n    )\n    a += 1\n}\n"
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 4)?
	expect_true(
		ast.diags[0].message.starts_with(
			"remove the ':' between 'x' and its type"
		)
	)?
	expect_true(ast.diags[1].message.starts_with("mismatched closing delimiter '}'"))?
	expect_true(
		ast.diags[2].message.starts_with(
			"argument labels use a colon; write c:"
		)
	)?
	expect_true(
		ast.diags[3].message.starts_with(
			"argument labels use a colon; write d:"
		)
	)?
}

test "a bench block records its per count and stays apart from tests" {
	src := "test \"adds\" {\n\tx := 1 + 1\n\tvoid x\n}\nbench \"sums\" per 1_000 {\n\tvar total = 0\n\ttotal += 1\n\ttotal\n}\nbench \"once\" {\n\tvoid 1\n}\n"
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 0)?
	expect_equal(ast.decls.length(), 3)?
	expect_equal(ast.bench_decls.length(), 2)?
	expect_true(not ast.bench_decls.contains(ast.decls[0]))?
	expect_equal(ast.bench_decls[0], ast.decls[1])?
	expect_equal(ast.ints[ast.bench_per[0].to_int()], 1000)?
	expect_equal(ast.ints[ast.bench_per[1].to_int()], 1)?
}

test "only the last statement of a bench body may be a bare value" {
	last := parse(0, "bench \"a\" {\n\tvar x = 1\n\tx\n}\n")
	expect_equal(last.diags.length(), 0)?

	middle := parse(0, "bench \"a\" {\n\tvar x = 1\n\tx\n\tvoid x\n}\n")
	expect_equal(middle.diags.length(), 1)?

	in_test := parse(0, "test \"a\" {\n\tvar x = 1\n\tx\n}\n")
	expect_equal(in_test.diags.length(), 1)?

	nested := parse(
		0, "bench \"a\" {\n\tvar x = 1\n\tif x > 0 {\n\t\tx\n\t\tvoid x\n\t}\n\tx\n}\n"
	)
	expect_equal(nested.diags.length(), 1)?
}

test "per takes a positive whole number" {
	for count in ["0", "x", "-1"] {
		ast := parse(0, f"bench \"a\" per {count} \{\n\tvoid 1\n\}\n")
		expect_true(ast.diags.length() > 0)?
	}
}

test "fixture is not a top-level declaration and cannot be assigned directly" {
	top := parse(0, "fixture foo() Int {\n\treturn 1\n}\n")
	expect_equal(top.diags.length(), 1)?
	expect_true(
		top.diags[0].message.starts_with(
			"expected a module declaration or import, found 'fixture'"
		)
	)?

	bad_type := parse(0, "type fixture {\n\tvalue Int\n}\n")
	expect_equal(bad_type.diags.length(), 1)?
	expect_true(
		bad_type.diags[0].message.contains(
			"'fixture' is a reserved word and cannot be used as a name"
		)
	)?

	bad_assign := parse(0, "test \"t\" {\n\tfixture = 1\n}\n")
	expect_equal(bad_assign.diags.length(), 1)?
	expect_true(
		bad_assign.diags[0].message.starts_with(
			"assignment requires a local binding name or type field"
		)
	)?

	bad_self := parse(0, "fn var Box.reset() Void {\n\tself = Box(0)\n}\n")
	expect_equal(bad_self.diags.length(), 1)?
	expect_true(
		bad_self.diags[0].message.starts_with(
			"assignment requires a local binding name or type field"
		)
	)?

	field_assign := parse(0, "test \"t\" {\n\tfixture.value = 1\n}\n")
	expect_equal(field_assign.diags.length(), 0)?
}

test "type node spans end at the last token of the type" {
	src := "type U = Int | String\nfn f(count Int, xs List[String], opt Int?, res Int!Err, cb fn(Int) String) Int {\n\treturn count\n}\n"
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 0)?

	var spans = List[String]()

	for i in 0..ast.tags.length().to_int_wrapping() {
		tag := ast.tags[i]

		if tag == NK_TYPE_REF or tag == NK_TYPE_FN {
			sp := ast.spans[i]
			spans.append(src.slice(
				sp.start.to_int().to_uint64_wrapping(),
				sp.end.to_int().to_uint64_wrapping()
			))
		}
	}

	expect_true(spans.contains("Int | String"))?
	expect_true(spans.contains("List[String]"))?
	expect_true(spans.contains("Int?"))?
	expect_true(spans.contains("Int!Err"))?
	expect_true(spans.contains("fn(Int) String"))?

	for text in spans {
		expect_true(not text.ends_with(")"))?
		expect_true(not text.ends_with(","))?
		expect_true(not text.ends_with("{"))?
		expect_true(not text.ends_with(" "))?
	}
}

test "if statements allow else on a new line while if expressions require same-line else" {
	stmt_src := "fn f(a, b Bool) Int {\n\tvar x = 0\n\tif a { x = 1 }\n\telse if b { x = 2 }\n\telse { x = 3 }\n\treturn x\n}\n"
	stmt_ast := parse(0, stmt_src)
	expect_equal(stmt_ast.diags.length(), 0)?

	expr_src := "fn g(a Bool) Int {\n\tx := if a { 1 }\n\telse { 2 }\n\treturn x\n}\n"
	expr_ast := parse(0, expr_src)
	expect_true(not expr_ast.diags.is_empty())?
}

test "lossy text replaces overlong, surrogate and stray bytes and keeps the rest" {
	raw := Bytes([97, 224, 128, 128, 98, 237, 160, 128, 99, 255, 100])
	expect_equal(
		lossy_utf8(raw), "a\u{FFFD}\u{FFFD}\u{FFFD}b\u{FFFD}\u{FFFD}\u{FFFD}c\u{FFFD}d"
	)?
}
