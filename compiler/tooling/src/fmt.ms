// Manuscript source formatter entry point, paragraph breaks, and line-pass driver.
// Zero stdlib load: imports only @syntax and local fmt_* helpers.
import (
	fmt_expression_layout, is_block_lambda from "./fmt_layout.ms",
	fmt_compact,
	fmt_drop_default_error,
	fmt_group_imports,
	fmt_group_names,
	fmt_import_section,
	fmt_normalize_blocks,
	fmt_wrap_import from "./fmt_rewrite.ms",
	FmtTok,
	build_fmt_tokens,
	fmt_align_suite_headers,
	fmt_collect_lit_spans,
	fmt_expand_indent_tabs,
	fmt_find_marker,
	fmt_indent_of,
	fmt_is_blank,
	fmt_is_string_kind,
	fmt_join_lines,
	fmt_mask_spans,
	fmt_normalize_crlf,
	fmt_slice,
	fmt_spaces,
	fmt_split_lines,
	fmt_tabify,
	fmt_token_space,
	fmt_trim_end_ws,
	fmt_trim_start_spaces,
	fmt_unmask_spans,
	fmt_wrap_comments from "./fmt_text.ms",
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
	parse from "@syntax/parser.ms",
	Diagnostic from "@syntax/span.ms",
	TK_COLON,
	TK_COMMA,
	TK_EOF,
	TK_IDENT,
	TK_IMPORT,
	TK_LBRACKET,
	TK_LPAREN,
	TK_NEWLINE,
	TK_RBRACKET,
	TK_RPAREN,
	TK_VAR from "@syntax/token.ms",
)

export type FormatResult {
	ok Bool
	text String
	diag Diagnostic?
}

// --- Paragraph breaks (src/compiler/syntax/format.c:16-191) ---

GROUP_NONE UInt8 := 0
GROUP_CONSTANT UInt8 := 1
GROUP_ALIAS UInt8 := 2
GROUP_IMPORT UInt8 := 3

fn build_line_starts(src String) List[Int] {
	bs := src.to_bytes()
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

fn para_is_binding(ast Ast, id UInt32) Bool {
	tag := ast.tag(id)
	if is_destructure_block(ast, id) {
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

fn fmt_paragraph_breaks(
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

	// Sort top_lines ascending
	var k = 1

	while k < top_lines.length() {
		key := top_lines[k]
		var j = k

		while j > 0 and top_lines[j - 1] > key {
			top_lines[j] = top_lines[j - 1]
			j -= 1
		}

		top_lines[j] = key
		k += 1
	}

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

		if ast.tag(id) == NK_BLOCK {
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
					need := (
						para_block(ast, prev)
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

// --- Line formatting pass (src/compiler/syntax/format.c:204-390) ---

type LineStepResult {
	status Int  // 0 = failed, 1 = done, 2 = again
	text String
}

fn fmt_code_line(src, line String, parts List[FmtTok]) String {
	has_inline_block := line.contains("/*")
	var out = List[String]()
	var line_start = 0

	if has_inline_block {
		bs := src.to_bytes()
		var p = parts[0].lo.to_int()
		while p > 0 and bs[p - 1] != 10 {
			p -= 1
		}
		line_start = p

		ind := fmt_indent_of(line)
		out.append(fmt_spaces(ind))

		lead_gap := fmt_slice(src, line_start + ind, parts[0].lo.to_int()).trim().clone()

		if lead_gap.contains("/*") {
			out.append(lead_gap)
			out.append(" ")
		}
	} else {
		out.append(fmt_spaces(parts[0].col.to_int() - 1))
	}

	var i = 0
	n := parts.length()

	while i < n {
		if i > 0 {
			if has_inline_block {
				gap := fmt_slice(src, parts[i - 1].hi.to_int(), parts[i].lo.to_int())

				if gap.contains("/*") {
					pk := parts[i - 1].kind
					ck := parts[i].kind
					if pk != TK_LPAREN and pk != TK_LBRACKET {
						out.append(" ")
					}
					out.append(gap.trim().clone())
					if (
						ck != TK_RPAREN
						and ck != TK_RBRACKET
						and ck != TK_COMMA
						and ck != TK_COLON
					) {
						out.append(" ")
					}
				} else if fmt_token_space(parts, i) {
					out.append(" ")
				}
			} else if fmt_token_space(parts, i) {
				out.append(" ")
			}
		}

		out.append(fmt_slice(src, parts[i].lo.to_int(), parts[i].hi.to_int()))
		i += 1
	}

	var formatted = out.join("")
	wrapped := fmt_wrap_import(parts, formatted, src)
	if wrapped != null {
		formatted = wrapped
	}

	last := parts[n - 1]
	tail := if has_inline_block {
		last.hi.to_int() - line_start
	} else {
		last.col.to_int() - 1 + (last.hi.to_int() - last.lo.to_int())
	}
	llen := line.to_bytes().length()

	if tail < llen {
		rest := fmt_slice(line, tail, llen)
		line_cmt := rest.index_of("//")
		blk_cmt := rest.index_of("/*")
		var comment = -1
		if line_cmt != null {
			comment = line_cmt
		}
		if blk_cmt != null and (comment < 0 or blk_cmt < comment) {
			comment = blk_cmt
		}

		if comment >= 0 {
			ctext := fmt_trim_end_ws(fmt_slice(line, tail + comment, llen))
			formatted = formatted + "  " + ctext
		}
	}

	return formatted
}

fn fmt_comment_line(line String) String {
	stripped := fmt_trim_start_spaces(line)
	ind := fmt_indent_of(line)
	snapped := (ind / 4) * 4
	return fmt_spaces(snapped) + fmt_trim_end_ws(stripped)
}

fn format_lines_step(source String) LineStepResult {
	normalized := fmt_normalize_crlf(source)
	var lines = fmt_split_lines(normalized)
	ast := parse(0, normalized)
	if not ast.diags.is_empty() {
		return LineStepResult(0, "")
	}

	compacted := fmt_compact(ast, normalized)
	if compacted != null {
		if parse(0, compacted).diags.is_empty() {
			return LineStepResult(2, compacted)
		}
	}

	dropped_err := fmt_drop_default_error(ast, normalized)
	if dropped_err != null {
		return LineStepResult(2, dropped_err)
	}

	var lexed = build_fmt_tokens(normalized)
	if not lexed.ok {
		return LineStepResult(0, "")
	}

	breaks := fmt_paragraph_breaks(ast, normalized, lines, lexed.tokens)
	norm_blocks := fmt_normalize_blocks(normalized, lexed.tokens)
	if norm_blocks != null {
		return LineStepResult(2, norm_blocks)
	}

	grouped_names := fmt_group_names(normalized, lexed.tokens)
	if grouped_names != null {
		return LineStepResult(2, grouped_names)
	}

	grouped_imports := fmt_group_imports(normalized, lexed.tokens)
	if grouped_imports != null {
		return LineStepResult(2, grouped_imports)
	}

	var cur_norm = normalized
	aligned := fmt_align_suite_headers(lines, lexed.tokens)

	if aligned != null {
		lines = aligned
		cur_norm = fmt_join_lines(lines)
		lexed = build_fmt_tokens(cur_norm)
		if not lexed.ok {
			return LineStepResult(0, "")
		}
	}

	// Group code tokens by line
	nlines := lines.length()
	var line_toks = List[List[FmtTok]]()
	var li = 0

	while li <= nlines + 2 {
		line_toks.append(List[FmtTok]())
		li += 1
	}

	var ti = 0

	while ti < lexed.tokens.length() {
		t := lexed.tokens[ti]

		if t.kind != TK_NEWLINE and t.kind != TK_EOF {
			ln := t.line.to_int()
			if ln >= 1 and ln <= nlines {
				line_toks[ln].append(t.clone())
			}
		}

		ti += 1
	}

	var output = List[String]()
	var blank = true
	var realigned = false
	var at = 0

	while at < nlines {
		line := lines[at]

		if at + 1 < breaks.length() and breaks[at + 1] and not blank {
			output.append("")
			blank = true
		}

		parts := line_toks[at + 1]

		if not parts.is_empty() {
			output.append(fmt_code_line(cur_norm, line, parts))
			blank = false
		} else if not fmt_is_blank(line) {
			if fmt_indent_of(line) % 4 != 0 {
				realigned = true
			}
			output.append(fmt_comment_line(line))
			blank = false
		} else if (
			not blank
			and at > 0
			and fmt_trim_start_spaces(lines[at - 1]).starts_with("//")
		) {
			output.append("")
			blank = true
		}

		at += 1
	}

	// Trim trailing blank lines
	var nout = output.length()
	while nout > 0 and output[nout - 1].is_empty() {
		nout -= 1
	}
	if nout == 0 {
		return LineStepResult(1, "")
	}

	var trimmed_out = List[String]()
	var oi = 0

	while oi < nout {
		trimmed_out.append(output[oi].clone())
		oi += 1
	}

	wrapped := fmt_wrap_comments(trimmed_out)
	joined := wrapped.join("\n") + "\n"
	laid := fmt_expression_layout(joined)
	if laid == null {
		return LineStepResult(0, "")
	}
	if not parse(0, laid).diags.is_empty() {
		return LineStepResult(0, "")
	}
	if realigned and laid != source {
		return LineStepResult(2, laid)
	}

	return LineStepResult(1, laid)
}

fn fmt_lines(source String) String? {
	var cur = source.clone()
	var steps = 0

	while steps < 32 {
		res := format_lines_step(cur)
		if res.status == 1 {
			return res.text
		}
		if res.status == 0 {
			return null
		}

		cur = res.text
		steps += 1
	}

	return cur
}

fn fmt_once(source String) String? {
	if not parse(0, source).diags.is_empty() {
		return null
	}

	var normalized = fmt_normalize_crlf(source)

	if normalized.contains("\t") {
		lexed_tabs := build_fmt_tokens(normalized)
		if not lexed_tabs.ok {
			return null
		}

		normalized = fmt_expand_indent_tabs(normalized, lexed_tabs)
	}

	lexed := build_fmt_tokens(normalized)
	if not lexed.ok {
		return null
	}

	spans := fmt_collect_lit_spans(normalized, lexed)

	if spans.is_empty() {
		lined := fmt_lines(normalized)
		if lined == null {
			return null
		}

		return fmt_tabify(lined)
	}

	marker := fmt_find_marker(normalized)
	masked := fmt_mask_spans(normalized, marker, spans)
	lined := fmt_lines(masked)
	if lined == null {
		return null
	}

	tabbed := fmt_tabify(lined)
	unmasked := fmt_unmask_spans(normalized, tabbed, marker, spans)
	if not parse(0, unmasked).diags.is_empty() {
		return null
	}

	return unmasked
}

export fn format_source(src String) FormatResult {
	initial := parse(0, src)
	if not initial.diags.is_empty() {
		return FormatResult(false, "", initial.diags[0].clone())
	}

	first := fmt_once(src)
	if first == null {
		return FormatResult(false, "", null)
	}

	var text = first
	var round = 0

	while round < 4 {
		ast := parse(0, text)
		if not ast.diags.is_empty() {
			return FormatResult(false, "", ast.diags[0].clone())
		}
		if fmt_compact(ast, text) == null {
			break
		}

		again := fmt_once(text)
		if again == null {
			return FormatResult(false, "", null)
		}

		text = again
		round += 1
	}

	return FormatResult(true, text, null)
}
