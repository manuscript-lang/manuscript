// The loop rules of the terse family: an index loop that only reads `xs[i]` (MSL123),
// loops that append or add into a fresh accumulator (MSL124) and a loop that appends
// every element (MSL125) (src/tooling/lint_terse_stmts.c).
import (
	LintFinding, lint_finding from "./lint_finding.ms",
	children, extras, interpolation_words from "./lint_walk.ms",
	Ast,
	BOP_ADD,
	BOP_RANGE,
	NK_ASSIGN,
	NK_BINARY,
	NK_BLOCK,
	NK_CALL_EXPR,
	NK_EXPR_STMT,
	NK_FLOAT_LIT,
	NK_FN_DECL,
	NK_FOR,
	NK_FSTR_LIT,
	NK_IDENT,
	NK_IF,
	NK_INT_LIT,
	NK_LET,
	NK_LIST_LIT,
	NK_MEMBER,
	NK_TRY,
	NK_TYPED_BIND,
	NK_TYPE_APPLY,
	NK_VAR from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
)

// What the rules need while walking one file.
type Scan {
	ast Ast
	source, enclosing String
}

fn name_of(scan Scan, id UInt32) String => scan.ast.strings.get(id).clone()

// The span start of a node.
fn start_of(scan Scan, id UInt32) UInt32 => scan.ast.span(id).start

fn is_ident(scan Scan, id UInt32, name String) Bool {
	return scan.ast.tag(id) == NK_IDENT and name_of(scan, scan.ast.lhs(id)) == name
}

// A `var` binding of a plain name: its name and initializer, or null.
type Bound {
	name String
	value UInt32
}

fn mutable_bound(scan Scan, id UInt32) Bound? {
	ast := scan.ast
	tag := ast.tag(id)
	if tag == NK_VAR { return Bound(name_of(scan, ast.lhs(id)), ast.rhs(id)) }

	if tag == NK_TYPED_BIND {
		at := ast.rhs(id).to_int()
		if ast.extra[at] == 1 {
			return Bound(name_of(scan, ast.lhs(id)), ast.extra[at + 2])
		}
	}

	return null
}

// How many times `name` is read below `id`.
fn reads_of(scan Scan, id UInt32, name String) Int {
	var total = if is_ident(scan, id, name) { 1 } else { 0 }
	if scan.ast.tag(id) == NK_FSTR_LIT {
		total += interpolation_words(scan.ast.strings.get(scan.ast.lhs(id)).clone()).filter(
			w => (w == name)
		).length()
	}
	for child in children(scan.ast, id) {
		total += reads_of(scan, child, name)
	}
	return total
}

// Whether a `?` can leave the function from inside `id`: such a loop is no `map`, which
// cannot return early.
fn has_probe(scan Scan, id UInt32) Bool {
	if scan.ast.tag(id) == NK_TRY { return true }

	for child in children(scan.ast, id) {
		if has_probe(scan, child) { return true }
	}
	return false
}

// `callee.name(args)` as the call node `id`: its receiver node when `id` is a member call of `method` with `count` arguments.
fn member_call(scan Scan, id UInt32, method String, count Int) UInt32 {
	ast := scan.ast
	if ast.tag(id) != NK_CALL_EXPR { return 0 }

	callee := ast.lhs(id)
	if ast.tag(callee) != NK_MEMBER or name_of(scan, ast.rhs(callee)) != method { return 0 }
	if ast.extra[ast.rhs(id).to_int()].to_int() != count + 0 { return 0 }

	return ast.lhs(callee)
}

// The call of a statement `name.append(x)`: its argument, or 0.
fn appended(scan Scan, stmt UInt32, name String) UInt32 {
	ast := scan.ast
	if ast.tag(stmt) != NK_EXPR_STMT { return 0 }

	call := ast.lhs(stmt)
	receiver := member_call(scan, call, "append", 1)
	if receiver == 0 or not is_ident(scan, receiver, name) { return 0 }

	return ast.extra[ast.rhs(call).to_int() + 1]
}

// Whether `id` is a range `a..b`.
fn is_range(scan Scan, id UInt32) Bool {
	return scan.ast.tag(id) == NK_BINARY and scan.ast.lhs(id) == BOP_RANGE
}

fn body_of(
	scan Scan,
	loop UInt32,
) UInt32 => (scan.ast.extra[scan.ast.rhs(loop).to_int() + 1])

fn iter_of(scan Scan, loop UInt32) UInt32 => scan.ast.extra[scan.ast.rhs(loop).to_int()]

fn stmts_of(scan Scan, block UInt32) List[UInt32] {
	return extras(scan.ast, scan.ast.lhs(block).to_int(), scan.ast.rhs(block).to_int())
}

// How often `pattern` occurs in `text`, without overlaps.
fn count_in(text, pattern String) Int {
	return text.split(pattern).length() - 1
}

// `for i in 0..xs.length() { ... }` that only reads `xs[i]` is `for x in xs { ... }`.
fn index_loop(scan Scan, stmt UInt32, var findings List[LintFinding]) Void {
	ast := scan.ast
	if ast.tag(stmt) != NK_FOR { return }

	iter := iter_of(scan, stmt)
	if not is_range(scan, iter) { return }

	bounds := ast.rhs(iter).to_int()
	zero := ast.extra[bounds]
	list := member_call(scan, ast.extra[bounds + 1], "length", 0)
	if ast.tag(zero) != NK_INT_LIT or ast.ints[ast.lhs(zero).to_int()] != 0 or list == 0 { return }
	if ast.tag(list) != NK_IDENT { return }

	name := name_of(scan, ast.lhs(stmt))
	array := name_of(scan, ast.lhs(list))
	reads := reads_of(scan, body_of(scan, stmt), name)
	region_start := start_of(scan, stmt).to_int()
	region_end := ast.span(stmt).end.to_int()
	region := scan.source.to_bytes().view(region_start, region_end).decode_utf8() or ""
	indexed := count_in(region, f"{array}[{name}]")

	if reads > 0 and reads == indexed and scan.enclosing != "for_each" {
		message := f"Loop over the list directly: `for item in {array}:` instead of indexing {array}[{name}]"
		findings.append(lint_finding("MSL123", start_of(scan, stmt), message))
	}
}

// `for x in xs: out.append(x)` is `out.extend(xs)`.
fn append_all(scan Scan, stmt UInt32, var findings List[LintFinding]) Void {
	ast := scan.ast
	if ast.tag(stmt) != NK_FOR { return }

	body := stmts_of(scan, body_of(scan, stmt))
	if body.length() != 1 or ast.tag(
		body[0]
	) != NK_EXPR_STMT { return }

	call := ast.lhs(body[0])
	if ast.tag(call) != NK_CALL_EXPR or ast.tag(
		ast.lhs(call)
	) != NK_MEMBER { return }
	if ast.extra[ast.rhs(call).to_int()] != 1 { return }

	name := name_of(scan, ast.lhs(stmt))
	arg := ast.extra[ast.rhs(call).to_int() + 1]
	clone_of := member_call(scan, arg, "clone", 0)
	element := (
		is_ident(scan, arg, name)
		or (clone_of != 0 and is_ident(scan, clone_of, name))
	)

	if (
		element
		and name_of(scan, ast.rhs(ast.lhs(call))) == "append"
		and scan.enclosing != "extend"
	) {
		message := "Append every element with `out.extend(xs)` instead of a loop"
		findings.append(lint_finding("MSL125", start_of(scan, stmt), message))
	}
}

// Whether `value` is `[]` or `List[T]()`.
fn empty_list(scan Scan, value UInt32) Bool {
	ast := scan.ast
	if ast.tag(value) == NK_LIST_LIT {
		return ast.rhs(value) == 0
	}
	if ast.tag(value) != NK_CALL_EXPR or ast.extra[ast.rhs(value).to_int()] != 0 { return false }

	callee := ast.lhs(value)
	return ast.tag(callee) == NK_TYPE_APPLY and is_ident(scan, ast.lhs(callee), "List")
}

// Whether the statement text at `id` is a compound `name += ...`.
fn adds_in_place(scan Scan, stmt UInt32, name String) Bool {
	start := start_of(scan, stmt).to_int()
	rest := (
		scan.source.to_bytes().view(
			start,
			scan.ast.span(stmt).end.to_int(),
		).decode_utf8()
		or ""
	)
	return (
		rest.starts_with(name)
		and rest.trim_start().starts_with(name)
		and rest.contains("+=")
	)
}

// A loop whose whole body appends one value to, or adds one value into, a fresh
// accumulator.
fn accumulate_loop(
	scan Scan,
	body List[UInt32],
	at Int,
	var findings List[LintFinding],
) Void {
	if at + 1 >= body.length() { return }

	ast := scan.ast
	first := mutable_bound(scan, body[at])
	second := body[at + 1]
	if first == null or ast.tag(second) != NK_FOR { return }

	loop_body := stmts_of(scan, body_of(scan, second))
	if loop_body.length() != 1 or has_probe(scan, second) { return }

	only := loop_body[0]
	value := first.value
	var guarded = false

	// An `if` statement is an expression statement around the `if`.
	branch := if ast.tag(only) == NK_EXPR_STMT {
		ast.lhs(only)
	} else {
		only
	}

	if ast.tag(branch) == NK_IF and ast.tag(ast.lhs(branch)) != NK_LET {
		then_branch := ast.extra[ast.rhs(branch).to_int()]
		has_else := ast.extra[ast.rhs(branch).to_int() + 1] != 0
		then_stmts := stmts_of(scan, then_branch)
		guarded = (
			not has_else
			and then_stmts.length() == 1
			and appended(scan, then_stmts[0], first.name) != 0
		)
	}

	if (
		empty_list(scan, value)
		and (appended(scan, only, first.name) != 0 or guarded)
		and scan.enclosing != "map"
		and scan.enclosing != "filter"
	) {
		message := "Build the list with `xs.map(x => ...)` or `xs.filter(x => ...)` instead of a loop that appends"
		findings.append(lint_finding("MSL124", start_of(scan, body[at]), message))
	} else if (
		(ast.tag(value) == NK_INT_LIT or ast.tag(value) == NK_FLOAT_LIT)
		and ast.tag(only) == NK_ASSIGN
		and name_of(scan, ast.lhs(only)) == first.name
		and ast.tag(ast.rhs(only)) == NK_BINARY
		and ast.lhs(ast.rhs(only)) == BOP_ADD
		and adds_in_place(scan, only, first.name)
		and not is_range(scan, iter_of(scan, second))
		and scan.enclosing != "sum"
	) {
		message := "Total with `xs.sum()` or `xs.map(...).sum()` instead of a loop that adds"
		findings.append(lint_finding("MSL124", start_of(scan, body[at]), message))
	}
}

// Every statement list below `id`.
fn lint_blocks(scan Scan, id UInt32, var findings List[LintFinding]) Void {
	if scan.ast.tag(id) == NK_BLOCK {
		body := stmts_of(scan, id)

		for at in 0..body.length() {
			accumulate_loop(scan, body, at, findings)
			index_loop(scan, body[at], findings)
			append_all(scan, body[at], findings)
		}
	}

	for child in children(scan.ast, id) {
		lint_blocks(scan, child, findings)
	}
}

// The loop rules (MSL123, MSL124, MSL125) of a file.
export fn lint_terse(source String) List[LintFinding] {
	var findings = List[LintFinding]()
	ast := parse(0, source)
	if not ast.diags.is_empty() { return findings }

	for decl in ast.decls {
		enclosing := if ast.tag(decl) == NK_FN_DECL {
			ast.strings.get(ast.lhs(decl)).clone()
		} else {
			""
		}
		lint_blocks(Scan(ast.clone(), source.clone(), enclosing), decl, findings)
	}

	return findings
}
