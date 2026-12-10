import (
	Bytes from "@std/bytes.ms",

	A_BUTTON, A_P, atom_name from "@std/internal/html/atoms.ms",
	is_math_stop,
	is_special_atom,
	is_svg_stop,
	stop_atom from "@std/internal/html/atomsets.ms",
	K_DOCUMENT, K_MARKER, NS_HTML, NS_MATH from "@std/internal/html/consts.ms",
)

// A position or id that is absent.
export NONE UInt := 18446744073709551615

// The tree is stored as flat arrays indexed by node id: node 0 is the formatting-list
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
	attr_ks List[UInt] = []
	attr_ke List[UInt] = []
	attr_vs List[UInt] = []
	attr_ve List[UInt] = []
	raw_tag Int = 0
	raw_name Bytes = Bytes(values: [])
	text_is_raw, convert_nul, allow_cdata Bool = false
	// The current token. A tag's name is `tok_atom`, or `tok_data` when it has no atom;
	// attributes are the first `tok_n` entries of the three lists.
	tok_ty, tok_atom Int = 0
	tok_data String = ""
	tok_n UInt = 0
	tok_keys List[String] = []
	tok_vals List[String] = []
	tok_nss List[String] = []
	has_self_closing Bool = false
	// The tree.
	kind List[Int] = [K_MARKER, K_DOCUMENT]
	atom List[Int] = [0, 0]
	data List[String] = ["", ""]
	ns List[Int] = [0, 0]
	parent List[UInt] = [NONE, NONE]
	first List[UInt] = [NONE, NONE]
	last List[UInt] = [NONE, NONE]
	prev List[UInt] = [NONE, NONE]
	next List[UInt] = [NONE, NONE]
	attr_start List[UInt] = [0, 0]
	attr_count List[UInt] = [0, 0]
	akey List[String] = []
	aval List[String] = []
	ans List[String] = []
	// Open elements. For each entry, `oe_p` and `oe_stop` hold the index plus one of
	// the nearest open `p` and of the nearest button-scope boundary at or below that
	// entry (0 for none), so "is a `p` open in button scope" needs no stack walk.
	oe List[UInt] = []
	oe_p List[UInt] = []
	oe_stop List[UInt] = []
	afe List[UInt] = []
	head, form UInt = NONE
	frameset_ok Bool = true
	template_stack List[Int] = []
	im Int = 0
	// Requests from an insertion mode to the driver: a mode to run next, or an implied
	// token.
	delegate_im Int = -1
	implied_ty, implied_atom Int = 0
	// The atom of the start tag just read, or -1; `load_token` uses it once.
	tag_atom, original_im Int = -1
	foster_parenting, quirks Bool = false
}

// The name of an element node.
export fn tag_name(p &Parser, n UInt) String {
	a := p.atom[n]
	if a != 0 { return atom_name(a) }

	return p.data[n].clone()
}

// The name of the current tag token.
export fn tok_name(p &Parser) String {
	if p.tok_atom != 0 { return atom_name(p.tok_atom) }
	return p.tok_data.clone()
}

export fn alloc(var p &Parser, kind, atom Int, data &String) UInt {
	id := p.kind.length()
	p.kind.append(kind)
	p.atom.append(atom)
	p.data.append(data.clone())
	p.ns.append(0)
	p.parent.append(NONE)
	p.first.append(NONE)
	p.last.append(NONE)
	p.prev.append(NONE)
	p.next.append(NONE)
	p.attr_start.append(p.akey.length())
	p.attr_count.append(0)
	return id
}

// Links `child` before `old` under `parent`; `old` of `NONE` appends.
export fn insert_before(var p &Parser, parent, child, old UInt) Void {
	var before UInt = p.last[parent]
	var after UInt = NONE

	if old != NONE {
		before = p.prev[old]
		after = old
	}

	if before != NONE {
		p.next[before] = child
	} else {
		p.first[parent] = child
	}

	if after != NONE {
		p.prev[after] = child
	} else {
		p.last[parent] = child
	}

	p.parent[child] = parent
	p.prev[child] = before
	p.next[child] = after
}

export fn append_child(var p &Parser, parent, child UInt) Void {
	insert_before(p, parent, child, NONE)
}

export fn remove_child(var p &Parser, parent, child UInt) Void {
	before := p.prev[child]
	after := p.next[child]
	if p.first[parent] == child { p.first[parent] = after }
	if after != NONE { p.prev[after] = before }
	if p.last[parent] == child { p.last[parent] = before }
	if before != NONE { p.next[before] = after }
	p.parent[child] = NONE
	p.prev[child] = NONE
	p.next[child] = NONE
}

export fn detach(var p &Parser, child UInt) Void {
	pp := p.parent[child]
	if pp != NONE { remove_child(p, pp, child) }
}

export fn reparent_children(var p &Parser, dst, src UInt) Void {
	while p.first[src] != NONE {
		child := p.first[src]
		remove_child(p, src, child)
		append_child(p, dst, child)
	}
}

// A copy of the node's type, atom, name and attributes (not its namespace).
export fn clone_node(var p &Parser, n UInt) UInt {
	id := alloc(p, p.kind[n], p.atom[n], p.data[n].clone())
	start := p.attr_start[n]
	count := p.attr_count[n]

	for i in 0..count {
		p.akey.append(p.akey[start + i].clone())
		p.aval.append(p.aval[start + i].clone())
		p.ans.append(p.ans[start + i].clone())
	}

	p.attr_count[id] = count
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
	return p.atom[top(p)]
}

export fn oe_top_atom(p &Parser) Int {
	n := p.oe.length()
	if n == 0 { return 0 }

	return p.atom[p.oe[n - 1]]
}

// Computes the scope marks of open element `i` from the entry below it.
export fn mark(var p &Parser, i UInt) Void {
	n := p.oe[i]
	html := p.ns[n] == NS_HTML
	a := p.atom[n]
	var below_p UInt = 0
	var below_stop UInt = 0

	if i > 0 {
		below_p = p.oe_p[i - 1]
		below_stop = p.oe_stop[i - 1]
	}

	var pp UInt = below_p
	var stop UInt = below_stop
	if html and a == A_P { pp = i + 1 }
	if (html and a == A_BUTTON) or stop_atom(p.ns[n], a) { stop = i + 1 }

	if i < p.oe_p.length() {
		p.oe_p[i] = pp
		p.oe_stop[i] = stop
	} else {
		p.oe_p.append(pp)
		p.oe_stop.append(stop)
	}
}

export fn oe_remark(var p &Parser, start UInt) Void {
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
		if p.atom[n] == atom and p.ns[n] == NS_HTML { return true }
	}
	return false
}

export fn is_special_element(p &Parser, n UInt) Bool {
	a := p.atom[n]
	v := p.ns[n]
	if v == NS_HTML { return is_special_atom(a) }
	if v == NS_MATH { return is_math_stop(a) }

	return is_svg_stop(a)
}

export fn delegate(var p &Parser, im Int) Bool {
	p.delegate_im = im
	return false
}

export fn imply(var p &Parser, ty, atom Int) Bool {
	p.implied_ty = ty
	p.implied_atom = atom
	return false
}
