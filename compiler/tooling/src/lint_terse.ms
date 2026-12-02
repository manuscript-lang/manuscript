// The loop rules of the terse family: an index loop that only reads `xs[i]` (MSL123),
// loops that append or add into a fresh accumulator (MSL124) and a loop that appends
// every element (MSL125) (src/tooling/lint_terse_stmts.c).
import (
	LintFinding, lint_finding, lint_fix from "./lint_finding.ms",
	children, exact_end, extras, interpolation_words from "./lint_walk.ms",
	Ast,
	BOP_ADD,
	BOP_RANGE,
	NK_ASSIGN,
	NK_BINARY,
	NK_BLOCK,
	NK_BOOL_LIT,
	NK_CALL,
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
	NK_RETURN,
	NK_STR_LIT,
	NK_TRY,
	NK_TYPED_BIND,
	NK_TYPE_APPLY,
	NK_VAR,
	NK_VOID_LIT from "@syntax/ast.ms",
	lex from "@syntax/lexer.ms",
	parse from "@syntax/parser.ms",
)

// What the rules need while walking one file.
type Scan {
	ast Ast
	source, enclosing String
	starts, ends List[UInt32]
	kinds List[UInt8]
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

// The leftmost offset written in a node: a binary node's own span starts at its
// operator.
fn first_start(scan Scan, id UInt32) UInt32 {
	var first = start_of(scan, id)

	for child in children(scan.ast, id) {
		if child != 0 {
			at := first_start(scan, child)
			if at < first { first = at }
		}
	}

	return first
}

fn end_of(scan Scan, id UInt32) UInt32 => exact_end(
	scan.starts,
	scan.ends,
	scan.kinds,
	scan.ast.span(id).start,
	scan.ast.span(id).end,
)

// The rightmost offset written in a node (a binary node's own span is its operator).
fn last_end(scan Scan, id UInt32) UInt32 {
	var last = end_of(scan, id)

	for child in children(scan.ast, id) {
		if child != 0 {
			at := last_end(scan, child)
			if at > last { last = at }
		}
	}

	return last
}

fn text_between(scan Scan, from, to UInt32) String {
	if from > to { return "" }
	return scan.source.to_bytes().view(from.to_int(), to.to_int()).decode_utf8() or ""
}

// Whether the delimiters in `text` pair up and it fits on one line.
fn balanced_line(text String) Bool {
	if text.contains("\n") { return false }

	var open = 0

	for b in text.to_bytes().values() {
		if b == 40 or b == 91 or b == 123 { open += 1 }
		if b == 41 or b == 93 or b == 125 { open -= 1 }
		if open < 0 { return false }
	}

	return open == 0
}

// `x := e` directly followed by `return x` is `return e`.
fn temp_return(
	scan Scan,
	body List[UInt32],
	at Int,
	var findings List[LintFinding],
) Void {
	if at + 1 >= body.length() { return }

	ast := scan.ast
	first := body[at]
	second := body[at + 1]
	if (
		(ast.tag(first) != NK_LET and ast.tag(first) != NK_VAR)
		or ast.tag(second) != NK_RETURN
	) { return }

	value := ast.rhs(first)
	returned := ast.lhs(second)
	if returned == 0 or not is_ident(scan, returned, name_of(scan, ast.lhs(first))) { return }

	from := start_of(scan, first)
	to := last_end(scan, returned)
	begin := first_start(scan, value)
	finish := last_end(scan, value)
	if begin >= finish { return }

	expr := text_between(scan, begin, finish)
	if not balanced_line(expr) or text_between(scan, from, to).contains(
		"//"
	) { return }

	message := "Return the value directly instead of binding it first"
	findings.append(lint_fix("MSL126", from, message, from, to, f"return {expr}"))
}

// How many times `name` is assigned below `id`.
fn writes_to(scan Scan, id UInt32, name String) Int {
	var total = if scan.ast.tag(id) == NK_ASSIGN and name_of(scan, scan.ast.lhs(id)) == name { 1 } else { 0 }
	for child in children(scan.ast, id) {
		total += writes_to(scan, child, name)
	}
	return total
}

// A literal a name can be defaulted to: a number, a boolean or text without
// interpolation.
fn is_simple_literal(scan Scan, id UInt32) Bool {
	tag := scan.ast.tag(id)
	return (
		tag == NK_INT_LIT
		or tag == NK_FLOAT_LIT
		or tag == NK_BOOL_LIT
		or tag == NK_STR_LIT
	)
}

// `var x = a` then `if c { x = b }` is `x := if c { b } else { a }`.
fn default_then_reassign(
	scan Scan,
	body List[UInt32],
	at Int,
	var findings List[LintFinding],
) Void {
	if at + 1 >= body.length() { return }

	ast := scan.ast
	first := body[at]
	if ast.tag(
		first
	) != NK_VAR or ast.tag(
		body[at + 1]
	) != NK_EXPR_STMT { return }

	branch := ast.lhs(body[at + 1])
	if ast.tag(branch) != NK_IF or ast.tag(
		ast.lhs(branch)
	) == NK_LET { return }

	at_branch := ast.rhs(branch).to_int()
	then_stmts := stmts_of(scan, ast.extra[at_branch])
	if ast.extra[at_branch + 1] != 0 or then_stmts.length() != 1 { return }

	name := name_of(scan, ast.lhs(first))
	only := then_stmts[0]
	def := ast.rhs(first)
	cond := ast.lhs(branch)
	replacement := ast.rhs(only)
	if (
		ast.tag(only) != NK_ASSIGN
		or name_of(scan, ast.lhs(only)) != name
		or not is_simple_literal(scan, def)
	) { return }

	later := (at + 2..body.length()).map(i => writes_to(scan, body[i], name)).sum()
	reads := reads_of(scan, cond, name) + reads_of(scan, replacement, name)
	if later > 0 or reads > 0 { return }

	from := start_of(scan, first)
	bytes := scan.source.to_bytes()
	var to = last_end(scan, replacement).to_int()
	while (
		to < bytes.length()
		and (
			bytes[to] == 32
			or bytes[to] == 9
			or bytes[to] == 10
			or bytes[to] == 13
		)
	) {
		to += 1
	}
	if to >= bytes.length() or bytes[to] != 125 { return }

	to += 1

	end := to.to_uint32() or 0
	a := text_between(scan, first_start(scan, def), last_end(scan, def))
	c := text_between(scan, first_start(scan, cond), last_end(scan, cond))
	b := text_between(scan, first_start(scan, replacement), last_end(scan, replacement))
	if (
		text_between(scan, from, end).contains("//")
		or not balanced_line(a)
		or not balanced_line(c)
		or not balanced_line(b)
	) { return }

	message := "Write the default and the override as one `x := if c { b } else { a }`"
	findings.append(
		lint_fix(
			"MSL121",
			from,
			message,
			from,
			end,
			f"{name} := if {c} \{ {b} \} else \{ {a} \}",
		)
	)
}

// `ok()` or `ok(void)`.
fn ok_unit(scan Scan, id UInt32) Bool {
	ast := scan.ast
	if ast.tag(id) != NK_CALL or name_of(scan, ast.lhs(id)) != "ok" { return false }

	at := ast.rhs(id).to_int()
	count := ast.extra[at]
	return count == 0 or (count == 1 and ast.tag(ast.extra[at + 1]) == NK_VOID_LIT)
}

// A final `return ok(unit)` in a `Void!` function, or `return` in a `Void` one: the end
// of the body already returns it.
fn trailing_return(scan Scan, decl UInt32, var findings List[LintFinding]) Void {
	ast := scan.ast
	at := ast.rhs(decl).to_int()
	if name_of_str(scan, ast.extra[at]) != "Void" { return }

	count := ast.extra[at + 2].to_int()
	result := name_of_str(scan, ast.lhs(ast.extra[at + 5 + 2 * count])) == ""
	body := stmts_of(scan, ast.extra[at + 3 + 2 * count])
	if body.length() < 2 { return }

	last := body[body.length() - 1]
	if ast.tag(last) != NK_RETURN { return }

	value := ast.lhs(last)
	bare := value == 0 or ast.tag(value) == NK_VOID_LIT
	redundant := if bare { not result } else { result and ok_unit(scan, value) }
	if not redundant { return }

	bytes := scan.source.to_bytes()
	var from = start_of(scan, last).to_int()
	var to = if value == 0 { from + 6 } else { last_end(scan, value).to_int() }
	while from > 0 and (bytes[from - 1] == 32 or bytes[from - 1] == 9) {
		from -= 1
	}

	if to + 1 < bytes.length() and bytes[to] == 13 and bytes[to + 1] == 10 {
		to += 2
	} else if to < bytes.length() and bytes[to] == 10 {
		to += 1
	}

	line := text_between(scan, from.to_uint32() or 0, to.to_uint32() or 0)
	if line.contains("//") or from == 0 or bytes[from - 1] != 10 { return }

	message := "Drop the final return: the end of the function already returns it"
	findings.append(
		lint_fix(
			"MSL128",
			start_of(scan, last),
			message,
			from.to_uint32() or 0,
			to.to_uint32() or 0,
			"",
		)
	)
}

fn name_of_str(scan Scan, id UInt32) String => scan.ast.strings.get(id).clone()

// Every statement list below `id`.
fn lint_blocks(scan Scan, id UInt32, var findings List[LintFinding]) Void {
	if scan.ast.tag(id) == NK_BLOCK {
		body := stmts_of(scan, id)

		for at in 0..body.length() {
			accumulate_loop(scan, body, at, findings)
			temp_return(scan, body, at, findings)
			default_then_reassign(scan, body, at, findings)
			index_loop(scan, body[at], findings)
			append_all(scan, body[at], findings)
		}
	}

	for child in children(scan.ast, id) {
		lint_blocks(scan, child, findings)
	}
}

// The statement rules (MSL123 to MSL126, MSL128) of a file.
export fn lint_terse(source String) List[LintFinding] {
	var findings = List[LintFinding]()
	ast := parse(0, source)
	if not ast.diags.is_empty() { return findings }

	lexed := lex(0, source)
	var scan = Scan(
		ast,
		source.clone(),
		"",
		lexed.tokens.starts.clone(),
		lexed.tokens.ends.clone(),
		lexed.tokens.kinds.clone(),
	)

	for decl in scan.ast.decls.clone() {
		scan.enclosing = if scan.ast.tag(decl) == NK_FN_DECL {
			name_of(scan, scan.ast.lhs(decl))
		} else {
			""
		}
		if scan.ast.tag(decl) == NK_FN_DECL { trailing_return(scan, decl, findings) }
		lint_blocks(scan, decl, findings)
	}

	return findings
}
