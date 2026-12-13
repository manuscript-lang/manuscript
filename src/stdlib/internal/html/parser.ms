import (
	Bytes from "@std/bytes.ms",

	A_BUTTON, A_P, atom_name from "@std/internal/html/atoms.ms",
	is_math_stop, is_special_atom, is_svg_stop,
	stop_atom from "@std/internal/html/atomsets.ms",
	InsertionMode, K_DOCUMENT, K_MARKER, NS_HTML,
	NS_MATH from "@std/internal/html/consts.ms",
)

// A position or id that is absent.
export NONE UInt := 18446744073709551615

// Where an attribute of the tag being read is in the source: its name and its value.
export type AttrSpan {
	key_start, key_end, value_start, value_end UInt
}

// An attribute: its name, value and namespace (empty for none).
export type Attr {
	key, value, ns String
}

// A tree node. `parent`, `first`, `last`, `prev` and `next` are node ids or `NONE`.
export type Node {
	kind, atom, ns Int
	data String
	parent, first, last, prev, next UInt
	attrs List[Attr]
}

fn new_node(kind, atom Int, data &String) Node {
	return Node(
		kind: kind, atom: atom, ns: 0, data: data.clone(), parent: NONE, first: NONE,
		last: NONE, prev: NONE, next: NONE, attrs: []
	)
}

// The tree is a list of nodes indexed by node id: node 0 is the formatting-list
// marker and node 1 the document. The open elements (`oe`) and the active formatting
// elements (`afe`) are lists of node ids. An element's name is its atom (see the
// generated tables), or its `data` text when the tag is not a known atom.
export type Parser {
	src Bytes
	size, max_open UInt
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
	nodes List[Node] = [new_node(K_MARKER, 0, ""), new_node(K_DOCUMENT, 0, "")]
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

export fn alloc(var p &Parser, kind, atom Int, data &String) UInt {
	id := p.nodes.length()
	p.nodes.append(new_node(kind, atom, data))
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

export fn oe_top_atom(p &Parser) Int {
	n := p.oe.length()
	if n == 0 { return 0 }

	return p.nodes[p.oe[n - 1]].atom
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
	var i UInt = p.oe.length()

	while i > 0 {
		i -= 1
		if p.oe[i] == n { return i }
	}

	return NONE
}

export fn afe_index(p &Parser, n UInt) UInt {
	var i UInt = p.afe.length()

	while i > 0 {
		i -= 1
		if p.afe[i] == n { return i }
	}

	return NONE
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
	for n in p.oe {
		if p.nodes[n].atom == atom and p.nodes[n].ns == NS_HTML { return true }
	}
	return false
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
