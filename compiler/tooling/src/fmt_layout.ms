// Statement expression grouping and group-tree expression layout for the formatter.
// Port of src/compiler/syntax/format_group.c, format_layout.c, format_tree.c, and
// format_render.c.
import (
	FMT_FLOW_WIDTH,
	FMT_WIDTH,
	FTK_BLOCK_CLOSE,
	FTK_BLOCK_OPEN,
	FTK_COMMENT,
	FmtEdit,
	FmtTok,
	build_fmt_tokens,
	fmt_apply_edits,
	fmt_chars,
	fmt_indent_of,
	fmt_is_blank,
	fmt_is_close,
	fmt_is_open,
	fmt_is_string_kind,
	fmt_slice,
	fmt_spaces,
	fmt_split_lines,
	fmt_token_space,
	fmt_trim_end_ws from "./fmt_text.ms",
	AST_NONE,
	Ast,
	NK_ASSIGN,
	NK_ASSIGN_TARGET,
	NK_BLOCK,
	NK_CALL,
	NK_CALL_EXPR,
	NK_CONST_DECL,
	NK_EXPR_STMT,
	NK_FOR,
	NK_IF,
	NK_LAMBDA,
	NK_LET,
	NK_LIST_LIT,
	NK_MATCH,
	NK_NAMED_ARG,
	NK_RETURN,
	NK_TYPED_BIND,
	NK_UNARY,
	NK_VAR,
	NK_VOID_STMT,
	NK_WHILE from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
	TK_AND,
	TK_BANG_EQ,
	TK_COLON,
	TK_COLON_EQ,
	TK_COMMA,
	TK_DOT,
	TK_ELSE,
	TK_ENUM,
	TK_EOF,
	TK_EQ,
	TK_EQ_EQ,
	TK_FN,
	TK_GT,
	TK_GT_EQ,
	TK_IDENT,
	TK_IF,
	TK_IMPORT,
	TK_IN,
	TK_LBRACE,
	TK_LBRACKET,
	TK_LPAREN,
	TK_LT,
	TK_LT_EQ,
	TK_MINUS,
	TK_NEWLINE,
	TK_OR,
	TK_PERCENT,
	TK_PIPE,
	TK_PLUS,
	TK_QUESTION,
	TK_RBRACE,
	TK_RBRACKET,
	TK_RETURN,
	TK_RPAREN,
	TK_SLASH,
	TK_STAR,
	TK_VAR,
	TK_VOID from "@syntax/token.ms",
)

fn is_layout_token(k UInt8) Bool {
	return k == TK_NEWLINE or k == TK_EOF
}

fn is_arith(k UInt8) Bool {
	return (
		k == TK_PLUS
		or k == TK_MINUS
		or k == TK_STAR
		or k == TK_SLASH
		or k == TK_PERCENT
	)
}

fn is_comparison(k UInt8) Bool {
	return (
		k == TK_EQ_EQ
		or k == TK_BANG_EQ
		or k == TK_LT
		or k == TK_GT
		or k == TK_LT_EQ
		or k == TK_GT_EQ
	)
}

export fn is_block_lambda(ast Ast, id UInt32) Bool {
	if id == AST_NONE or ast.tag(id) != NK_LAMBDA {
		return false
	}

	body := ast.rhs(id)
	if body == AST_NONE or ast.tag(body) != NK_BLOCK {
		return false
	}

	return ast.rhs(body).to_int() > 1
}

fn is_suite_expr(ast Ast, id UInt32) Bool {
	var cur = id
	while cur != AST_NONE and ast.tag(cur) == NK_UNARY {
		cur = ast.rhs(cur)
	}
	if cur == AST_NONE {
		return false
	}

	tag := ast.tag(cur)
	return tag == NK_LAMBDA or tag == NK_MATCH or tag == NK_IF
}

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

// --- Group-tree expression layout (format_layout.c, format_tree.c, format_render.c) ---

type LayNode {
	tok FmtTok
	space Bool
	group Int?
}

type LayGroup {
	open, close FmtTok
	nodes List[LayNode]
	force, parameters, items, callee, is_list Bool
}

type Layout {
	src String
	lines List[String]
	groups List[LayGroup]
	by_open Map[Int, Int]
	by_item Map[Int, Int]
}

fn lay_is_trivia(node LayNode) Bool {
	return is_layout_token(node.tok.kind) or node.tok.kind == FTK_COMMENT
}

fn lay_tok_text(l Layout, tok FmtTok) String {
	return fmt_slice(l.src, tok.lo.to_int(), tok.hi.to_int())
}

fn lay_line_indent(l Layout, line UInt32) Int {
	idx := line.to_int() - 1
	if idx < 0 or idx >= l.lines.length() {
		return 0
	}

	return fmt_indent_of(l.lines[idx])
}

fn lay_layout_tokens(lines List[String], tokens List[FmtTok]) List[FmtTok] {
	nlines := lines.length()
	var last = List[Int]()
	var z = 0

	while z < nlines + 2 {
		last.append(0)
		z += 1
	}

	var i = 0

	while i < tokens.length() {
		t := tokens[i]
		if not is_layout_token(t.kind) and t.line.to_int() <= nlines {
			last[t.line.to_int()] = t.col.to_int() - 1 + (t.hi.to_int() - t.lo.to_int())
		}
		i += 1
	}

	var comments = List[FmtTok]()
	var offset = 0
	var row = 0

	while row < nlines {
		line := lines[row]
		llen := line.to_bytes().length()
		tail := last[row + 1]

		if tail <= llen {
			rest := fmt_slice(line, tail, llen)
			at := rest.index_of("//")

			if at != null {
				col := tail + at
				ctext := fmt_trim_end_ws(fmt_slice(line, col, llen))
				lo := (offset + col).to_uint32() or 0
				hi := (offset + col + ctext.to_bytes().length()).to_uint32() or 0
				ln := (row + 1).to_uint32() or 1
				cc := (col + 1).to_uint32() or 1
				comments.append(FmtTok(FTK_COMMENT, lo, hi, ln, cc, ln, cc))
			}
		}

		offset += llen + 1
		row += 1
	}

	var result = List[FmtTok]()
	var next = 0
	var ti = 0

	while ti < tokens.length() {
		while next < comments.length() and comments[next].lo <= tokens[ti].lo {
			result.append(comments[next].clone())
			next += 1
		}

		result.append(tokens[ti].clone())
		ti += 1
	}

	return result
}

fn lay_sequence_tree(
	var l Layout,
	tokens List[FmtTok],
	var at List[Int],
	var code List[FmtTok],
	close_kind UInt8?,
) List[LayNode] {
	var nodes = List[LayNode]()
	ntok := tokens.length()

	while at[0] < ntok and tokens[at[0]].kind != close_kind {
		tok := tokens[at[0]]
		at[0] += 1

		var space = false

		if not is_layout_token(tok.kind) and tok.kind != FTK_COMMENT {
			code.append(tok.clone())

			nc := code.length()
			space = nc > 1 and fmt_token_space(code, nc - 1)
		}

		var end_kind UInt8? = null

		if tok.kind == TK_LPAREN {
			end_kind = TK_RPAREN
		} else if tok.kind == TK_LBRACKET {
			end_kind = TK_RBRACKET
		} else if tok.kind == TK_LBRACE {
			end_kind = TK_RBRACE
		}

		var grp Int? = null

		if end_kind != null {
			var items = tok.kind != TK_LPAREN
			nc := code.length()

			if nc > 1 {
				bk := code[nc - 2].kind
				if bk == TK_IDENT or bk == TK_RPAREN or bk == TK_RBRACKET or bk == TK_FN {
					items = true
				}
			}

			children := lay_sequence_tree(l, tokens, at, code, end_kind)
			var close_tok = tok.clone()

			if at[0] < ntok {
				close_tok = tokens[at[0]].clone()
				code.append(close_tok.clone())
				at[0] += 1
			}

			var force = false
			var ci = 0

			while ci < children.length() {
				if children[ci].tok.kind == TK_NEWLINE {
					force = true
				}
				ci += 1
			}

			gid := l.groups.length()
			l.by_open[tok.lo.to_int()] = gid

			var fi = 0

			while fi < children.length() {
				if not lay_is_trivia(children[fi]) {
					l.by_item[children[fi].tok.lo.to_int()] = gid
					break
				}

				fi += 1
			}

			l.groups.append(
				LayGroup(
					tok.clone(),
					close_tok,
					children,
					force,
					false,
					items,
					items,
					false,
				)
			)
			grp = gid
		}

		nodes.append(LayNode(tok.clone(), space, grp))
	}

	return nodes
}

fn mark_param_group(var l Layout, open_offset Int) Void {
	gid := l.by_open.get(open_offset)
	if gid == null {
		return
	}

	g := l.groups[gid]
	l.groups[gid] = LayGroup(
		g.open.clone(),
		g.close.clone(),
		g.nodes.clone(),
		g.force,
		true,
		true,
		g.callee,
		g.is_list,
	)
}

fn mark_layout_flags(var l Layout, ast Ast, tokens List[FmtTok]) Void {
	// Mark fn/enum parameter groups from tokens (covers fn decls, methods, fn types,
	// enum payloads)
	var ti = 0
	ntok := tokens.length()

	while ti < ntok {
		k := tokens[ti].kind

		if k == TK_FN {
			var depth = 0
			var j = ti + 1

			while j < ntok {
				jk := tokens[j].kind

				if jk == TK_LBRACKET {
					depth += 1
				} else if jk == TK_RBRACKET and depth > 0 {
					depth -= 1
				} else if depth == 0 and jk == TK_LPAREN {
					mark_param_group(l, tokens[j].lo.to_int())
					break
				} else if (
					depth == 0
					and jk != TK_IDENT
					and jk != TK_DOT
					and jk != TK_VAR
				) {
					break
				}

				j += 1
			}
		} else if k == TK_ENUM {
			// Scan enum body for CaseName(...)
			var j = ti + 1
			while (
				j < ntok
				and tokens[j].kind != FTK_BLOCK_OPEN
				and tokens[j].kind != TK_NEWLINE
			) {
				j += 1
			}

			if j < ntok and tokens[j].kind == FTK_BLOCK_OPEN {
				var bdepth = 1
				j += 1

				while j < ntok and bdepth > 0 {
					jk := tokens[j].kind

					if jk == FTK_BLOCK_OPEN {
						bdepth += 1
					} else if jk == FTK_BLOCK_CLOSE {
						bdepth -= 1
					} else if (
						bdepth == 1
						and jk == TK_LPAREN
						and j > 0
						and tokens[j - 1].kind == TK_IDENT
						and tokens[j].lo == tokens[j - 1].hi
					) {
						mark_param_group(l, tokens[j].lo.to_int())
					}

					j += 1
				}
			}
		}

		ti += 1
	}

	// Mark AST expression flags: calls (items + block-lambda force), list literals,
	// lambdas
	n := ast.tags.length()
	var i = 1

	while i < n {
		id := i.to_uint32() or 0
		tag := ast.tag(id)

		if tag == NK_CALL or tag == NK_CALL_EXPR {
			ex := ast.rhs(id).to_int()
			argc := ast.extra[ex].to_int()

			if argc > 0 {
				arg0 := ast.extra[ex + 1]
				gid := l.by_item.get(ast.span(arg0).start.to_int())

				if gid != null {
					var force = l.groups[gid].force
					var a = 0

					while a < argc {
						var arg = ast.extra[ex + 1 + a]
						if ast.tag(arg) == NK_NAMED_ARG {
							arg = ast.rhs(arg)
						}
						if is_block_lambda(ast, arg) {
							force = true
						}
						a += 1
					}

					g := l.groups[gid]
					l.groups[gid] = LayGroup(
						g.open.clone(),
						g.close.clone(),
						g.nodes.clone(),
						force,
						g.parameters,
						true,
						g.callee,
						g.is_list,
					)
				}
			}
		} else if tag == NK_LIST_LIT {
			gid := l.by_open.get(ast.span(id).start.to_int())

			if gid != null {
				g := l.groups[gid]
				l.groups[gid] = LayGroup(
					g.open.clone(),
					g.close.clone(),
					g.nodes.clone(),
					g.force,
					g.parameters,
					g.items,
					g.callee,
					true,
				)
			}
		} else if tag == NK_LAMBDA {
			start_off := ast.span(id).start.to_int()
			mark_param_group(l, start_off)

			gid := l.by_item.get(start_off)

			if gid != null {
				g := l.groups[gid]
				l.groups[gid] = LayGroup(
					g.open.clone(),
					g.close.clone(),
					g.nodes.clone(),
					g.force,
					true,
					true,
					g.callee,
					g.is_list,
				)
			}
		}

		i += 1
	}
}

// --- Rendering helpers (src/compiler/syntax/format_render.c) ---

type FlowState {
	has_pipe Bool
	previous UInt8?
}

fn flow_step(var state FlowState, node LayNode, last_line UInt32) Bool {
	joined := (
		node.tok.kind == TK_DOT
		and last_line != 0
		and last_line != node.tok.line
		and state.has_pipe
		and state.previous != TK_PIPE
	)

	if node.group == null and node.tok.kind == TK_COMMA {
		state.previous = null
		state.has_pipe = false
	} else if not is_layout_token(node.tok.kind) and node.tok.kind != FTK_COMMENT {
		state.previous = node.tok.kind
		if node.tok.kind == TK_PIPE {
			state.has_pipe = true
		}
	}

	return joined
}

fn lay_optional_dot(nodes List[LayNode], index Int) Bool {
	return (
		nodes[index].tok.kind == TK_DOT
		and index > 0
		and nodes[index - 1].tok.kind == TK_QUESTION
	)
}

fn lay_flat(l Layout, nodes List[LayNode]) String {
	var parts = List[String]()
	var has_output = false
	var last_line UInt32 = 0
	var flow = FlowState(false, null)
	var i = 0

	while i < nodes.length() {
		node := nodes[i]
		joined := flow_step(flow, node, last_line)

		if lay_is_trivia(node) {
			i += 1
			continue
		}

		if joined {
			parts.append(" | ")
		} else if has_output and node.space {
			parts.append(" ")
		}

		gid := node.group

		if gid != null {
			g := l.groups[gid]
			last_line = g.close.line
			parts.append(lay_tok_text(l, g.open))
			parts.append(lay_flat(l, g.nodes))
			parts.append(lay_tok_text(l, g.close))
		} else {
			last_line = node.tok.line
			parts.append(lay_tok_text(l, node.tok))
		}

		has_output = true
		i += 1
	}

	return parts.join("")
}

fn lay_sep_matches(k, sep UInt8) Bool {
	if sep == TK_PLUS or sep == TK_MINUS {
		return k == TK_PLUS or k == TK_MINUS
	}
	if sep == TK_STAR or sep == TK_SLASH or sep == TK_PERCENT {
		return k == TK_STAR or k == TK_SLASH or k == TK_PERCENT
	}

	return k == sep
}

fn slice_nodes(nodes List[LayNode], lo, hi Int) List[LayNode] {
	var out = List[LayNode]()
	var i = lo

	while i < hi and i < nodes.length() {
		out.append(nodes[i].clone())
		i += 1
	}

	return out
}

fn lay_split(nodes List[LayNode], sep UInt8) List[List[LayNode]] {
	var parts = List[List[LayNode]]()
	var start = 0
	var i = 0
	n := nodes.length()

	while i < n {
		node := nodes[i]

		if (
			node.group != null
			or not lay_sep_matches(node.tok.kind, sep)
			or lay_optional_dot(nodes, i)
		) {
			i += 1
			continue
		}

		var end = i

		if sep == TK_COMMA {
			end += 1
			while (
				end < n
				and nodes[end].tok.kind == FTK_COMMENT
				and nodes[end].tok.line == node.tok.line
			) {
				end += 1
			}
		}

		if end > start {
			parts.append(slice_nodes(nodes, start, end))
		}
		start = end
		i += 1
	}

	if start < n {
		parts.append(slice_nodes(nodes, start, n))
	}
	return parts
}

fn lay_simple_items(parts List[List[LayNode]]) Bool {
	if parts.length() <= 1 {
		return false
	}

	var p = 0

	while p < parts.length() {
		var values = 0
		var i = 0

		while i < parts[p].length() {
			node := parts[p][i]

			if is_layout_token(node.tok.kind) or node.tok.kind == TK_COMMA {
				i += 1
				continue
			}

			if node.group != null or node.tok.kind == FTK_COMMENT {
				return false
			}

			values += 1
			i += 1
		}

		if values != 1 {
			return false
		}

		p += 1
	}

	return true
}

fn lay_signature_tail(tail String) String {
	bs := tail.to_bytes()
	var depth = 0
	var i = 0

	while i < bs.length() {
		b := bs[i]

		if b == 40 or b == 91 or b == 123 {
			depth += 1
		} else if b == 41 or b == 93 or b == 125 {
			if depth == 0 {
				return fmt_slice(tail, 0, i)
			}

			depth -= 1
		} else if (b == 58 or b == 44) and depth == 0 {
			return fmt_slice(tail, 0, i)
		}

		i += 1
	}

	return tail.clone()
}

fn lay_trim_trailing_comma(nodes List[LayNode]) List[LayNode] {
	var last = nodes.length() - 1
	while last >= 0 and is_layout_token(nodes[last].tok.kind) {
		last -= 1
	}
	if last < 0 or nodes[last].group != null or nodes[last].tok.kind != TK_COMMA {
		return nodes.clone()
	}

	var i = 0

	while i < nodes.length() {
		if nodes[i].tok.kind == FTK_COMMENT {
			return nodes.clone()
		}

		i += 1
	}

	return slice_nodes(nodes, 0, last)
}

fn lay_precedence(nodes List[LayNode], index Int) Int? {
	k := nodes[index].tok.kind
	if k == TK_PIPE { return 0 }
	if k == TK_OR { return 1 }
	if k == TK_AND { return 2 }
	if is_comparison(k) { return 3 }
	if k == TK_PLUS or k == TK_MINUS { return 4 }
	if k == TK_STAR or k == TK_SLASH or k == TK_PERCENT { return 5 }

	if k == TK_DOT {
		if lay_optional_dot(nodes, index) {
			return null
		}
		return 6
	}

	return null
}

type OpPick {
	count Int
	kind UInt8?
}

fn lay_layout_operators(nodes List[LayNode]) OpPick {
	var selected UInt8? = null
	var level = 7
	var count = 0
	var i = 0

	while i < nodes.length() {
		node := nodes[i]
		if node.tok.kind == TK_NEWLINE or node.tok.kind == TK_FN {
			return OpPick(0, null)
		}

		if node.group != null {
			i += 1
			continue
		}

		p := lay_precedence(nodes, i)

		if p != null {
			if p < level {
				selected = node.tok.kind
				level = p
				count = 1
			} else if p == level {
				count += 1
			}
		}

		i += 1
	}

	return OpPick(count, selected)
}

fn lay_has_comment(nodes List[LayNode]) Bool {
	var i = 0

	while i < nodes.length() {
		if nodes[i].tok.kind == FTK_COMMENT {
			return true
		}

		i += 1
	}

	return false
}

fn lay_following_width(l Layout, nodes List[LayNode], from Int, clause Bool) Int {
	var tail = List[LayNode]()
	var i = from

	while i < nodes.length() {
		next := nodes[i]
		if (
			next.tok.kind == TK_NEWLINE
			or next.tok.kind == FTK_COMMENT
			or (clause and next.tok.kind == TK_COLON)
		) {
			break
		}

		next_gid := next.group

		if next_gid != null {
			ng := l.groups[next_gid]

			if not ng.nodes.is_empty() and not (clause and ng.nodes.length() <= 2) {
				tail.append(LayNode(next.tok.clone(), next.space, null))
				break
			}
		}

		tail.append(next.clone())
		i += 1
	}

	var following = fmt_chars(lay_flat(l, tail))
	if not tail.is_empty() and tail[0].space {
		following += 1
	}
	return following
}

fn lay_suffix_width(l Layout, g LayGroup, following Int) Int {
	if not g.parameters {
		return following
	}

	idx := g.close.line.to_int() - 1
	if idx < 0 or idx >= l.lines.length() {
		return 0
	}

	line := l.lines[idx]
	from := g.close.col.to_int() - 1 + (g.close.hi.to_int() - g.close.lo.to_int())
	llen := line.to_bytes().length()
	if from > llen {
		return 0
	}

	return fmt_chars(lay_signature_tail(fmt_slice(line, from, llen)))
}

fn lay_packed(l Layout, g LayGroup, parts List[List[LayNode]], indent Int) String {
	var out = List[String]()
	out.append(lay_tok_text(l, g.open))

	var column = 0
	var i = 0

	while i < parts.length() {
		text := lay_flat(l, parts[i])
		width := fmt_chars(text)

		if column == 0 or column + 1 + width > FMT_WIDTH {
			out.append("\n")
			out.append(fmt_spaces(indent + 4))
			column = indent + 4
		} else {
			out.append(" ")
			column += 1
		}

		out.append(text)
		column += width
		i += 1
	}

	out.append("\n")
	out.append(fmt_spaces(indent))
	out.append(lay_tok_text(l, g.close))
	return out.join("")
}

fn lay_item(l Layout, nodes List[LayNode], indent Int) String {
	pick := lay_layout_operators(nodes)
	if pick.kind == null {
		return lay_sequence(l, nodes, indent, indent, true)
	}

	rendered := lay_sequence(l, nodes, indent, indent, true)
	lines := fmt_split_lines(rendered)
	var long_line = false
	var i = 0

	while i < lines.length() {
		if fmt_chars(lines[i]) > FMT_WIDTH {
			long_line = true
			break
		}

		i += 1
	}

	bk := pick.kind
	if bk == null or not long_line {
		return rendered
	}
	if (bk == TK_DOT and pick.count < 2) or is_comparison(bk) {
		return rendered
	}

	parts := lay_split(nodes, bk)
	var out = List[String]()
	var p = 0

	while p < parts.length() {
		if p > 0 {
			out.append("\n")
		}
		out.append(lay_sequence(l, parts[p], indent, indent, true))
		p += 1
	}

	return out.join("")
}

fn lay_group_items(
	l Layout,
	g LayGroup,
	nodes List[LayNode],
	parts List[List[LayNode]],
	trailing_in Bool,
	indent Int,
) String {
	var trailing = trailing_in
	var ni = 0

	while ni < nodes.length() {
		if nodes[ni].tok.kind == FTK_COMMENT or nodes[ni].tok.kind == TK_FN {
			trailing = false
		}
		ni += 1
	}

	var out = List[String]()
	var i = 0
	nparts := parts.length()

	while i < nparts {
		item_str := lay_item(l, parts[i], indent + 4)

		if not item_str.is_empty() {
			out.append("\n")
			out.append(item_str)

			if trailing and i + 1 == nparts {
				var has_layout = false
				var k = 0

				while k < parts[i].length() {
					if is_layout_token(parts[i][k].tok.kind) {
						has_layout = true
					}
					k += 1
				}

				if not has_layout {
					out.append(",")
				}
			}
		}

		i += 1
	}

	out.append("\n")
	out.append(fmt_spaces(indent))
	out.append(lay_tok_text(l, g.close))
	return out.join("")
}

fn lay_group(l Layout, gid, indent, column, following Int) String {
	g := l.groups[gid]
	nodes := lay_trim_trailing_comma(g.nodes)
	open_text := lay_tok_text(l, g.open)
	close_text := lay_tok_text(l, g.close)
	flat := open_text + lay_flat(l, nodes) + close_text
	suffix := lay_suffix_width(l, g, following)
	var force = g.force or column + fmt_chars(flat) + suffix > FMT_WIDTH
	pick := lay_layout_operators(nodes)
	var breaker = pick.kind
	if g.items or (breaker == TK_DOT and pick.count < 2) {
		breaker = null
	}

	picked := breaker
	if picked != null and is_comparison(picked) {
		breaker = null
	}

	var pipes = 0
	var pi = 0

	while pi < nodes.length() {
		if nodes[pi].group == null and nodes[pi].tok.kind == TK_PIPE {
			pipes += 1
		}
		pi += 1
	}

	flow := (
		not g.callee
		and not g.parameters
		and g.open.kind == TK_LPAREN
		and pipes >= 2
		and column + fmt_chars(flat) > FMT_FLOW_WIDTH
	)
	if flow {
		breaker = TK_PIPE
	}
	if flow or lay_has_comment(nodes) {
		force = true
	}

	split_kind := breaker
	var parts = lay_split(nodes, TK_COMMA)
	if parts.is_empty() {
		return flat
	}

	comma_separated := parts.length() > 1

	if not force {
		trial := lay_sequence(
			l,
			nodes,
			indent,
			column + (g.open.hi.to_int() - g.open.lo.to_int()),
			false,
		)
		if not trial.contains("\n") {
			return open_text + trial + close_text
		}

		force = true
	}

	if force and parts.length() == 1 and split_kind != null {
		parts = lay_split(nodes, split_kind)
	}
	if g.is_list and not g.force and lay_simple_items(parts) {
		return lay_packed(l, g, parts, indent)
	}

	var out = List[String]()
	out.append(open_text)

	if (
		not nodes.is_empty()
		and nodes[0].tok.kind == FTK_COMMENT
		and nodes[0].tok.line == g.open.line
	) {
		out.append("  ")
		out.append(lay_tok_text(l, nodes[0].tok))

		remaining := slice_nodes(nodes, 1, nodes.length())
		parts = lay_split(remaining, TK_COMMA)
		if parts.length() == 1 and split_kind != null {
			parts = lay_split(remaining, split_kind)
		}
	}

	trailing := (
		comma_separated
		and not flow
		and (g.items or g.parameters or g.is_list)
		and (g.open.kind == TK_LPAREN or g.open.kind == TK_LBRACKET)
	)
	out.append(lay_group_items(l, g, nodes, parts, trailing, indent))
	return out.join("")
}

fn measure_tail_col(text String, cur_col Int) Int {
	nl := text.last_index_of("\n")
	if nl != null {
		return fmt_chars(fmt_slice(text, nl + 1, text.to_bytes().length()))
	}

	return cur_col + fmt_chars(text)
}

fn measure_tail_indent(text String, cur_indent Int) Int {
	nl := text.last_index_of("\n")
	if nl != null {
		return fmt_indent_of(fmt_slice(text, nl + 1, text.to_bytes().length()))
	}

	return cur_indent
}

fn lay_sequence(
	l Layout,
	nodes List[LayNode],
	indent,
	start_col Int,
	prefix Bool,
) String {
	var out = List[String]()
	var empty = true
	var col = start_col
	var line_indent = indent
	var first_indent = 0
	var fi = 0

	while fi < nodes.length() {
		if not lay_is_trivia(nodes[fi]) {
			first_indent = lay_line_indent(l, nodes[fi].tok.line)
			break
		}

		fi += 1
	}

	var pending = false
	var suite = false
	var last_line UInt32 = 0
	var flow = FlowState(false, null)
	var idx = 0

	while idx < nodes.length() {
		node := nodes[idx]
		joined := flow_step(flow, node, last_line)

		if is_layout_token(node.tok.kind) {
			if node.tok.kind == TK_NEWLINE {
				pending = true
				suite = true
			}

			idx += 1
			continue
		}

		is_comment := node.tok.kind == FTK_COMMENT
		if is_comment and last_line != node.tok.line and not empty {
			pending = true
		}
		if (
			not empty
			and not pending
			and not suite
			and last_line != 0
			and last_line != node.tok.line
		) {
			first_indent = lay_line_indent(l, node.tok.line)
		}

		if empty or pending {
			if not empty {
				out.append("\n")
				col = 0
				line_indent = 0

				var ln = last_line.to_int() + 1

				while ln < node.tok.line.to_int() {
					if (
						ln >= 1
						and ln <= l.lines.length()
						and fmt_is_blank(l.lines[ln - 1])
					) {
						out.append("\n")
						break
					}

					ln += 1
				}
			}

			line_indent = indent

			if suite {
				shifted := indent + lay_line_indent(l, node.tok.line) - first_indent
				line_indent = if shifted > 0 { shifted } else { 0 }
			}

			if prefix or not empty {
				sp := fmt_spaces(line_indent)
				col = measure_tail_col(sp, col)
				out.append(sp)
			}
		} else if is_comment {
			out.append("  ")
			col += 2
		} else if joined {
			out.append(" | ")
			col += 3
		} else if node.space {
			out.append(" ")
			col += 1
		}

		gid := node.group

		if gid != null {
			following := lay_following_width(l, nodes, idx + 1, false)
			rendered := lay_group(l, gid, line_indent, col, following)
			col = measure_tail_col(rendered, col)
			line_indent = measure_tail_indent(rendered, line_indent)
			out.append(rendered)
			last_line = l.groups[gid].close.line
		} else {
			txt := lay_tok_text(l, node.tok)
			col = measure_tail_col(txt, col)
			line_indent = measure_tail_indent(txt, line_indent)
			out.append(txt)
			last_line = node.tok.line
		}

		empty = false
		pending = is_comment
		idx += 1
	}

	return out.join("")
}

fn lay_is_import_clauses(l Layout, nodes List[LayNode], index Int, g LayGroup) Bool {
	if g.open.kind != TK_LPAREN or index < 1 or nodes[index - 1].tok.kind != TK_IMPORT {
		return false
	}

	var k = 0

	while k < g.nodes.length() {
		if g.nodes[k].tok.kind == TK_IDENT and lay_tok_text(l, g.nodes[k].tok) == "from" {
			return true
		}

		k += 1
	}

	return false
}

fn lay_group_following(
	l Layout,
	text String,
	nodes List[LayNode],
	index Int,
	g LayGroup,
) Int {
	if g.open.kind != TK_LPAREN {
		return 0
	}
	if (
		index >= 2
		and nodes[index - 1].tok.kind == TK_IDENT
		and nodes[index - 2].tok.kind == TK_DOT
	) {
		return lay_following_width(l, nodes, index + 1, true)
	}

	if index >= 1 and nodes[index - 1].tok.kind == TK_IMPORT {
		rest := fmt_slice(text, g.close.hi.to_int(), text.to_bytes().length())
		nl := rest.index_of("\n")
		if nl == null {
			return fmt_chars(rest)
		}

		return fmt_chars(fmt_slice(rest, 0, nl))
	}

	return 0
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
			line = fmt_slice(acc, nl + 1, acc.to_bytes().length())
		}

		fol := lay_group_following(l, grouped, nodes, idx, g)
		acc += lay_group(l, gid, fmt_indent_of(line), fmt_chars(line), fol)
		offset = g.close.hi.to_int()
		idx += 1
	}

	acc += fmt_slice(grouped, offset, grouped.to_bytes().length())
	return acc
}
