// Manuscript source formatter entry point, paragraph breaks, and line-pass driver.
// Zero stdlib load: imports only @syntax and local fmt_* helpers.
import (
	fmt_expression_layout from "./fmt_layout.ms",
	fmt_collect_lit_spans,
	fmt_expand_indent_tabs,
	fmt_find_marker,
	fmt_mask_spans,
	fmt_unmask_spans from "./fmt_mask.ms",
	fmt_group_names from "./fmt_names.ms",
	fmt_paragraph_breaks from "./fmt_paragraphs.ms",
	fmt_compact,
	fmt_drop_default_error,
	fmt_group_imports,
	fmt_normalize_blocks,
	fmt_wrap_import from "./fmt_rewrite.ms",
	fmt_align_suite_headers, fmt_token_space, fmt_wrap_comments from "./fmt_spacing.ms",
	FmtTok,
	build_fmt_tokens,
	fmt_indent_of,
	fmt_is_blank,
	fmt_join_lines,
	fmt_normalize_crlf,
	fmt_slice,
	fmt_spaces,
	fmt_split_lines,
	fmt_tabify,
	fmt_trim_end_ws,
	fmt_trim_start_spaces from "./fmt_text.ms",
	parse from "@syntax/parser.ms",
	Diagnostic from "@syntax/span.ms",
	TK_COLON,
	TK_COMMA,
	TK_EOF,
	TK_LBRACKET,
	TK_LPAREN,
	TK_NEWLINE,
	TK_RBRACKET,
	TK_RPAREN from "@syntax/token.ms",
)

export type FormatResult {
	ok Bool
	text String
	diag Diagnostic?
}

// --- Line formatting pass (src/compiler/syntax/format.c:204-390) ---

type LineStepResult {
	status Int  // 0 = failed, 1 = done, 2 = again
	text String
}

fn fmt_code_line(src, line &String, parts &List[FmtTok]) String {
	has_inline_block := line.contains("/*")
	var out = List[String]()
	var line_start = 0

	if has_inline_block {
		bs := src.view_bytes()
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

	while i < n.to_int_wrapping() {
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
						ck != TK_RPAREN and ck != TK_RBRACKET and ck != TK_COMMA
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
	llen := line.length()

	if tail < llen.to_int_wrapping() {
		rest := fmt_slice(line, tail, llen.to_int_wrapping())
		line_cmt := rest.index_of("//")
		blk_cmt := rest.index_of("/*")
		var comment = -1
		if line_cmt != null {
			comment = line_cmt.to_int_wrapping()
		}
		if blk_cmt != null and (comment < 0 or blk_cmt.to_int_wrapping() < comment) {
			comment = blk_cmt.to_int_wrapping()
		}

		if comment >= 0 {
			ctext := fmt_trim_end_ws(
				fmt_slice(line, tail + comment, llen.to_int_wrapping())
			)
			formatted = formatted + "  " + ctext
		}
	}

	return formatted
}

fn fmt_comment_line(line &String) String {
	stripped := fmt_trim_start_spaces(line)
	ind := fmt_indent_of(line)
	snapped := (ind / 4) * 4
	return fmt_spaces(snapped) + fmt_trim_end_ws(stripped)
}

fn format_lines_step(source &String) LineStepResult {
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

	while li <= (nlines + 2).to_int_wrapping() {
		line_toks.append(List[FmtTok]())
		li += 1
	}

	var ti = 0

	while ti < lexed.tokens.length().to_int_wrapping() {
		t := lexed.tokens[ti]

		if t.kind != TK_NEWLINE and t.kind != TK_EOF {
			ln := t.line.to_int()
			if ln >= 1 and ln <= nlines.to_int_wrapping() {
				line_toks[ln].append(t.clone())
			}
		}

		ti += 1
	}

	var output = List[String]()
	var blank = true
	var realigned = false
	var at = 0

	while at < nlines.to_int_wrapping() {
		line := lines[at]

		if at + 1 < breaks.length().to_int_wrapping() and breaks[at + 1] and not blank {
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
			not blank and at > 0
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

	while oi < nout.to_int_wrapping() {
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

fn fmt_lines(source &String) String? {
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

fn fmt_once(source &String) String? {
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

export fn format_source(src &String) FormatResult {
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
