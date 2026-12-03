// Paragraph breaks: the blank lines the formatter keeps or inserts between statements.
// Zero stdlib load: imports only @syntax and local fmt_* helpers.
import (
	is_block_lambda from "./fmt_layout_base.ms",
	fmt_import_section from "./fmt_rewrite.ms",
	FmtTok,
	fmt_indent_of,
	fmt_is_blank,
	fmt_is_string_kind,
	fmt_slice,
	fmt_trim_start_spaces from "./fmt_text.ms",
	AST_NONE,
	Ast,
	NK_ASSIGN,
	NK_ASSIGN_TARGET,
	NK_BLOCK,
	NK_BREAK,
	NK_CALL,
	NK_CALL_EXPR,
	NK_CONST_DECL,
	NK_CONTINUE,
	NK_EXPR_STMT,
	NK_FN_DECL,
	NK_FOR,
	NK_IF,
	NK_IMPORT_DECL,
	NK_LET,
	NK_MATCH,
	NK_NAMED_ARG,
	NK_RETURN,
	NK_TRY,
	NK_TYPED_BIND,
	NK_TYPE_ALIAS,
	NK_UNARY,
	NK_VAR,
	NK_VOID_STMT,
	NK_WHILE from "@syntax/ast.ms",
	TK_IDENT,
	TK_IMPORT,
	TK_LPAREN,
	TK_NEWLINE,
	TK_RPAREN,
	TK_VAR from "@syntax/token.ms",
)

// --- Paragraph breaks (src/compiler/syntax/format.c:16-191) ---

GROUP_NONE UInt8 := 0
GROUP_CONSTANT UInt8 := 1
GROUP_ALIAS UInt8 := 2
GROUP_IMPORT UInt8 := 3

fn build_line_starts(src String) List[Int] {
	bs := src.view_bytes()
	var starts = List[Int]()
	starts.append(0)

	var i = 0

	while i < bs.length() {
		if bs[i] == 10 {
			starts.append(i + 1)
		}
		i += 1
	}

	return starts
}

fn line_of_offset(starts List[Int], offset Int) Int {
	var lo = 0
	var hi = starts.length()

	while lo + 1 < hi {
		mid := (lo + hi) / 2

		if starts[mid] <= offset {
			lo = mid
		} else {
			hi = mid
		}
	}

	return lo + 1
}

fn para_before(lines List[String], line_in Int, var breaks List[Bool]) Void {
	if line_in < 1 or line_in > lines.length() {
		return
	}

	var line = line_in
	indent := fmt_indent_of(lines[line - 1])

	while line > 1 {
		prev := lines[line - 2]

		if fmt_is_blank(prev) {
			line -= 1
			continue
		}

		trimmed := fmt_trim_start_spaces(prev)
		if not trimmed.starts_with("//") or fmt_indent_of(prev) != indent {
			break
		}

		line -= 1
	}

	if line >= 1 and line < breaks.length() {
		breaks[line] = true
	}
}

fn para_leading_comment(lines List[String], line Int) Bool {
	if line < 2 or line > lines.length() {
		return false
	}

	indent := fmt_indent_of(lines[line - 1])
	var i = line - 1

	while i > 0 {
		cand := lines[i - 1]
		if not fmt_is_blank(cand) {
			return (
				fmt_trim_start_spaces(cand).starts_with("//")
				and fmt_indent_of(cand) == indent
			)
		}

		i -= 1
	}

	return false
}

// Whether `id` is the block the parser makes for a destructuring binding: a temporary
// and one binding per name. The formatter reads it as the single binding it was written
// as.
fn is_destructure_block(ast Ast, id UInt32) Bool {
	if ast.tag(id) != NK_BLOCK or ast.rhs(id) == 0 {
		return false
	}

	first := ast.extra[ast.lhs(id).to_int()]
	return (
		ast.tag(first) == NK_LET
		and ast.strings.get(ast.lhs(first)).starts_with("__ds_")
	)
}

// Whether `id` is the block the parser makes for a `var (...)` binding group.
fn is_var_group_block(ast Ast, id UInt32) Bool {
	if ast.tag(id) != NK_BLOCK or ast.rhs(id) == 0 {
		return false
	}

	ex := ast.lhs(id).to_int()

	for i in 0..ast.rhs(id).to_int() {
		t := ast.tag(ast.extra[ex + i])
		if t != NK_VAR and t != NK_TYPED_BIND { return false }
	}

	return true
}

fn para_is_binding(ast Ast, id UInt32) Bool {
	tag := ast.tag(id)
	if is_destructure_block(ast, id) or is_var_group_block(ast, id) {
		return true
	}

	if tag == NK_LET or tag == NK_VAR or tag == NK_TYPED_BIND {
		name_id := ast.lhs(id)
		if name_id != 0 and ast.strings.get(name_id) == "_" {
			return false
		}

		return true
	}

	return false
}

fn para_stmt_value(ast Ast, id UInt32) UInt32 {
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

// Whether `id` is the bare `void` marker: the parser leaves the voided expression as
// the next statement, where the formatter reads one statement (`void value`).
fn is_void_marker(ast Ast, id UInt32) Bool {
	return ast.tag(id) == NK_VOID_STMT and ast.lhs(id) == AST_NONE
}

// The statements of a block that the formatter counts: a `void` marker and the
// expression it voids are one statement.
fn block_stmt_count(ast Ast, blk UInt32) Int {
	if blk == AST_NONE {
		return 0
	}
	if ast.tag(blk) != NK_BLOCK {
		return 1
	}

	ex := ast.lhs(blk).to_int()
	var count = 0
	for i in 0..ast.rhs(blk).to_int() {
		if not is_void_marker(ast, ast.extra[ex + i]) {
			count += 1
		}
	}
	return count
}

fn block_first_stmt(ast Ast, blk UInt32) UInt32 {
	if blk == AST_NONE {
		return AST_NONE
	}
	if ast.tag(blk) != NK_BLOCK {
		return blk
	}

	ex := ast.lhs(blk).to_int()
	for i in 0..ast.rhs(blk).to_int() {
		if not is_void_marker(ast, ast.extra[ex + i]) { return ast.extra[ex + i] }
	}
	return AST_NONE
}

fn para_guard_stmt(ast Ast, raw_id UInt32) Bool {
	id := if ast.tag(
		raw_id
	) == NK_EXPR_STMT { ast.lhs(raw_id) } else { raw_id }
	if ast.tag(id) != NK_IF {
		return false
	}

	ex := ast.rhs(id).to_int()
	then_node := ast.extra[ex]
	else_node := ast.extra[ex + 1]
	if else_node != AST_NONE or block_stmt_count(ast, then_node) != 1 {
		return false
	}

	first := block_first_stmt(ast, then_node)
	if first == AST_NONE {
		return false
	}

	k := ast.tag(first)
	return k == NK_RETURN or k == NK_BREAK or k == NK_CONTINUE
}

fn para_block(ast Ast, raw_id UInt32) Bool {
	id := if ast.tag(
		raw_id
	) == NK_EXPR_STMT { ast.lhs(raw_id) } else { raw_id }
	var val = para_stmt_value(ast, raw_id)

	if val != AST_NONE {
		while val != AST_NONE and (ast.tag(val) == NK_UNARY or ast.tag(val) == NK_TRY) {
			val = if ast.tag(
				val
			) == NK_TRY { ast.lhs(val) } else { ast.rhs(val) }
		}

		if val != AST_NONE {
			vtag := ast.tag(val)
			if vtag == NK_MATCH or is_block_lambda(ast, val) {
				return true
			}

			if vtag == NK_CALL or vtag == NK_CALL_EXPR {
				ex := ast.rhs(val).to_int()
				argc := ast.extra[ex].to_int()
				var a = 0

				while a < argc {
					var arg = ast.extra[ex + 1 + a]
					if ast.tag(arg) == NK_NAMED_ARG {
						arg = ast.rhs(arg)
					}
					if is_block_lambda(ast, arg) {
						return true
					}

					a += 1
				}
			}
		}
	}

	tag := ast.tag(id)

	// A nested `fn` reads as a binding of a lambda: a block when its body has several
	// statements.
	if tag == NK_FN_DECL {
		ex := ast.rhs(id).to_int()
		body := ast.extra[ex + 3 + 2 * ast.extra[ex + 2].to_int()]
		return (
			body != AST_NONE
			and ast.tag(body) == NK_BLOCK
			and block_stmt_count(ast, body) > 1
		)
	}

	if tag == NK_IF {
		if para_guard_stmt(ast, id) {
			return false
		}

		ex := ast.rhs(id).to_int()
		then_node := ast.extra[ex]
		else_node := ast.extra[ex + 1]
		cnt := block_stmt_count(ast, then_node)
		if cnt > 1 or else_node != AST_NONE {
			return true
		}
		if cnt == 1 {
			return para_block(ast, block_first_stmt(ast, then_node))
		}

		return false
	}

	if tag == NK_WHILE {
		body := ast.rhs(id)
		cnt := block_stmt_count(ast, body)
		if cnt > 1 {
			return true
		}
		if cnt == 1 {
			return para_block(ast, block_first_stmt(ast, body))
		}

		return false
	}

	if tag == NK_FOR {
		body := ast.extra[ast.rhs(id).to_int() + 1]
		cnt := block_stmt_count(ast, body)
		if cnt > 1 {
			return true
		}
		if cnt == 1 {
			return para_block(ast, block_first_stmt(ast, body))
		}

		return false
	}

	return false
}

fn find_var_group_lines(tokens List[FmtTok]) Map[Int, Int] {
	// Maps each binding line inside `var (...)` to the `var` keyword line.
	var mapping = Map[Int, Int]()
	var i = 0
	ntok := tokens.length()

	while i + 1 < ntok {
		if tokens[i].kind == TK_VAR and tokens[i + 1].kind == TK_LPAREN {
			var_line := tokens[i].line.to_int()
			mapping[var_line] = var_line

			var depth = 1
			var j = i + 2

			while j < ntok and depth > 0 {
				k := tokens[j].kind

				if k == TK_LPAREN {
					depth += 1
				} else if k == TK_RPAREN {
					depth -= 1
				} else if depth == 1 and k != TK_NEWLINE {
					ln := tokens[j].line.to_int()
					if mapping.get(ln) == null {
						mapping[ln] = var_line
					}
				}

				j += 1
			}

			i = j
			continue
		}

		i += 1
	}

	return mapping
}

fn stmt_line_of(ast Ast, starts List[Int], var_groups Map[Int, Int], id UInt32) Int {
	ln := line_of_offset(starts, ast.span(id).start.to_int())
	tag := ast.tag(id)

	if tag == NK_VAR or tag == NK_TYPED_BIND {
		g := var_groups.get(ln)
		if g != null {
			return g
		}
	}

	return ln
}

fn para_import_clauses(
	src String,
	lines List[String],
	tokens List[FmtTok],
	var breaks List[Bool],
) Void {
	// Separate clauses of a grouped `import (...)` when their section changes.
	var i = 0
	ntok := tokens.length()

	while i + 1 < ntok {
		if tokens[i].kind == TK_IMPORT and tokens[i + 1].kind == TK_LPAREN {
			var depth = 1
			var j = i + 2
			var prev_section = -1
			var clause_first_line = 0

			while j < ntok and depth > 0 {
				k := tokens[j].kind

				if k == TK_LPAREN {
					depth += 1
				} else if k == TK_RPAREN {
					depth -= 1
				} else if depth == 1 {
					if clause_first_line == 0 and k == TK_IDENT {
						clause_first_line = tokens[j].line.to_int()
					}

					if (
						k == TK_IDENT
						and fmt_slice(
							src,
							tokens[j].lo.to_int(),
							tokens[j].hi.to_int(),
						) == "from"
						and j + 1 < ntok
						and fmt_is_string_kind(
							tokens[j + 1].kind
						)
					) {
						path := fmt_slice(
							src,
							tokens[j + 1].lo.to_int(),
							tokens[j + 1].hi.to_int(),
						)
						sec := fmt_import_section(path)
						if (
							prev_section >= 0
							and sec != prev_section
							and clause_first_line > 0
						) {
							para_before(lines, clause_first_line, breaks)
						}
						prev_section = sec
						clause_first_line = 0
						j += 1
					}
				}

				j += 1
			}

			i = j
			continue
		}

		i += 1
	}
}

export fn fmt_paragraph_breaks(
	ast Ast,
	src String,
	lines List[String],
	tokens List[FmtTok],
) List[Bool] {
	nlines := lines.length()
	var breaks = List[Bool]()
	var z = 0

	while z < nlines + 3 {
		breaks.append(false)
		z += 1
	}

	starts := build_line_starts(src)

	// Top-level declarations
	var group_of = List[UInt8]()
	var g = 0

	while g < nlines + 3 {
		group_of.append(GROUP_NONE)
		g += 1
	}

	var top_lines = List[Int]()
	var di = 0

	while di < ast.decls.length() {
		did := ast.decls[di]
		ln := line_of_offset(starts, ast.span(did).start.to_int())
		tag := ast.tag(did)

		if tag == NK_IMPORT_DECL {
			if ln >= 1 and ln < group_of.length() and group_of[ln] == GROUP_NONE {
				top_lines.append(ln)
			}
			if ln >= 1 and ln < group_of.length() {
				group_of[ln] = GROUP_IMPORT
			}
		} else {
			top_lines.append(ln)

			if ln >= 1 and ln < group_of.length() {
				if tag == NK_CONST_DECL {
					group_of[ln] = GROUP_CONSTANT
				} else if tag == NK_TYPE_ALIAS {
					group_of[ln] = GROUP_ALIAS
				}
			}
		}

		di += 1
	}

	top_lines.sort()

	var ti = 1

	while ti < top_lines.length() {
		la := top_lines[ti - 1]
		lb := top_lines[ti]

		if (
			la != lb
			and la >= 1
			and la < group_of.length()
			and lb >= 1
			and lb < group_of.length()
		) {
			ga := group_of[la]
			gb := group_of[lb]
			if ga == GROUP_NONE or ga != gb {
				para_before(lines, lb, breaks)
			}
		}

		ti += 1
	}

	// Import section breaks inside grouped import (...)
	para_import_clauses(src, lines, tokens, breaks)

	// Block statement breaks
	var_groups := find_var_group_lines(tokens)
	n := ast.tags.length()
	var nid = 1

	while nid < n {
		id := nid.to_uint32() or 0

		if ast.tag(id) == NK_BLOCK and not is_var_group_block(ast, id) {
			ex := ast.lhs(id).to_int()
			cnt := ast.rhs(id).to_int()
			var s = 1

			while s < cnt {
				prev := ast.extra[ex + s - 1]
				cur := ast.extra[ex + s]
				prev_ln := stmt_line_of(ast, starts, var_groups, prev)
				cur_ln := stmt_line_of(ast, starts, var_groups, cur)

				if prev_ln != cur_ln {
					lone_ret := (
						block_stmt_count(ast, id) == 2
						and ast.tag(cur) == NK_RETURN
					)
					prev_in_var_group := (
						var_groups.get(
							line_of_offset(
								starts,
								ast.span(
									prev
								).start.to_int(),
							)
						) != null
					)
					prev_blocks := (
						para_block(ast, prev)
						and not (
							prev_in_var_group
							and para_is_binding(ast, cur)
						)
					)
					need := (
						prev_blocks
						or para_block(ast, cur)
						or (
							para_guard_stmt(ast, prev)
							and not para_guard_stmt(
								ast,
								cur,
							)
							and not lone_ret
						)
						or (
							not para_is_binding(ast, prev)
							and para_is_binding(ast, cur)
						)
						or para_leading_comment(lines, cur_ln)
					)
					if need {
						para_before(lines, cur_ln, breaks)
					}
				}

				s += 1
			}
		}

		nid += 1
	}

	return breaks
}
