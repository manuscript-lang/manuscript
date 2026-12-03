// Statement expression grouping and group-tree expression layout for the formatter.
// Port of src/compiler/syntax/format_group.c, format_layout.c, format_tree.c, and
// format_render.c.
import (
	LayGroup,
	Layout,
	is_arith,
	is_comparison,
	is_layout_token,
	is_suite_expr from "./fmt_layout_base.ms",
	lay_group, lay_group_following, lay_is_import_clauses from "./fmt_render.ms",
	fmt_token_space from "./fmt_spacing.ms",
	FMT_FLOW_WIDTH,
	FMT_WIDTH,
	FTK_BLOCK_CLOSE,
	FTK_BLOCK_OPEN,
	FmtEdit,
	FmtTok,
	build_fmt_tokens,
	fmt_apply_edits,
	fmt_chars,
	fmt_indent_of,
	fmt_is_close,
	fmt_is_open,
	fmt_is_string_kind,
	fmt_slice,
	fmt_split_lines from "./fmt_text.ms",
	lay_layout_tokens, lay_sequence_tree, mark_layout_flags from "./fmt_tree.ms",
	AST_NONE,
	Ast,
	NK_ASSIGN,
	NK_ASSIGN_TARGET,
	NK_CONST_DECL,
	NK_EXPR_STMT,
	NK_FOR,
	NK_IF,
	NK_LET,
	NK_RETURN,
	NK_TYPED_BIND,
	NK_VAR,
	NK_VOID_STMT,
	NK_WHILE from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
	TK_AND,
	TK_COLON,
	TK_COLON_EQ,
	TK_DOT,
	TK_ELSE,
	TK_EOF,
	TK_EQ,
	TK_FN,
	TK_IF,
	TK_IN,
	TK_LPAREN,
	TK_NEWLINE,
	TK_OR,
	TK_PIPE,
	TK_RETURN,
	TK_VOID from "@syntax/token.ms",
)

// --- Statement grouping (src/compiler/syntax/format_group.c) ---

type InsertOp {
	offset, order Int
	is_close Bool
	text String
}

type CallSpan {
	open, close Int
}

type WrapScan {
	end, booleans, dots, operators, pipes Int
	calls List[CallSpan]
	wrappable Bool
}

fn match_delimiter_pairs(tokens List[FmtTok]) List[Int?] {
	n := tokens.length()
	var pairs = List[Int?]()
	var z = 0

	while z < n {
		pairs.append(null)
		z += 1
	}

	var stack = List[Int]()
	var i = 0

	while i < n {
		k := tokens[i].kind

		if fmt_is_open(k) {
			stack.append(i)
		} else if fmt_is_close(k) and not stack.is_empty() {
			top := stack[stack.length() - 1]
			stack.pop()
			pairs[top] = i
		}

		i += 1
	}

	return pairs
}

fn group_start_of(tokens List[FmtTok], offset Int) Int? {
	var lo = 0
	var hi = tokens.length()

	while lo < hi {
		mid := (lo + hi) / 2

		if tokens[mid].lo.to_int() <= offset {
			lo = mid + 1
		} else {
			hi = mid
		}
	}

	if lo == 0 or tokens[lo - 1].lo.to_int() != offset {
		return null
	}

	return lo - 1
}

fn group_flat_text(src String, tokens List[FmtTok], from, to Int) String {
	var parts = List[String]()
	var code = List[FmtTok]()
	var i = from

	while i < to {
		t := tokens[i]

		if is_layout_token(t.kind) {
			i += 1
			continue
		}

		code.append(t.clone())

		n := code.length()
		if n > 1 and fmt_token_space(code, n - 1) {
			parts.append(" ")
		}
		parts.append(fmt_slice(src, t.lo.to_int(), t.hi.to_int()))
		i += 1
	}

	return parts.join("")
}

fn group_unwrap_chain(
	src String,
	tokens List[FmtTok],
	pairs List[Int?],
	start Int,
	var remove List[FmtEdit],
) Void {
	close := pairs[start]
	if close == null or tokens[start].kind != TK_LPAREN {
		return
	}

	if start > 0 {
		pk := tokens[start - 1].kind
		ok_prev := (
			pk == TK_EQ
			or pk == TK_COLON_EQ
			or pk == TK_RETURN
			or pk == TK_NEWLINE
			or pk == FTK_BLOCK_OPEN
			or pk == FTK_BLOCK_CLOSE
		)
		if not ok_prev {
			return
		}
	}

	if close + 1 < tokens.length() {
		nk := tokens[close + 1].kind
		ok_next := (
			nk == TK_NEWLINE
			or nk == FTK_BLOCK_CLOSE
			or nk == TK_COLON
			or nk == TK_EOF
		)
		if not ok_next {
			return
		}
	}

	var depth = 0
	var dots = 0
	var i = start + 1

	while i < close {
		k := tokens[i].kind

		if fmt_is_open(k) {
			depth += 1
		} else if fmt_is_close(k) {
			depth -= 1
		} else if k == TK_DOT and depth == 0 {
			dots += 1
		} else if (
			k == TK_NEWLINE
			or k == FTK_BLOCK_OPEN
			or k == FTK_BLOCK_CLOSE
			or k == TK_FN
			or k == TK_IF
			or k == TK_ELSE
		) {
			return
		} else if (
			depth == 0
			and (
				k == TK_PIPE
				or k == TK_AND
				or k == TK_OR
				or is_comparison(k)
				or is_arith(k)
			)
		) {
			return
		}

		i += 1
	}

	inner := fmt_slice(src, tokens[start].hi.to_int(), tokens[close].lo.to_int())
	if (
		dots >= 1
		and not inner.contains("//")
		and not inner.contains("/*")
		and tokens[start + 1].kind != TK_DOT
	) {
		remove.append(
			FmtEdit(
				tokens[start].lo.to_int(),
				tokens[close].hi.to_int(),
				group_flat_text(src, tokens, start + 1, close),
			)
		)
	}
}

fn group_scan(
	tokens List[FmtTok],
	pairs List[Int?],
	start,
	limit Int,
	var inserts List[InsertOp],
) WrapScan {
	var end = start
	var booleans = 0
	var dots = 0
	var operators = 0
	var pipes = 0
	var calls = List[CallSpan]()
	ntok := tokens.length()

	while end < ntok and tokens[end].lo.to_int() < limit {
		at := end
		close := pairs[at]

		if close != null {
			if tokens[at].kind == TK_LPAREN and close > at + 3 {
				calls.append(CallSpan(at, close))
			}
			end = close + 1
			continue
		}

		k := tokens[at].kind
		if is_layout_token(k) {
			return WrapScan(end, booleans, dots, operators, pipes, calls, false)
		}

		if k == TK_AND or k == TK_OR {
			booleans += 1
		} else if k == TK_DOT {
			if (
				pipes > 0
				and at > start
				and tokens[at].line != tokens[at - 1].line
				and tokens[at - 1].kind != TK_PIPE
			) {
				inserts.append(
					InsertOp(
						tokens[at].lo.to_int(),
						inserts.length(),
						false,
						"| ",
					)
				)
				pipes += 1
			}

			dots += 1
		} else if k == TK_PIPE {
			pipes += 1
		} else if is_arith(k) or is_comparison(k) {
			operators += 1
		}

		end += 1
	}

	return WrapScan(end, booleans, dots, operators, pipes, calls, true)
}

fn group_hugs(tokens List[FmtTok], start, column Int, calls List[CallSpan]) Bool {
	var c = 0

	while c < calls.length() {
		var head = column
		var code = List[FmtTok]()
		var i = start

		while i <= calls[c].open {
			if is_layout_token(tokens[i].kind) {
				i += 1
				continue
			}

			code.append(tokens[i].clone())

			n := code.length()
			if n > 1 and fmt_token_space(code, n - 1) {
				head += 1
			}
			head += tokens[i].hi.to_int() - tokens[i].lo.to_int()
			i += 1
		}

		if head <= FMT_WIDTH {
			return true
		}

		c += 1
	}

	return false
}

fn group_wrap(
	src String,
	tokens List[FmtTok],
	pairs List[Int?],
	start,
	limit Int,
	var inserts List[InsertOp],
) Void {
	if start < 0 or start >= tokens.length() {
		return
	}

	scan := group_scan(tokens, pairs, start, limit, inserts)
	if not scan.wrappable or scan.end == start {
		return
	}

	end := scan.end
	ops := scan.booleans + scan.operators + scan.pipes
	flat := group_flat_text(src, tokens, start, end)
	column := tokens[start].col.to_int() - 1
	var width = column + fmt_chars(flat)
	if end < tokens.length() and tokens[end].kind == TK_COLON {
		width += 1
	}

	hugs := ops == 0 and group_hugs(tokens, start, column, scan.calls)
	should_wrap := (
		(scan.pipes >= 2 and width > FMT_FLOW_WIDTH)
		or (width > FMT_WIDTH and not hugs and (ops > 0 or scan.dots >= 2))
	)

	if should_wrap {
		inserts.append(
			InsertOp(
				tokens[start].lo.to_int(),
				inserts.length(),
				false,
				"(",
			)
		)
		inserts.append(
			InsertOp(
				tokens[end - 1].hi.to_int(),
				inserts.length(),
				true,
				")",
			)
		)
	}
}

fn group_value_start(
	tokens List[FmtTok],
	pairs List[Int?],
	tag UInt8,
	start,
	end_offset Int,
) Int {
	var at = start
	ntok := tokens.length()

	if tag == NK_IF {
		at += 1
		return at
	}

	if tag == NK_WHILE {
		return at + 1
	}

	if tag == NK_RETURN {
		if at < ntok and tokens[at].kind == TK_RETURN {
			return at + 1
		}
		return at
	}

	if tag == NK_VOID_STMT {
		if at < ntok and tokens[at].kind == TK_VOID {
			return at + 1
		}
		return at
	}

	if (
		tag == NK_LET
		or tag == NK_VAR
		or tag == NK_TYPED_BIND
		or tag == NK_ASSIGN
		or tag == NK_ASSIGN_TARGET
	) {
		while (
			at < ntok
			and tokens[at].lo.to_int() < end_offset
			and tokens[at].kind != TK_EQ
			and tokens[at].kind != TK_COLON_EQ
		) {
			p := pairs[at]
			if p != null {
				at = p
			}
			at += 1
		}

		if at < ntok and (tokens[at].kind == TK_EQ or tokens[at].kind == TK_COLON_EQ) {
			return at + 1
		}

		return start
	}

	if tag == NK_FOR {
		while (
			at < ntok
			and tokens[at].lo.to_int() < end_offset
			and tokens[at].kind != TK_IN
		) {
			p := pairs[at]
			if p != null {
				at = p
			}
			at += 1
		}

		if at < ntok and tokens[at].kind == TK_IN {
			return at + 1
		}

		return start
	}

	return at
}

fn stmt_value_node(ast Ast, id UInt32) UInt32 {
	tag := ast.tag(id)
	if tag == NK_LET or tag == NK_VAR or tag == NK_ASSIGN or tag == NK_ASSIGN_TARGET {
		return ast.rhs(id)
	}
	if tag == NK_TYPED_BIND {
		return ast.extra[ast.rhs(id).to_int() + 2]
	}
	if (
		tag == NK_RETURN
		or tag == NK_EXPR_STMT
		or tag == NK_VOID_STMT
		or tag == NK_IF
		or tag == NK_WHILE
	) {
		return ast.lhs(id)
	}
	if tag == NK_FOR {
		return ast.extra[ast.rhs(id).to_int()]
	}

	return AST_NONE
}

fn apply_group_inserts(src String, inserts List[InsertOp]) String {
	if inserts.is_empty() {
		return src.clone()
	}

	var ops = List[InsertOp]()
	var i = 0

	while i < inserts.length() {
		op := inserts[i]
		ops.append(InsertOp(op.offset, op.order, op.is_close, op.text.clone()))
		i += 1
	}

	var k = 1

	while k < ops.length() {
		cur := InsertOp(
			ops[k].offset,
			ops[k].order,
			ops[k].is_close,
			ops[k].text.clone(),
		)
		var j = k

		while (
			j > 0
			and (
				ops[j - 1].offset > cur.offset
				or (
					ops[j - 1].offset == cur.offset
					and ops[j - 1].order > cur.order
				)
			)
		) {
			ops[j] = InsertOp(
				ops[j - 1].offset,
				ops[j - 1].order,
				ops[j - 1].is_close,
				ops[j - 1].text.clone(),
			)
			j -= 1
		}

		ops[j] = cur
		k += 1
	}

	var edits = List[FmtEdit]()
	var idx = 0
	n := ops.length()

	while idx < n {
		var end = idx
		var parts = List[String]()

		while end < n and ops[end].offset == ops[idx].offset {
			if ops[end].is_close {
				parts.append(ops[end].text.clone())
			}
			end += 1
		}

		var m = idx

		while m < end {
			if not ops[m].is_close {
				parts.append(ops[m].text.clone())
			}
			m += 1
		}

		edits.append(FmtEdit(ops[idx].offset, ops[idx].offset, parts.join("")))
		idx = end
	}

	return fmt_apply_edits(src, edits)
}

export fn fmt_group_statement_expressions(src String, strip Bool) String? {
	ast := parse(0, src)
	if not ast.diags.is_empty() {
		return null
	}

	lexed := build_fmt_tokens(src)
	if not lexed.ok {
		return null
	}

	tokens := lexed.tokens
	pairs := match_delimiter_pairs(tokens)
	var remove = List[FmtEdit]()
	var inserts = List[InsertOp]()

	if strip {
		var s = 0

		while s < tokens.length() {
			group_unwrap_chain(src, tokens, pairs, s, remove)
			s += 1
		}

		return fmt_apply_edits(src, remove)
	}

	// Scan all statements and top-level const decls
	n := ast.tags.length()
	var i = 1

	while i < n {
		id := i.to_uint32() or 0
		tag := ast.tag(id)

		if tag == NK_CONST_DECL {
			init := ast.extra[ast.rhs(id).to_int() + 2]

			if init != AST_NONE and not is_suite_expr(ast, init) {
				start := group_start_of(tokens, ast.span(init).start.to_int())
				if start != null {
					group_wrap(
						src,
						tokens,
						pairs,
						start,
						ast.span(init).end.to_int(),
						inserts,
					)
				}
			}

			i += 1
			continue
		}

		val := stmt_value_node(ast, id)

		if val != AST_NONE and not is_suite_expr(ast, val) {
			start := group_start_of(tokens, ast.span(id).start.to_int())
			inline_in_block := (
				start != null
				and (
					start > 0
					and tokens[start - 1].kind == FTK_BLOCK_OPEN
					and tokens[start - 1].line == tokens[start].line
				)
			)

			if (
				start != null
				and not inline_in_block
				and not fmt_is_string_kind(tokens[start].kind)
				and tokens[start].kind != TK_FN
			) {
				val_start := group_value_start(
					tokens,
					pairs,
					tag,
					start,
					ast.span(val).end.to_int(),
				)
				group_wrap(
					src,
					tokens,
					pairs,
					val_start,
					ast.span(val).end.to_int(),
					inserts,
				)
			}
		}

		i += 1
	}

	return apply_group_inserts(src, inserts)
}

export fn fmt_expression_layout(source String) String? {
	stripped := fmt_group_statement_expressions(source, true)
	if stripped == null {
		return null
	}

	grouped := fmt_group_statement_expressions(stripped, false)
	if grouped == null {
		return null
	}

	ast := parse(0, grouped)
	if not ast.diags.is_empty() {
		return null
	}

	lexed := build_fmt_tokens(grouped)
	if not lexed.ok {
		return null
	}

	lines := fmt_split_lines(grouped)
	var l = Layout(
		grouped.clone(),
		lines,
		List[LayGroup](),
		Map[Int, Int](),
		Map[Int, Int](),
	)
	with_comments := lay_layout_tokens(l.lines, lexed.tokens)
	var at = [0]
	var code = List[FmtTok]()
	nodes := lay_sequence_tree(l, with_comments, at, code, null)
	mark_layout_flags(l, ast, lexed.tokens)

	var acc = ""
	var offset = 0
	var idx = 0

	while idx < nodes.length() {
		gid := nodes[idx].group

		if gid == null {
			idx += 1
			continue
		}

		g := l.groups[gid]

		if (
			lay_is_import_clauses(l, nodes, idx, g)
			or fmt_slice(
				grouped,
				g.open.lo.to_int(),
				g.close.hi.to_int(),
			).contains("/*")
		) {
			idx += 1
			continue
		}

		acc += fmt_slice(grouped, offset, g.open.lo.to_int())

		nl := acc.last_index_of("\n")
		var line = acc.clone()
		if nl != null {
			line = fmt_slice(acc, nl + 1, acc.length())
		}

		fol := lay_group_following(l, grouped, nodes, idx, g)
		acc += lay_group(l, gid, fmt_indent_of(line), fmt_chars(line), fol)
		offset = g.close.hi.to_int()
		idx += 1
	}

	acc += fmt_slice(grouped, offset, grouped.length())
	return acc
}
