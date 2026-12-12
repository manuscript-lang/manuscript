// Builds the group tree the formatter lays out.
import (
	LayGroup,
	LayNode,
	Layout,
	is_block_lambda,
	is_layout_token,
	lay_is_trivia from "./fmt_layout_base.ms",
	fmt_token_space from "./fmt_spacing.ms",
	FTK_BLOCK_CLOSE,
	FTK_BLOCK_OPEN,
	FTK_COMMENT,
	FmtTok,
	fmt_slice,
	fmt_trim_end_ws from "./fmt_text.ms",
	Ast,
	NK_CALL,
	NK_CALL_EXPR,
	NK_LAMBDA,
	NK_LIST_LIT,
	NK_NAMED_ARG from "@syntax/ast.ms",
	TK_DOT,
	TK_ENUM,
	TK_FN,
	TK_IDENT,
	TK_LBRACE,
	TK_LBRACKET,
	TK_LPAREN,
	TK_NEWLINE,
	TK_RBRACE,
	TK_RBRACKET,
	TK_RPAREN,
	TK_VAR from "@syntax/token.ms",
)

export fn lay_layout_tokens(lines &List[String], tokens &List[FmtTok]) List[FmtTok] {
	nlines := lines.length()
	var last = List[Int]()
	var z = 0

	while z < (nlines + 2).to_int_wrapping() {
		last.append(0)
		z += 1
	}

	var i = 0

	while i < tokens.length().to_int_wrapping() {
		t := tokens[i]
		if not is_layout_token(t.kind) and t.line.to_int() <= nlines.to_int_wrapping() {
			last[t.line.to_int().to_uint64_wrapping()] = (
				t.col.to_int() - 1 + (t.hi.to_int() - t.lo.to_int())
			)
		}
		i += 1
	}

	var comments = List[FmtTok]()
	var offset = 0
	var row = 0

	while row < nlines.to_int_wrapping() {
		line := lines[row]
		llen := line.length()
		tail := last[row + 1]

		if tail <= llen.to_int_wrapping() {
			rest := fmt_slice(line, tail, llen.to_int_wrapping())
			at := rest.index_of("//")

			if at != null {
				col := tail + at.to_int_wrapping()
				ctext := fmt_trim_end_ws(fmt_slice(line, col, llen.to_int_wrapping()))
				lo := (offset + col).to_uint32() or 0
				hi := (offset + col + ctext.length().to_int_wrapping()).to_uint32() or 0
				ln := (row + 1).to_uint32() or 1
				cc := (col + 1).to_uint32() or 1
				comments.append(FmtTok(FTK_COMMENT, lo, hi, ln, cc, ln, cc))
			}
		}

		offset += (llen + 1).to_int_wrapping()
		row += 1
	}

	var result = List[FmtTok]()
	var next = 0
	var ti = 0

	while ti < tokens.length().to_int_wrapping() {
		while (
			next < comments.length().to_int_wrapping()
			and comments[next].lo <= tokens[ti].lo
		) {
			result.append(comments[next].clone())
			next += 1
		}

		result.append(tokens[ti].clone())
		ti += 1
	}

	return result
}

export fn lay_sequence_tree(
	var l &Layout, tokens &List[FmtTok], var at &List[Int], var code &List[FmtTok],
	close_kind UInt8?
) List[LayNode] {
	var nodes = List[LayNode]()
	ntok := tokens.length()

	while at[0] < ntok.to_int_wrapping() and tokens[at[0]].kind != close_kind {
		tok := tokens[at[0]]
		at[0] += 1

		var space = false

		if not is_layout_token(tok.kind) and tok.kind != FTK_COMMENT {
			code.append(tok.clone())

			nc := code.length()
			space = nc > 1 and fmt_token_space(code, (nc - 1).to_int_wrapping())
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

			if at[0] < ntok.to_int_wrapping() {
				close_tok = tokens[at[0]].clone()
				code.append(close_tok.clone())
				at[0] += 1
			}

			var force = false
			var ci = 0

			while ci < children.length().to_int_wrapping() {
				if children[ci].tok.kind == TK_NEWLINE {
					force = true
				}
				ci += 1
			}

			gid := l.groups.length()
			l.by_open[tok.lo.to_int()] = gid.to_int_wrapping()

			var fi = 0

			while fi < children.length().to_int_wrapping() {
				if not lay_is_trivia(children[fi]) {
					l.by_item[children[fi].tok.lo.to_int()] = gid.to_int_wrapping()
					break
				}

				fi += 1
			}

			l.groups.append(LayGroup(
				tok.clone(), close_tok, children, force, false, items, items, false
			))
			grp = gid.to_int_wrapping()
		}

		nodes.append(LayNode(tok.clone(), space, grp))
	}

	return nodes
}

fn mark_param_group(var l &Layout, open_offset Int) Void {
	gid := l.by_open.get(open_offset)
	if gid == null {
		return
	}

	g := l.groups[gid]
	l.groups[gid.to_uint64_wrapping()] = LayGroup(
		g.open.clone(), g.close.clone(), g.nodes.clone(), g.force, true, true, g.callee,
		g.is_list
	)
}

export fn mark_layout_flags(var l &Layout, ast &Ast, tokens &List[FmtTok]) Void {
	// Mark fn/enum parameter groups from tokens (covers fn decls, methods, fn types,
	// enum payloads)
	var ti = 0
	ntok := tokens.length()

	while ti < ntok.to_int_wrapping() {
		k := tokens[ti].kind

		if k == TK_FN {
			var depth = 0
			var j = ti + 1

			while j < ntok.to_int_wrapping() {
				jk := tokens[j].kind

				if jk == TK_LBRACKET {
					depth += 1
				} else if jk == TK_RBRACKET and depth > 0 {
					depth -= 1
				} else if depth == 0 and jk == TK_LPAREN {
					mark_param_group(l, tokens[j].lo.to_int())
					break
				} else if (
					depth == 0 and jk != TK_IDENT and jk != TK_DOT and jk != TK_VAR
				) {
					break
				}

				j += 1
			}
		} else if k == TK_ENUM {
			// Scan enum body for CaseName(...)
			var j = ti + 1
			while (
				j < ntok.to_int_wrapping() and tokens[j].kind != FTK_BLOCK_OPEN
				and tokens[j].kind != TK_NEWLINE
			) {
				j += 1
			}

			if j < ntok.to_int_wrapping() and tokens[j].kind == FTK_BLOCK_OPEN {
				var bdepth = 1
				j += 1

				while j < ntok.to_int_wrapping() and bdepth > 0 {
					jk := tokens[j].kind

					if jk == FTK_BLOCK_OPEN {
						bdepth += 1
					} else if jk == FTK_BLOCK_CLOSE {
						bdepth -= 1
					} else if (
						bdepth == 1 and jk == TK_LPAREN and j > 0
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

	while i < n.to_int_wrapping() {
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
					l.groups[gid.to_uint64_wrapping()] = LayGroup(
						g.open.clone(), g.close.clone(), g.nodes.clone(), force,
						g.parameters, true, g.callee, g.is_list
					)
				}
			}
		} else if tag == NK_LIST_LIT {
			gid := l.by_open.get(ast.span(id).start.to_int())

			if gid != null {
				g := l.groups[gid]
				l.groups[gid.to_uint64_wrapping()] = LayGroup(
					g.open.clone(), g.close.clone(), g.nodes.clone(), g.force,
					g.parameters, g.items, g.callee, true
				)
			}
		} else if tag == NK_LAMBDA {
			start_off := ast.span(id).start.to_int()
			mark_param_group(l, start_off)

			gid := l.by_item.get(start_off)

			if gid != null {
				g := l.groups[gid]
				l.groups[gid.to_uint64_wrapping()] = LayGroup(
					g.open.clone(), g.close.clone(), g.nodes.clone(), g.force, true,
					true, g.callee, g.is_list
				)
			}
		}

		i += 1
	}
}
