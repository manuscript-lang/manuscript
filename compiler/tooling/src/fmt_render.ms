// Flat and wrapped rendering of a formatter layout tree.
import (
	LayGroup,
	LayNode,
	Layout,
	is_comparison,
	is_layout_token,
	lay_is_trivia,
	lay_line_indent,
	lay_tok_text from "./fmt_layout_base.ms",
	FMT_FLOW_WIDTH,
	FMT_WIDTH,
	FTK_COMMENT,
	fmt_chars,
	fmt_indent_of,
	fmt_is_blank,
	fmt_slice,
	fmt_spaces,
	fmt_split_lines from "./fmt_text.ms",
	TK_AND,
	TK_COLON,
	TK_COMMA,
	TK_DOT,
	TK_FN,
	TK_IDENT,
	TK_IMPORT,
	TK_LBRACKET,
	TK_LPAREN,
	TK_MINUS,
	TK_NEWLINE,
	TK_OR,
	TK_PERCENT,
	TK_PIPE,
	TK_PLUS,
	TK_QUESTION,
	TK_SLASH,
	TK_STAR from "@syntax/token.ms",
)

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
	bs := tail.view_bytes()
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
	llen := line.length()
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

export fn lay_group(l Layout, gid, indent, column, following Int) String {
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
		return fmt_chars(fmt_slice(text, nl + 1, text.length()))
	}

	return cur_col + fmt_chars(text)
}

fn measure_tail_indent(text String, cur_indent Int) Int {
	nl := text.last_index_of("\n")
	if nl != null {
		return fmt_indent_of(fmt_slice(text, nl + 1, text.length()))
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

export fn lay_is_import_clauses(
	l Layout,
	nodes List[LayNode],
	index Int,
	g LayGroup,
) Bool {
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

export fn lay_group_following(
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
		rest := fmt_slice(text, g.close.hi.to_int(), text.length())
		nl := rest.index_of("\n")
		if nl == null {
			return fmt_chars(rest)
		}

		return fmt_chars(fmt_slice(rest, 0, nl))
	}

	return 0
}
