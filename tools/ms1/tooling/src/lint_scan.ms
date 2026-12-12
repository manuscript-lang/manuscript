// What the lint rules that read the packed AST share: the scan of one file and the
// source positions of its nodes.
import (
	children, exact_end, extras from "./lint_walk.ms",
	Ast, NK_CALL_EXPR, NK_IDENT, NK_MEMBER from "@syntax/ast.ms",
	lex from "@syntax/lexer.ms",
	parse from "@syntax/parser.ms",
)

// What the rules need while walking one file.
export type Scan {
	ast Ast
	source, enclosing String
	starts, ends List[UInt32]
	kinds List[UInt8]
}

export fn name_of(scan &Scan, id UInt32) String => scan.ast.strings.get(id).clone()

// The span start of a node.
export fn start_of(scan &Scan, id UInt32) UInt32 => scan.ast.span(id).start

export fn is_ident(scan &Scan, id UInt32, name &String) Bool {
	return scan.ast.tag(id) == NK_IDENT and name_of(scan, scan.ast.lhs(id)) == name
}

// `callee.name(args)` as the call node `id`: its receiver node when `id` is a member call of `method` with `count` arguments.
export fn member_call(scan &Scan, id UInt32, method &String, count Int) UInt32 {
	ast := scan.ast
	if ast.tag(id) != NK_CALL_EXPR { return 0 }

	callee := ast.lhs(id)
	if ast.tag(callee) != NK_MEMBER or name_of(scan, ast.rhs(callee)) != method {
		return 0
	}
	if ast.extra[ast.rhs(id).to_int()].to_int() != count + 0 { return 0 }

	return ast.lhs(callee)
}

export fn stmts_of(scan &Scan, block UInt32) List[UInt32] {
	return extras(scan.ast, scan.ast.lhs(block).to_int(), scan.ast.rhs(block).to_int())
}

// The leftmost offset written in a node: a binary node's own span starts at its
// operator.
export fn first_start(scan &Scan, id UInt32) UInt32 {
	var first = start_of(scan, id)

	for child in children(scan.ast, id) {
		if child != 0 {
			at := first_start(scan, child)
			if at < first { first = at }
		}
	}

	return first
}

export fn end_of(scan &Scan, id UInt32) UInt32 => exact_end(
	scan.starts, scan.ends, scan.kinds, scan.ast.span(id).start, scan.ast.span(id).end
)

// The rightmost offset written in a node (a binary node's own span is its operator).
export fn last_end(scan &Scan, id UInt32) UInt32 {
	var last = end_of(scan, id)

	for child in children(scan.ast, id) {
		if child != 0 {
			at := last_end(scan, child)
			if at > last { last = at }
		}
	}

	return last
}

export fn text_between(scan &Scan, from, to UInt32) String {
	if from > to { return "" }
	return (
		scan.source.view_bytes().view(
			from.to_int().to_uint64_wrapping(), to.to_int().to_uint64_wrapping()
		).decode_utf8()
		or ""
	)
}

// Whether the delimiters in `text` pair up and it fits on one line.
export fn balanced_line(text &String) Bool {
	if text.contains("\n") { return false }

	var open = 0

	for b in text.to_bytes().values() {
		if b == 40 or b == 91 or b == 123 { open += 1 }
		if b == 41 or b == 93 or b == 125 { open -= 1 }
		if open < 0 { return false }
	}

	return open == 0
}

// The scan of `source` over an already-parsed `ast`, or null when `ast` has parse
// diagnostics.
export fn scan_of_ast(source &String, ast &Ast) Scan? {
	if not ast.diags.is_empty() { return null }

	lexed := lex(0, source)
	return Scan(
		ast.clone(), source.clone(), "", lexed.tokens.starts.clone(),
		lexed.tokens.ends.clone(), lexed.tokens.kinds.clone()
	)
}

// The scan of `source`, or null when it does not parse.
export fn scan_of(source &String) Scan? {
	return scan_of_ast(source, parse(0, source))
}
