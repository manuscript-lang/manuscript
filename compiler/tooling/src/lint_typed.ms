// The terse rules that read the type of a receiver or argument: `length()` compared
// with zero (MSL118), a statement `get` on a Result (MSL130), a printed Result
// (MSL131), `slice(..).get_or(..)` (MSL132), a printed or bound Void (MSL134) and
// `to_string()` on Bytes (MSL135) (src/tooling/lint_terse.c). The checker's types come
// from `type_index` of the project's HIR.
import (
	LintFinding, lint_finding, lint_fix from "./lint_finding.ms",
	lint_unreachable from "./lint_flow.ms",
	shadowed_payloads from "./lint_payload.ms",
	lint_recursion from "./lint_recursion.ms",
	lint_resources from "./lint_resource.ms",
	Scan,
	balanced_line,
	end_of,
	first_start,
	last_end,
	member_call,
	name_of,
	scan_of_ast,
	start_of,
	text_between from "./lint_scan.ms",
	TypeMeta, tag_of_node, type_id_of_node, type_of_node from "./lint_types.ms",
	children from "./lint_walk.ms",
	HK_ENUM_INIT, HK_STRUCT_INIT, HirModule from "@hir/hir.ms",
	TY_BOOL,
	TY_BYTES,
	TY_ERROR,
	TY_STRING,
	TY_VOID,
	is_float_type,
	is_int_type,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_promise_ty,
	is_result_ty,
	is_set_ty from "@hir/types.ms",
	Ast,
	BOP_AND,
	BOP_EQ,
	BOP_GT,
	BOP_NE,
	BOP_OR,
	NK_BINARY,
	NK_BLOCK,
	NK_BOOL_LIT,
	NK_BREAK,
	NK_CALL,
	NK_CALL_EXPR,
	NK_EXPR_STMT,
	NK_FN_DECL,
	NK_IDENT,
	NK_IF,
	NK_IMPORT_DECL,
	NK_INT_LIT,
	NK_LAMBDA,
	NK_LET,
	NK_MATCH,
	NK_MEMBER,
	NK_NULL_LIT,
	NK_RETURN,
	NK_WHILE from "@syntax/ast.ms",
)

// What a rule reads: the file's scan and the checker's types for it.
type Typed {
	scan Scan
	file UInt32
	meta TypeMeta
}

// The type of AST node `id` as the checker shows it, or "".
fn type_of(typed Typed, hir HirModule, id UInt32) String {
	if id == 0 { return "" }
	return type_of_node(hir, typed.file, id)
}

// The checker's type id of AST node `id`, or `TY_ERROR`.
fn type_id_of(typed Typed, hir HirModule, id UInt32) UInt32 {
	if id == 0 { return TY_ERROR }
	return type_id_of_node(hir, typed.file, id)
}

fn is_collection(ty UInt32) Bool {
	return ty == TY_STRING or is_list_ty(ty) or is_map_ty(ty) or is_set_ty(ty)
}

// The single-line source text of node `id`, or "".
fn text_of(scan Scan, id UInt32) String {
	text := text_between(scan, first_start(scan, id), last_end(scan, id))
	return if balanced_line(text) { text } else { "" }
}

// The position C reports for a member call: the name after the dot.
fn call_pos(scan Scan, id UInt32) UInt32 => start_of(scan, scan.ast.lhs(id))

// `recv.length()` on a String, List, Map or Set as its receiver node, or 0.
fn length_of(typed Typed, hir HirModule, id UInt32) UInt32 {
	receiver := member_call(typed.scan, id, "length", 0)
	if receiver == 0 or not is_collection(type_id_of(typed, hir, receiver)) { return 0 }

	return receiver
}

// `x.length() == 0` and, in a condition, `x.length() != 0` and `> 0`.
fn emptiness(
	typed Typed,
	hir HirModule,
	id UInt32,
	condition Bool,
	var findings List[LintFinding],
) Void {
	scan := typed.scan
	ast := scan.ast
	if ast.tag(id) != NK_BINARY { return }

	op := ast.lhs(id)
	bounds := ast.rhs(id).to_int()
	left := ast.extra[bounds]
	right := ast.extra[bounds + 1]

	if op == BOP_AND or op == BOP_OR {
		emptiness(typed, hir, left, condition, findings)
		emptiness(typed, hir, right, condition, findings)
		return
	}

	if ast.tag(right) != NK_INT_LIT or ast.ints[ast.lhs(right).to_int()] != 0 { return }

	receiver := length_of(typed, hir, left)
	if receiver == 0 or text_of(scan, receiver).is_empty() { return }
	if scan.enclosing == "is_empty" { return }

	equal := op == BOP_EQ and not condition
	if not equal and not ((op == BOP_NE or op == BOP_GT) and condition) { return }

	from := first_start(scan, id)
	negate := if equal { "" } else { "not " }
	findings.append(
		lint_fix(
			"MSL118",
			start_of(scan, id),
			"Use is_empty() instead of comparing length() with 0",
			from,
			end_of(scan, right),
			f"{negate}{text_of(scan, receiver)}.is_empty()",
		)
	)
}

// A statement `r.get()` on a Result faults on error, so it is `r?` where the function
// can return one. (`r.get_or(null)` on a `Void!`, which the C lint calls MSL129, is a
// type error before lint runs.)
fn statement_get(
	typed Typed,
	hir HirModule,
	call UInt32,
	var findings List[LintFinding],
) Void {
	receiver := member_call(typed.scan, call, "get", 0)
	if receiver == 0 or not is_result_ty(type_id_of(typed, hir, receiver)) { return }

	findings.append(
		lint_finding(
			"MSL130",
			call_pos(typed.scan, call),
			"A statement `result.get()` faults when the call fails; write `call()?` in a function that returns a Result (`main` can return `Void!`), or `void call()` to ignore the outcome",
		)
	)
}

// `print(x)` as its single argument node, or 0.
fn printed(scan Scan, id UInt32) UInt32 {
	ast := scan.ast
	if ast.tag(id) != NK_CALL or name_of(scan, ast.lhs(id)) != "print" { return 0 }

	at := ast.rhs(id).to_int()
	return if ast.extra[at] == 1 { ast.extra[at + 1] } else { 0 }
}

// `print(call())` on a Result prints the wrapper, so the call's success value is what was
// meant.
fn printed_result(
	typed Typed,
	hir HirModule,
	call UInt32,
	var findings List[LintFinding],
) Void {
	arg := printed(typed.scan, call)
	if arg == 0 or not is_result_ty(type_id_of(typed, hir, arg)) { return }

	findings.append(
		lint_finding(
			"MSL131",
			start_of(typed.scan, call),
			"`print` of a Result shows the `ok(...)` wrapper; write `call()?` in a function that returns a Result, or `if value := call() { ... }` to read the success",
		)
	)
}

// `xs.slice(a, b).get_or(fallback)` turns a range past the end into the fallback without
// a trace.
fn slice_fallback(
	typed Typed,
	hir HirModule,
	id UInt32,
	var findings List[LintFinding],
) Void {
	inner := member_call(typed.scan, id, "get_or", 1)
	if inner == 0 or member_call(typed.scan, inner, "slice", 2) == 0 { return }
	if not is_result_ty(type_id_of(typed, hir, inner)) { return }

	findings.append(
		lint_finding(
			"MSL132",
			call_pos(typed.scan, id),
			"`slice(..).get_or(..)` returns the fallback for any bad range, including an end past the length; use `?` to report it, or clamp the end with `min(end, xs.length())` first",
		)
	)
}

fn is_void_call(typed Typed, hir HirModule, id UInt32) Bool {
	tag := typed.scan.ast.tag(id)
	return (
		(tag == NK_CALL or tag == NK_CALL_EXPR)
		and type_id_of(typed, hir, id) == TY_VOID
	)
}

// `print(xs.sort())` prints `void` instead of the changed list.
fn printed_void(
	typed Typed,
	hir HirModule,
	id UInt32,
	var findings List[LintFinding],
) Void {
	arg := printed(typed.scan, id)
	if arg == 0 or not is_void_call(typed, hir, arg) { return }

	findings.append(
		lint_finding(
			"MSL134",
			call_pos(typed.scan, arg),
			"this prints `void`: the call returns nothing, and sort() and reverse() change their receiver in place; call it as a statement, then print the list",
		)
	)
}

// `ys := xs.sort()` binds Void: `sort` and `reverse` change the receiver in place and
// return nothing.
fn bound_void(
	typed Typed,
	hir HirModule,
	id UInt32,
	var findings List[LintFinding],
) Void {
	scan := typed.scan
	name := name_of(scan, scan.ast.lhs(id))
	value := scan.ast.rhs(id)
	if name.starts_with("_") or not is_void_call(typed, hir, value) { return }

	findings.append(
		lint_finding(
			"MSL134",
			call_pos(scan, value),
			f"`{name}` would hold Void: the call returns nothing, and sort() and reverse() change their receiver in place; call it as a statement, or use sorted() or reversed() for a new list",
		)
	)
}

// `bytes.to_string()` renders `Bytes(104, 105)`, not the text; `decode_utf8()` reads the
// text.
fn bytes_to_string(
	typed Typed,
	hir HirModule,
	id UInt32,
	var findings List[LintFinding],
) Void {
	left := member_call(typed.scan, id, "to_string", 0)
	if left == 0 or type_id_of(typed, hir, left) != TY_BYTES { return }

	findings.append(
		lint_finding(
			"MSL135",
			call_pos(typed.scan, id),
			"`to_string()` on Bytes gives `Bytes(104, 105)`, not the text; `decode_utf8()` returns the text as a `String?`, so write `ok_or(x.decode_utf8(), Error(\"not UTF-8\", kind: \"EBADMSG\"))?`",
		)
	)
}

// The final written segment of an arm pattern: `ok` for `ok(v)` and `Result.ok(v)`.
fn pattern_name(scan Scan, id UInt32) String {
	ast := scan.ast
	tag := ast.tag(id)
	if tag == NK_NULL_LIT { return "null" }
	if tag == NK_CALL_EXPR { return pattern_name(scan, ast.lhs(id)) }
	if tag == NK_MEMBER { return name_of(scan, ast.rhs(id)) }
	if tag == NK_IDENT { return name_of(scan, ast.lhs(id)) }

	return ""
}

// A match of a nullable or Result with exactly its two cases reads better as the
// method or `?` the message names.
fn two_arm(typed Typed, hir HirModule, id UInt32, var findings List[LintFinding]) Void {
	scan := typed.scan
	ast := scan.ast
	at := ast.rhs(id).to_int()
	if ast.extra[at] != 2 { return }

	scrutinee := ast.lhs(id)
	if ast.tag(scrutinee) == NK_IDENT and name_of(scan, ast.lhs(scrutinee)) == "self" { return }

	ty := type_id_of(typed, hir, scrutinee)
	optional := is_nullable_ty(ty)
	if not optional and not is_result_ty(ty) { return }

	// `get_or` is the method the rule suggests; its default is a borrowed value that `or`
	// cannot return.
	if optional and scan.enclosing == "get_or" { return }

	first := if optional { "some" } else { "ok" }
	second := if optional { "null" } else { "error" }
	var has_first = false
	var has_second = false

	for arm in 0..2 {
		pattern := ast.extra[at + 1 + arm * 2]
		bare := ast.tag(pattern) == NK_IDENT and ast.lhs(pattern) != 0
		text := if bare and optional { "some" } else { pattern_name(scan, pattern) }
		has_first = has_first or text == first
		has_second = has_second or text == second
	}

	if not has_first or not has_second { return }

	message := if optional {
		"Matching a nullable with only a payload arm and null; bind it with 'v := x' and test 'if v != null { ... }', or use `x or default` or a nullable method such as map"
	} else {
		"Matching a Result with only ok and error; use a trailing '?', 'if value := ... { ... }' with 'else { ... }', or a Result method such as get_or(default), is_error, or err"
	}
	findings.append(
		lint_finding(
			if optional { "MSL108" } else { "MSL109" },
			start_of(scan, id),
			message,
		)
	)
}

// Whether the module imports the promise library, so its loops are checked.
fn imports_promises(scan Scan) Bool {
	ast := scan.ast

	for decl in ast.decls {
		if ast.tag(decl) != NK_IMPORT_DECL { continue }

		at := ast.lhs(decl).to_int()
		var i = at + 1
		var group = 0

		while group < ast.extra[at].to_int() {
			if name_of(scan, ast.extra[i]).ends_with(
				"promise.ms"
			) { return true }

			i += 2 + 2 * ast.extra[i + 1].to_int()
			group += 1
		}
	}

	return false
}

fn is_core(ty UInt32) Bool {
	return (
		is_list_ty(ty)
		or is_map_ty(ty)
		or is_set_ty(ty)
		or is_nullable_ty(ty)
		or is_result_ty(ty)
		or ty == TY_BYTES
		or ty == TY_STRING
		or ty == TY_BOOL
		or is_int_type(ty)
		or is_float_type(ty)
	)
}

// A call that runs to completion without waiting: a constructor, or a method of a
// primitive or a core collection.
fn local_call(typed Typed, hir HirModule, call UInt32) Bool {
	scan := typed.scan
	built := tag_of_node(hir, typed.file, call)
	if built == HK_STRUCT_INIT or built == HK_ENUM_INIT { return true }
	if (
		scan.ast.tag(call) != NK_CALL_EXPR
		or scan.ast.tag(scan.ast.lhs(call)) != NK_MEMBER
	) {
		return false
	}

	return is_core(type_id_of(typed, hir, scan.ast.lhs(scan.ast.lhs(call))))
}

// Whether a loop body can wait or leave: a `break`, a `return`, a call that may wait, a
// closure or a match.
fn may_wait_or_exit(typed Typed, hir HirModule, id UInt32) Bool {
	tag := typed.scan.ast.tag(id)
	if tag == NK_BREAK or tag == NK_RETURN or tag == NK_LAMBDA or tag == NK_MATCH {
		return true
	}
	if (tag == NK_CALL or tag == NK_CALL_EXPR) and not local_call(typed, hir, id) { return true }

	for child in children(typed.scan.ast, id) {
		if child != 0 and may_wait_or_exit(typed, hir, child) { return true }
	}
	return false
}

// `while true` that never waits or exits keeps other tasks from running.
fn forever_loop(
	typed Typed,
	hir HirModule,
	id UInt32,
	var findings List[LintFinding],
) Void {
	ast := typed.scan.ast
	cond := ast.lhs(id)
	if ast.tag(
		cond
	) != NK_BOOL_LIT or ast.lhs(cond) != 1 { return }
	if not imports_promises(typed.scan) { return }
	if may_wait_or_exit(typed, hir, ast.rhs(id)) { return }

	findings.append(
		lint_finding(
			"MSL111",
			start_of(typed.scan, cond),
			"This loop never waits or exits, so other tasks cannot run and a timeout cannot stop it; wait inside the loop (sleep, or wait on a promise or a pipe), or return",
		)
	)
}

fn is_promise(typed Typed, hir HirModule, id UInt32) Bool {
	ty := type_id_of(typed, hir, id)
	return is_promise_ty(ty) or typed.meta.promises.contains(ty)
}

// A promise dropped the moment it is made is cancelled: a statement of one, or
// `_ := p`.
fn dropped_promise(
	typed Typed,
	hir HirModule,
	id UInt32,
	var findings List[LintFinding],
) Void {
	scan := typed.scan
	ast := scan.ast
	tag := ast.tag(id)
	statement := tag == NK_EXPR_STMT
	value := if statement {
		ast.lhs(id)
	} else {
		ast.rhs(id)
	}
	if statement and not is_promise(typed, hir, value) { return }
	if (
		not statement
		and (
			name_of(scan, ast.lhs(id)) != "_"
			or not is_promise(typed, hir, value)
		)
	) { return }

	message := "This promise is dropped as soon as it is made, which cancels it; bind it and call wait() on it, or pass it to wait_all"
	at := start_of(scan, value)
	is_call := ast.tag(value) == NK_CALL or ast.tag(value) == NK_CALL_EXPR

	if not is_call {
		findings.append(lint_finding("MSL115", at, message))
		return
	}

	// A call that used to wait for its result and ignored it: wait for it, still
	// ignoring the result.
	if statement {
		from := start_of(scan, id)
		to := end_of(scan, value)
		text := text_between(scan, from, to)
		findings.append(
			lint_fix("MSL115", at, message, from, to, f"void {text}.wait()")
		)
		return
	}

	to := end_of(scan, value)
	findings.append(lint_fix("MSL115", at, message, to, to, ".wait()"))
}

// Every rule at node `id` and below.
fn visit(typed Typed, hir HirModule, id UInt32, var findings List[LintFinding]) Void {
	ast := typed.scan.ast
	tag := ast.tag(id)
	if tag == NK_BINARY and ast.lhs(id) == BOP_EQ {
		emptiness(typed, hir, id, false, findings)
	}
	if tag == NK_IF or tag == NK_WHILE {
		emptiness(typed, hir, ast.lhs(id), true, findings)
	}
	if tag == NK_RETURN and ast.lhs(id) != 0 {
		emptiness(typed, hir, ast.lhs(id), true, findings)
	}

	if tag == NK_EXPR_STMT {
		statement_get(typed, hir, ast.lhs(id), findings)
		printed_result(typed, hir, ast.lhs(id), findings)
	}

	if tag == NK_EXPR_STMT or tag == NK_LET { dropped_promise(typed, hir, id, findings) }
	if tag == NK_WHILE { forever_loop(typed, hir, id, findings) }
	if tag == NK_LET { bound_void(typed, hir, id, findings) }

	if tag == NK_MATCH {
		two_arm(typed, hir, id, findings)
		shadowed_payloads(
			typed.scan,
			typed.meta,
			id,
			type_of(typed, hir, ast.lhs(id)),
			findings,
		)
	}

	slice_fallback(typed, hir, id, findings)
	printed_void(typed, hir, id, findings)
	bytes_to_string(typed, hir, id, findings)
	if tag == NK_BLOCK {
		lint_resources(typed.scan, hir, typed.file, typed.meta, id, findings)
	}
	for child in children(ast, id) {
		if child != 0 { visit(typed, hir, child, findings) }
	}
}

// The findings of `source` (with checked `ast`) that need the checker's types:
// `index` is that module's `type_indexes` entry.
export fn lint_typed(
	source String,
	ast Ast,
	hir HirModule,
	file UInt32,
	meta TypeMeta,
) List[LintFinding] {
	var findings = List[LintFinding]()
	loaded := scan_of_ast(source, ast)
	if loaded == null { return findings }

	var typed = Typed(loaded, file, meta.clone())

	for decl in typed.scan.ast.decls.clone() {
		typed.scan.enclosing = if typed.scan.ast.tag(decl) == NK_FN_DECL {
			name_of(typed.scan, typed.scan.ast.lhs(decl))
		} else {
			""
		}
		visit(typed, hir, decl, findings)
	}

	findings.extend(lint_unreachable(typed.scan, hir, file))
	findings.extend(lint_recursion(typed.scan, hir, file))
	return findings
}
