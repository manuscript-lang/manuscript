import (
	Bytes from "@std/bytes.ms",

	in_body_im, text_im from "@std/internal/html/im_body.ms",
	in_head_im from "@std/internal/html/im_head.ms",
	after_after_body_im, after_after_frameset_im, after_body_im, after_frameset_im,
	after_head_im, before_head_im, before_html_im, in_frameset_im, in_select_im,
	in_select_in_table_im, in_template_im,
	initial_im from "@std/internal/html/im_misc.ms",
	in_caption_im, in_cell_im, in_column_group_im, in_row_im, in_table_body_im,
	in_table_im from "@std/internal/html/im_table.ms",
	NONE, Parser, oe_top from "@std/internal/html/parser.ms",
	InsertionMode, NS_HTML, T_ERROR, T_SELF_CLOSING,
	T_START from "@std/internal/html/text.ms",
	load_token, next_token from "@std/internal/html/token.ms",
	in_foreign_content, parse_foreign_content from "@std/internal/html/tree.ms",
)

// The tree-construction driver: runs the tokenizer and the insertion modes over a
// document and checks the result against the depth and node limits.

// Runs insertion mode `im` on the current token; an ignored mode consumes the token.
// ms: allow MSL141 one flat arm per insertion mode, a dispatch table
fn run_im(var p &Parser, im InsertionMode) Bool {
	return match im {
		Initial => initial_im(p)
		BeforeHtml => before_html_im(p)
		BeforeHead => before_head_im(p)
		InHead => in_head_im(p)
		AfterHead => after_head_im(p)
		InBody => in_body_im(p)
		Text => text_im(p)
		InTable => in_table_im(p)
		InCaption => in_caption_im(p)
		InColumnGroup => in_column_group_im(p)
		InTableBody => in_table_body_im(p)
		InRow => in_row_im(p)
		InCell => in_cell_im(p)
		InSelect => in_select_im(p)
		InSelectInTable => in_select_in_table_im(p)
		InTemplate => in_template_im(p)
		AfterBody => after_body_im(p)
		InFrameset => in_frameset_im(p)
		AfterFrameset => after_frameset_im(p)
		AfterAfterBody => after_after_body_im(p)
		AfterAfterFrameset => after_after_frameset_im(p)
		IgnoreRemaining => true
	}
}

// Parses a token the document implies, such as the `html` start tag, then restores the
// real one.
fn parse_implied_token(var p &Parser, ty, atom Int) Void {
	real_ty := p.tok_ty
	real_atom := p.tok_atom
	real_data := p.tok_data
	real_n := p.tok_n
	self_closing := p.has_self_closing
	p.tok_ty = ty
	p.tok_atom = atom
	p.tok_data = ""
	p.tok_n = 0
	p.has_self_closing = false
	parse_current_token(p)
	p.tok_ty = real_ty
	p.tok_atom = real_atom
	p.tok_data = real_data
	p.tok_n = real_n
	p.has_self_closing = self_closing
}

fn parse_current_token(var p &Parser) Void {
	if p.tok_ty == T_SELF_CLOSING {
		p.has_self_closing = true
		p.tok_ty = T_START
	}

	var consumed = false

	while not consumed {
		if in_foreign_content(p) {
			consumed = parse_foreign_content(p)
		} else {
			consumed = run_im(p, p.im)
		}

		consumed = service(p, consumed)
	}

	p.has_self_closing = false
}

fn service(var p &Parser, consumed Bool) Bool {
	var done = consumed

	while true {
		delegated := p.delegate_im

		if p.implied_ty != T_ERROR {
			ty := p.implied_ty
			atom := p.implied_atom
			p.implied_ty = T_ERROR
			parse_implied_token(p, ty, atom)
			done = false
		} else if delegated != null {
			p.delegate_im = null
			done = run_im(p, delegated)
		} else {
			return done
		}
	}
}

fn run(var p &Parser) Void {
	while true {
		n := oe_top(p)
		p.allow_cdata = n != NONE and p.nodes[n].ns != NS_HTML
		void next_token(p)
		load_token(p)

		eof := p.tok_ty == T_ERROR
		parse_current_token(p)

		if p.oe.length() > p.max_open {
			p.exceeded = true
			break
		}

		if eof { break }
	}
}

export fn html_limit_error() Error {
	return Error("HTML: limit exceeded", kind: "EOVERFLOW")
}

// Whether the tree under the document has at most `max_nodes` reachable nodes and nests
// at most `max_depth` levels (the document is level zero).
fn within_limits(p &Parser, max_depth, max_nodes UInt) Bool {
	var stack List[UInt] = [1]
	var depths List[UInt] = [0]
	var count UInt = 0

	while not stack.is_empty() {
		id := stack.pop() or 1
		depth := depths.pop() or 0
		count += 1
		if count > max_nodes or depth > max_depth { return false }

		var child UInt = p.nodes[id].first

		while child != NONE {
			stack.append(child)
			depths.append(depth + 1)
			child = p.nodes[child].next
		}
	}

	return true
}

// Parses `src` into a tree of at most `max_nodes` nodes nested at most `max_depth`
// levels; exceeding either is an `EOVERFLOW` error.
export fn html_build_tree(src Bytes, max_depth, max_nodes UInt) Parser! {
	max_open := if max_depth < 9000000000000000000 { max_depth + 64 } else { max_depth }
	size := src.length()
	var p = Parser(src: src, size: size, max_open: max_open)
	run(p)
	if p.exceeded { return error(html_limit_error()) }
	if not within_limits(p, max_depth, max_nodes) { return error(html_limit_error()) }

	return ok(p)
}
