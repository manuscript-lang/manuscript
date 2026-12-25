import (
	Bytes from "@std/bytes.ms",

	in_body_im, text_im from "@std/internal/html/im_body.ms",
	after_after_body_im, after_after_frameset_im, after_body_im, after_frameset_im,
	after_head_im, before_head_im, before_html_im, in_frameset_im, in_head_im,
	in_select_im, in_select_in_table_im, in_template_im,
	initial_im from "@std/internal/html/im_misc.ms",
	in_caption_im, in_cell_im, in_column_group_im, in_row_im, in_table_body_im,
	in_table_im from "@std/internal/html/im_table.ms",
	load_token, next_token from "@std/internal/html/scan.ms",
	A_BUTTON, A_P, InsertionMode, K_DOCTYPE, K_DOCUMENT, K_MARKER, NS_HTML, NS_MATH,
	QUIRKY_IDS, T_ERROR, T_SELF_CLOSING, T_START, atom_name, is_math_stop, is_space,
	is_special_atom, is_svg_stop, lower_scalars, stop_atom,
	valid_boundary from "@std/internal/html/text.ms",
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

		if p.oe.length() > p.max_open or p.nodes.length() > p.max_alloc {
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
	max_alloc := if max_nodes < 4500000000000000000 { max_nodes * 2 + 64 } else { max_nodes }
	size := src.length()
	var p = Parser(src: src, size: size, max_open: max_open, max_alloc: max_alloc)
	run(p)
	if p.exceeded { return error(html_limit_error()) }
	if not within_limits(p, max_depth, max_nodes) { return error(html_limit_error()) }

	return ok(p)
}

// A position or id that is absent.
export NONE UInt := 18446744073709551615

// Where an attribute of the tag being read is in the source: its name and its value.
export type AttrSpan {
	key_start, key_end, value_start, value_end UInt
}

// An attribute: its name, value and namespace (empty for none).
export type Attr {
	key, value String
	ns String = ""
}

// A tree node. `parent`, `first`, `last`, `prev` and `next` are node ids or `NONE`.
export type Node {
	kind Int
	atom, ns Int = 0
	data String = ""
	parent, first, last, prev, next UInt = NONE
	attrs List[Attr] = []
}

// The tree is a list of nodes indexed by node id: node 0 is the formatting-list
// marker and node 1 the document. The open elements (`oe`) and the active formatting
// elements (`afe`) are lists of node ids. An element's name is its atom (see the
// generated tables), or its `data` text when the tag is not a known atom.
export type Parser {
	src Bytes
	size, max_open, max_alloc UInt
	exceeded Bool = false
	// Tokenizer state.
	eof Bool = false
	raw_start, raw_end, data_start, data_end, pk_s, pk_e, pv_s, pv_e, attr_n UInt = 0
	tt Int = 0
	attr_spans List[AttrSpan] = []
	raw_tag Int = 0
	raw_name Bytes = Bytes(values: [])
	text_is_raw, convert_nul, allow_cdata Bool = false
	// The current token. A tag's name is `tok_atom`, or `tok_data` when it has no atom;
	// attributes are the first `tok_n` entries of `tok_attrs`.
	tok_ty, tok_atom Int = 0
	tok_data String = ""
	tok_n UInt = 0
	tok_attrs List[Attr] = []
	has_self_closing Bool = false
	// The tree.
	nodes List[Node] = [Node(kind: K_MARKER), Node(kind: K_DOCUMENT)]
	// Open elements. For each entry, `oe_p` and `oe_stop` hold the index plus one of
	// the nearest open `p` and of the nearest button-scope boundary at or below that
	// entry (0 for none), so "is a `p` open in button scope" needs no stack walk.
	oe List[UInt] = []
	oe_p List[UInt] = []
	oe_stop List[UInt] = []
	afe List[UInt] = []
	head, form UInt = NONE
	frameset_ok Bool = true
	template_stack List[InsertionMode] = []
	im InsertionMode = InsertionMode.Initial
	// A request from an insertion mode to the driver: an implied token.
	implied_ty, implied_atom Int = 0
	// The atom of the start tag just read, or -1; `load_token` uses it once.
	tag_atom Int = -1
	foster_parenting, quirks Bool = false
	// A mode an insertion mode asks the driver to run next.
	delegate_im InsertionMode?
	// The mode to return to after the text mode.
	original_im InsertionMode?
}

// The name of an element node.
export fn tag_name(p &Parser, n UInt) String {
	a := p.nodes[n].atom
	if a != 0 { return atom_name(a) }

	return p.nodes[n].data.clone()
}

// The name of the current tag token.
export fn tok_name(p &Parser) String {
	if p.tok_atom != 0 { return atom_name(p.tok_atom) }
	return p.tok_data.clone()
}

export fn alloc(var p &Parser, kind, atom Int, data String) UInt {
	id := p.nodes.length()
	p.nodes.append(Node(kind: kind, atom: atom, data: data))
	return id
}

// Links `child` before `old` under `parent`; `old` of `NONE` appends.
export fn insert_before(var p &Parser, parent, child, old UInt) Void {
	var before UInt = p.nodes[parent].last
	var after UInt = NONE

	if old != NONE {
		before = p.nodes[old].prev
		after = old
	}

	if before != NONE {
		p.nodes[before].next = child
	} else {
		p.nodes[parent].first = child
	}

	if after != NONE {
		p.nodes[after].prev = child
	} else {
		p.nodes[parent].last = child
	}

	p.nodes[child].parent = parent
	p.nodes[child].prev = before
	p.nodes[child].next = after
}

export fn append_child(var p &Parser, parent, child UInt) Void {
	insert_before(p, parent, child, NONE)
}

export fn remove_child(var p &Parser, parent, child UInt) Void {
	before := p.nodes[child].prev
	after := p.nodes[child].next
	if p.nodes[parent].first == child { p.nodes[parent].first = after }
	if after != NONE { p.nodes[after].prev = before }
	if p.nodes[parent].last == child { p.nodes[parent].last = before }
	if before != NONE { p.nodes[before].next = after }
	p.nodes[child].parent = NONE
	p.nodes[child].prev = NONE
	p.nodes[child].next = NONE
}

export fn detach(var p &Parser, child UInt) Void {
	pp := p.nodes[child].parent
	if pp != NONE { remove_child(p, pp, child) }
}

export fn reparent_children(var p &Parser, dst, src UInt) Void {
	while p.nodes[src].first != NONE {
		child := p.nodes[src].first
		remove_child(p, src, child)
		append_child(p, dst, child)
	}
}

// A copy of the node's type, atom, name and attributes (not its namespace).
export fn clone_node(var p &Parser, n UInt) UInt {
	id := alloc(p, p.nodes[n].kind, p.nodes[n].atom, p.nodes[n].data.clone())
	p.nodes[id].attrs = p.nodes[n].attrs.clone()
	return id
}

export fn oe_top(p &Parser) UInt {
	n := p.oe.length()
	if n == 0 { return NONE }

	return p.oe[n - 1]
}

export fn top(p &Parser) UInt {
	n := p.oe.length()
	if n == 0 { return 1 }

	return p.oe[n - 1]
}

export fn top_atom(p &Parser) Int {
	return p.nodes[top(p)].atom
}

// Computes the scope marks of open element `i` from the entry below it.
export fn mark(var p &Parser, i UInt) Void {
	n := p.oe[i]
	html := p.nodes[n].ns == NS_HTML
	a := p.nodes[n].atom
	var below_p UInt = 0
	var below_stop UInt = 0

	if i > 0 {
		below_p = p.oe_p[i - 1]
		below_stop = p.oe_stop[i - 1]
	}

	var pp UInt = below_p
	var stop UInt = below_stop
	if html and a == A_P { pp = i + 1 }
	if (html and a == A_BUTTON) or stop_atom(p.nodes[n].ns, a) { stop = i + 1 }

	if i < p.oe_p.length() {
		p.oe_p[i] = pp
		p.oe_stop[i] = stop
	} else {
		p.oe_p.append(pp)
		p.oe_stop.append(stop)
	}
}

fn oe_remark(var p &Parser, start UInt) Void {
	while p.oe_p.length() > start {
		p.oe_p.pop()
		p.oe_stop.pop()
	}

	for i in start..p.oe.length() {
		mark(p, i)
	}
}

export fn oe_push(var p &Parser, n UInt) Void {
	p.oe.append(n)
	mark(p, p.oe.length() - 1)
}

export fn oe_pop(var p &Parser) UInt {
	if p.oe.is_empty() { return NONE }

	p.oe_p.pop()
	p.oe_stop.pop()
	return p.oe.pop() or NONE
}

export fn oe_truncate(var p &Parser, len UInt) Void {
	while p.oe.length() > len {
		p.oe.pop()
		p.oe_p.pop()
		p.oe_stop.pop()
	}
}

export fn oe_insert(var p &Parser, at, n UInt) Void {
	p.oe.insert(at, n)
	oe_remark(p, at)
}

export fn oe_set(var p &Parser, i, n UInt) Void {
	p.oe[i] = n
	oe_remark(p, i)
}

export fn oe_remove(var p &Parser, n UInt) Void {
	i := oe_index(p, n)

	if i != NONE {
		p.oe.remove(i)
		oe_remark(p, i)
	}
}

// The position of the last occurrence of `n` in the open elements, or `NONE`.
export fn oe_index(p &Parser, n UInt) UInt {
	return p.oe.last_index_of(n) or NONE
}

export fn afe_index(p &Parser, n UInt) UInt {
	return p.afe.last_index_of(n) or NONE
}

export fn afe_remove(var p &Parser, n UInt) Void {
	i := afe_index(p, n)
	if i != NONE { p.afe.remove(i) }
}

export fn afe_truncate_pop(var p &Parser) UInt {
	r := p.afe.pop()
	return r or NONE
}

// Whether an HTML element with the atom is open.
export fn oe_contains(p &Parser, atom Int) Bool {
	return p.oe.any(n => p.nodes[n].atom == atom and p.nodes[n].ns == NS_HTML)
}

export fn is_special_element(p &Parser, n UInt) Bool {
	a := p.nodes[n].atom
	v := p.nodes[n].ns
	if v == NS_HTML { return is_special_atom(a) }
	if v == NS_MATH { return is_math_stop(a) }

	return is_svg_stop(a)
}

export fn delegate(var p &Parser, im InsertionMode) Bool {
	p.delegate_im = im
	return false
}

export fn imply(var p &Parser, ty, atom Int) Bool {
	p.implied_ty = ty
	p.implied_atom = atom
	return false
}

// Public identifiers that put the document in quirks mode on their own.
QUIRKY_EXACT := [
	"-//w3o//dtd w3 html strict 3.0//en//", "-/w3d/dtd html 4.0 transitional/en", "html"
]
// Public identifier prefixes that put the document in quirks mode without a system
// identifier.
QUIRKY_WITHOUT_SYSTEM := [
	"-//w3c//dtd html 4.01 frameset//", "-//w3c//dtd html 4.01 transitional//"
]
// The system identifier that puts the document in quirks mode.
QUIRKY_SYSTEM := "http://www.ibm.com/data/dtd/v11/ibmxhtml1-transitional.dtd"

// The public and system identifiers read from a doctype, and how far the scan got.
type DoctypeIds {
	// The identifiers read so far: `public` and `system` with their values.
	found List[Attr] = []
	// The keyword being read: `public`, `system`, or empty once both are read.
	key String = ""
	pos UInt = 0
}

// The first position at or after `pos` that is not whitespace.
fn skip_whitespace(b &Bytes, size, pos UInt) UInt {
	var at = pos
	while at < size and is_space(b.get(at).to_int()) {
		at += 1
	}
	return at
}

// Reads one quoted identifier for the current keyword; false when none follows.
fn read_identifier(b &Bytes, size UInt, var ids &DoctypeIds) Bool {
	ids.pos = skip_whitespace(b, size, ids.pos)

	if ids.pos >= size {
		if ids.key == "system" and not ids.found.is_empty() { ids.key = "" }
		return false
	}

	quote := b.get(ids.pos)
	if quote != b'"' and quote != b'\'' { return false }

	start := ids.pos + 1
	end := b.view(0, size).index_of_byte(quote, start) or size
	ids.found.append(Attr(
		key: ids.key.clone(), value: b.view(start, end).decode_utf8() or "", ns: ""
	))
	ids.pos = size.min(end + 1)
	ids.key = if ids.key == "public" { "system" } else { "" }
	return true
}

// Reads the `public` and `system` identifiers that follow the name, starting at the
// keyword.
fn read_identifiers(b &Bytes, size, pos UInt) DoctypeIds {
	var ids = DoctypeIds()
	ids.key = lower_scalars(b.view(pos, pos + 6).decode_utf8() or "")
	ids.pos = pos + 6
	if not valid_boundary(b, ids.pos) { ids.pos = size }
	if ids.key == "" { ids.key = "?" }
	while ids.key == "public" or ids.key == "system" {
		if not read_identifier(b, size, ids) { break }
	}
	return ids
}

// Whether a public identifier puts the document in quirks mode, given how many
// identifiers there are.
fn public_id_quirky(public_id &String, count UInt) Bool {
	if (
		QUIRKY_EXACT.contains(public_id)
		or QUIRKY_IDS.any(id => public_id.starts_with(id))
	) {
		return true
	}
	return count == 1 and QUIRKY_WITHOUT_SYSTEM.any(id => public_id.starts_with(id))
}

// Whether the identifiers put the document in quirks mode.
fn identifiers_quirky(found &List[Attr]) Bool {
	if found.is_empty() { return false }

	first := found[0]
	if (
		first.key == "public"
		and public_id_quirky(lower_scalars(first.value), found.length())
	) {
		return true
	}

	last := found[found.length() - 1]
	return last.key == "system" and last.value.ascii_equal_fold(QUIRKY_SYSTEM)
}

// Parses the contents of a doctype token into a doctype node under the document,
// returning whether it puts the document in quirks mode.
export fn add_doctype(var p &Parser, text &String) Bool {
	b := text.view_bytes()
	size := b.length()
	var space UInt = 0
	while space < size and not is_space(b.get(space).to_int()) {
		space += 1
	}

	low_name := lower_scalars(b.view(0, space).decode_utf8() or "")
	node := alloc(p, K_DOCTYPE, 0, low_name.clone())
	append_child(p, 1, node)

	pos := skip_whitespace(b, size, space)
	if size - pos < 6 { return low_name != "html" or pos < size }

	ids := read_identifiers(b, size, pos)
	p.nodes[node].attrs = ids.found.clone()

	tail := skip_whitespace(b, size, ids.pos)
	if ids.key != "" or tail < size { return true }

	return low_name != "html" or identifiers_quirky(ids.found)
}
