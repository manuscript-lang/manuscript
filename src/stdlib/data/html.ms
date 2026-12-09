import (
	IM_AFTER_AFTER_BODY,
	IM_AFTER_AFTER_FRAMESET,
	IM_AFTER_BODY,
	IM_AFTER_FRAMESET,
	IM_AFTER_HEAD,
	IM_BEFORE_HEAD,
	IM_BEFORE_HTML,
	IM_INITIAL,
	IM_IN_BODY,
	IM_IN_CAPTION,
	IM_IN_CELL,
	IM_IN_COLUMN_GROUP,
	IM_IN_FRAMESET,
	IM_IN_HEAD,
	IM_IN_ROW,
	IM_IN_SELECT,
	IM_IN_SELECT_IN_TABLE,
	IM_IN_TABLE,
	IM_IN_TABLE_BODY,
	IM_IN_TEMPLATE,
	IM_TEXT,
	K_COMMENT,
	K_DOCTYPE,
	K_ELEMENT,
	K_TEXT,
	NS_HTML,
	NS_MATH,
	NS_SVG,
	T_ERROR,
	T_SELF_CLOSING,
	T_START from "@std/internal/html_consts.ms",
	decode_references, escape_text from "@std/internal/html_entities.ms",
	in_foreign_content, parse_foreign_content from "@std/internal/html_foreign.ms",
	in_body_im, text_im from "@std/internal/html_im_body.ms",
	in_head_im from "@std/internal/html_im_head.ms",
	after_after_body_im,
	after_after_frameset_im,
	after_body_im,
	after_frameset_im,
	in_frameset_im,
	in_select_im,
	in_select_in_table_im,
	in_template_im from "@std/internal/html_im_misc.ms",
	after_head_im,
	before_head_im,
	before_html_im,
	initial_im from "@std/internal/html_im_start.ms",
	in_caption_im,
	in_cell_im,
	in_column_group_im,
	in_row_im,
	in_table_body_im,
	in_table_im from "@std/internal/html_im_table.ms",
	Parser, oe_top, tag_name from "@std/internal/html_parser.ms",
	load_token, next_token from "@std/internal/html_token.ms",
)

/*
Parses HTML into a normalized tree of documents, elements, text, comments and doctypes, and
escapes or unescapes text for HTML. `parse` follows the HTML5 tree-construction rules, so
any input produces a tree: a missing `html`, `head` or `body` element is added and
misnested tags are repaired, as in a browser. Invalid input is not an error, only a limit
or option violation is. Use `escape` before putting text in markup and `unescape` to read
character references back.
*/

// A position or id that is absent.
NONE UInt := 18446744073709551615

// Limits for `parse` on input bytes, tree depth and node count. A field set to null
// adds no limit. The defaults are a depth of 10,000 and 1,000,000 nodes, with no limit
// on input bytes. A negative limit returns `EINVAL`, and input that exceeds a limit
// returns `EOVERFLOW`.
export type HtmlOptions {
	// Maximum UTF-8 input bytes before parsing; null adds no input-size budget.
	max_bytes UInt? = null
	// Maximum normalized node depth; the document is depth zero and direct children
	// depth one.
	max_depth UInt? = 10000
	// Maximum returned nodes, including document/text/comment/doctype and implied
	// element nodes.
	max_nodes UInt? = 1000000
}

// An HTML attribute with its name, namespace and decoded value.
export type HtmlAttribute {
	// Attribute name after HTML parsing and normalization.
	name String
	// Attribute namespace prefix, or empty text for an unqualified attribute.
	namespace String
	// Decoded attribute contents, with character references resolved.
	value String
}

// A parsed HTML document tree with document, element, text, comment, and doctype nodes.
export enum HtmlNode {
	// Root document node, including any elements implied by HTML tree normalization.
	Document(
		// Direct child nodes in normalized document order.
		children List[HtmlNode]
	)
	// An element with normalized attributes and its ordered child nodes.
	Element(
		// Local element tag name produced by the HTML parser.
		tag String,
		// Element namespace, `svg` or `math`, or empty text for ordinary HTML.
		namespace String,
		// Attributes in parser order, with decoded values and namespace information.
		attributes List[HtmlAttribute],
		// Direct child nodes in normalized tree order.
		children List[HtmlNode]
	)
	// Text node contents after HTML entity decoding and tree normalization.
	Text(
		// Unicode text belonging to this node, without surrounding markup.
		text String
	)
	// An HTML comment retained as a node rather than element text.
	Comment(
		// Comment contents without the opening and closing comment delimiters.
		text String
	)
	// A document-type declaration retained from the parsed HTML.
	Doctype(
		// Doctype name as normalized by the parser.
		name String,
		// Public identifier, or empty text when no public identifier is present.
		public_id String,
		// System identifier, or empty text when no system identifier is present.
		system_id String
	)
}

// Escapes text for insertion into an HTML text or quoted attribute context.
export fn escape(text String) String {
	return escape_text(text)
}

// Decodes HTML5 named and numeric character references in text context, once. A
// recognized reference may omit its semicolon; unrecognized text stays literal. Invalid
// numeric references become U+FFFD. It does not parse markup or normalize text.
export fn unescape(text String) String {
	return decode_references(text, false, true)
}

// Runs the start-of-document and in-body modes.
fn run_early_im(var p Parser, im Int) Bool {
	if im == IM_IN_BODY { return in_body_im(p) }
	if im == IM_INITIAL { return initial_im(p) }
	if im == IM_BEFORE_HTML { return before_html_im(p) }
	if im == IM_BEFORE_HEAD { return before_head_im(p) }
	if im == IM_IN_HEAD { return in_head_im(p) }
	if im == IM_AFTER_HEAD { return after_head_im(p) }

	return text_im(p)
}

// Runs the table modes.
fn run_table_im(var p Parser, im Int) Bool {
	if im == IM_IN_TABLE { return in_table_im(p) }
	if im == IM_IN_CAPTION { return in_caption_im(p) }
	if im == IM_IN_COLUMN_GROUP { return in_column_group_im(p) }
	if im == IM_IN_TABLE_BODY { return in_table_body_im(p) }
	if im == IM_IN_ROW { return in_row_im(p) }

	return in_cell_im(p)
}

// Runs the select, template and after-body modes.
fn run_select_im(var p Parser, im Int) Bool {
	if im == IM_IN_SELECT { return in_select_im(p) }
	if im == IM_IN_SELECT_IN_TABLE { return in_select_in_table_im(p) }
	if im == IM_IN_TEMPLATE { return in_template_im(p) }

	return after_body_im(p)
}

// Runs the frameset modes; an ignored mode consumes the token.
fn run_frameset_im(var p Parser, im Int) Bool {
	if im == IM_IN_FRAMESET { return in_frameset_im(p) }
	if im == IM_AFTER_FRAMESET { return after_frameset_im(p) }
	if im == IM_AFTER_AFTER_BODY { return after_after_body_im(p) }
	if im == IM_AFTER_AFTER_FRAMESET { return after_after_frameset_im(p) }

	return true
}

// Runs insertion mode `im` on the current token, in groups of modes by number.
fn run_im(var p Parser, im Int) Bool {
	if im <= IM_TEXT { return run_early_im(p, im) }
	if im <= IM_IN_CELL { return run_table_im(p, im) }
	if im <= IM_AFTER_BODY { return run_select_im(p, im) }

	return run_frameset_im(p, im)
}

// Parses a token the document implies, such as the `html` start tag, then restores the
// real one.
fn parse_implied_token(var p Parser, ty, atom Int) Void {
	real_ty := p.tok_ty
	real_atom := p.tok_atom
	real_data := p.tok_data.clone()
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

fn parse_current_token(var p Parser) Void {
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

fn run(var p Parser) Void {
	while true {
		n := oe_top(p)
		p.allow_cdata = n >= 0 and p.ns[n] != NS_HTML

		_type := next_token(p)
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

fn limit_error() Error {
	return Error("HTML: limit exceeded", kind: "EOVERFLOW")
}

// A limit as a count: null is unlimited and a negative limit is an `EINVAL` error.
fn budget(limit UInt?) UInt! {
	if limit == null { return ok(9223372036854775807) }
	return ok(limit)
}

// Whether the tree under the document has at most `max_nodes` reachable nodes and nests
// at most `max_depth` levels (the document is level zero).
fn within_limits(p Parser, max_depth, max_nodes UInt) Bool {
	var stack List[UInt] = [1]
	var depths List[UInt] = [0]
	var count UInt = 0

	while not stack.is_empty() {
		id := stack.pop() or 1
		depth := depths.pop() or 0
		count += 1
		if count > max_nodes or depth > max_depth { return false }

		var child UInt = p.first[id]

		while child != NONE {
			stack.append(child)
			depths.append(depth + 1)
			child = p.next[child]
		}
	}

	return true
}

// Parses HTML into a normalized tree and applies the limits in `options`. The result is
// the `Document` node.
export fn parse(text String, options HtmlOptions = HtmlOptions()) HtmlNode! {
	max_bytes := budget(options.max_bytes)?
	max_depth := budget(options.max_depth)?
	max_nodes := budget(options.max_nodes)?
	if text.length() > max_bytes { return error(limit_error()) }

	max_open := if max_depth < 9000000000000000000 { max_depth + 64 } else { max_depth }
	src := text.to_bytes()
	size := src.length()
	var p = Parser(src: src, size: size, max_open: max_open)
	run(p)
	if p.exceeded { return error(limit_error()) }
	if not within_limits(p, max_depth, max_nodes) { return error(limit_error()) }

	return ok(node(p, 1))
}

// The namespace name of an element node: `svg`, `math`, or empty text for HTML.
fn namespace_name(p Parser, id Int) String {
	if p.ns[id] == NS_MATH { return "math" }
	if p.ns[id] == NS_SVG { return "svg" }

	return ""
}

// Copies a doctype node, reading its identifiers from its attributes.
fn doctype_node(p Parser, id Int) HtmlNode {
	var public_id = ""
	var system_id = ""
	start := p.attr_start[id]

	for i in 0..p.attr_count[id] {
		if p.akey[start + i] == "public" { public_id = p.aval[start + i].clone() }
		if p.akey[start + i] == "system" { system_id = p.aval[start + i].clone() }
	}

	return HtmlNode.Doctype(p.data[id].clone(), public_id, system_id)
}

// Copies node `id`, and everything under it, into an `HtmlNode`.
fn node(p Parser, id UInt) HtmlNode {
	kind := p.kind[id]
	if kind == K_ELEMENT {
		return HtmlNode.Element(
			tag_name(p, id), namespace_name(p, id), attributes(p, id), children(p, id)
		)
	}
	if kind == K_TEXT { return HtmlNode.Text(p.data[id].clone()) }
	if kind == K_COMMENT { return HtmlNode.Comment(p.data[id].clone()) }
	if kind == K_DOCTYPE { return doctype_node(p, id) }

	return HtmlNode.Document(children(p, id))
}

fn children(p Parser, id UInt) List[HtmlNode] {
	var out List[HtmlNode] = []
	var at UInt = p.first[id]

	while at != NONE {
		out.append(node(p, at))
		at = p.next[at]
	}

	return out
}

fn attributes(p Parser, id UInt) List[HtmlAttribute] {
	var out List[HtmlAttribute] = []
	start := p.attr_start[id]
	for i in 0..p.attr_count[id] {
		out.append(HtmlAttribute(
			name: p.akey[start + i].clone(), namespace: p.ans[start + i].clone(),
			value: p.aval[start + i].clone()
		))
	}
	return out
}

fn service(var p Parser, consumed Bool) Bool {
	var done = consumed

	while true {
		if p.implied_ty != T_ERROR {
			ty := p.implied_ty
			atom := p.implied_atom
			p.implied_ty = T_ERROR
			parse_implied_token(p, ty, atom)
			done = false
		} else if p.delegate_im >= 0 {
			im := p.delegate_im
			p.delegate_im = -1
			done = run_im(p, im)
		} else {
			return done
		}
	}
}
