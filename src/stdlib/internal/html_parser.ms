import (
	Bytes from "@std/bytes.ms",

	A_BUTTON, A_P, atom_name from "@std/internal/html_atoms.ms",
	is_math_stop,
	is_special_atom,
	is_svg_stop,
	stop_atom from "@std/internal/html_atomsets.ms",
	K_DOCUMENT, K_MARKER, NS_HTML, NS_MATH from "@std/internal/html_consts.ms",
)

// The tree is stored as flat arrays indexed by node id: node 0 is the formatting-list
// marker and node 1 the document. The open elements (`oe`) and the active formatting
// elements (`afe`) are lists of node ids. An element's name is its atom (see the
// generated tables), or its `data` text when the tag is not a known atom.
export type Parser {
	src Bytes
	size, max_open Int
	exceeded Bool = false
	// Tokenizer state.
	eof Bool = false
	raw_start, raw_end, data_start, data_end, tt, pk_s, pk_e, pv_s, pv_e, attr_n Int = 0
	attr_ks List[Int] = []
	attr_ke List[Int] = []
	attr_vs List[Int] = []
	attr_ve List[Int] = []
	raw_tag Int = 0
	raw_name Bytes = Bytes(values: [])
	text_is_raw, convert_nul, allow_cdata Bool = false
	// The current token. A tag's name is `tok_atom`, or `tok_data` when it has no atom;
	// attributes are the first `tok_n` entries of the three lists.
	tok_ty, tok_atom Int = 0
	tok_data String = ""
	tok_n Int = 0
	tok_keys List[String] = []
	tok_vals List[String] = []
	tok_nss List[String] = []
	has_self_closing Bool = false
	// The tree.
	kind List[Int] = [K_MARKER, K_DOCUMENT]
	atom List[Int] = [0, 0]
	data List[String] = ["", ""]
	ns List[Int] = [0, 0]
	parent List[Int] = [-1, -1]
	first List[Int] = [-1, -1]
	last List[Int] = [-1, -1]
	prev List[Int] = [-1, -1]
	next List[Int] = [-1, -1]
	attr_start List[Int] = [0, 0]
	attr_count List[Int] = [0, 0]
	akey List[String] = []
	aval List[String] = []
	ans List[String] = []
	// Open elements. For each entry, `oe_p` and `oe_stop` hold the index plus one of
	// the nearest open `p` and of the nearest button-scope boundary at or below that
	// entry (0 for none), so "is a `p` open in button scope" needs no stack walk.
	oe List[Int] = []
	oe_p List[Int] = []
	oe_stop List[Int] = []
	afe List[Int] = []
	head, form Int = -1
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
export fn tag_name(p Parser, n Int) String {
	a := p.atom[n]
	if a != 0 { return atom_name(a) }

	return p.data[n].clone()
}

// The name of the current tag token.
export fn tok_name(p Parser) String {
	if p.tok_atom != 0 { return atom_name(p.tok_atom) }
	return p.tok_data.clone()
}

export fn alloc(var p Parser, kind, atom Int, data String) Int {
	id := p.kind.length()
	p.kind.append(kind)
	p.atom.append(atom)
	p.data.append(data.clone())
	p.ns.append(0)
	p.parent.append(-1)
	p.first.append(-1)
	p.last.append(-1)
	p.prev.append(-1)
	p.next.append(-1)
	p.attr_start.append(p.akey.length())
	p.attr_count.append(0)
	return id
}

// Links `child` before `old` under `parent`; `old` of -1 appends.
export fn insert_before(var p Parser, parent, child, old Int) Void {
	var before = p.last[parent]
	var after = -1

	if old >= 0 {
		before = p.prev[old]
		after = old
	}

	if before >= 0 {
		p.next[before] = child
	} else {
		p.first[parent] = child
	}

	if after >= 0 {
		p.prev[after] = child
	} else {
		p.last[parent] = child
	}

	p.parent[child] = parent
	p.prev[child] = before
	p.next[child] = after
}

export fn append_child(var p Parser, parent, child Int) Void {
	insert_before(p, parent, child, -1)
}

export fn remove_child(var p Parser, parent, child Int) Void {
	before := p.prev[child]
	after := p.next[child]
	if p.first[parent] == child { p.first[parent] = after }
	if after >= 0 { p.prev[after] = before }
	if p.last[parent] == child { p.last[parent] = before }
	if before >= 0 { p.next[before] = after }
	p.parent[child] = -1
	p.prev[child] = -1
	p.next[child] = -1
}

export fn detach(var p Parser, child Int) Void {
	pp := p.parent[child]
	if pp >= 0 { remove_child(p, pp, child) }
}

export fn reparent_children(var p Parser, dst, src Int) Void {
	while p.first[src] >= 0 {
		child := p.first[src]
		remove_child(p, src, child)
		append_child(p, dst, child)
	}
}

// A copy of the node's type, atom, name and attributes (not its namespace).
export fn clone_node(var p Parser, n Int) Int {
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

export fn oe_top(p Parser) Int {
	n := p.oe.length()
	if n == 0 { return -1 }

	return p.oe[n - 1]
}

export fn top(p Parser) Int {
	n := p.oe.length()
	if n == 0 { return 1 }

	return p.oe[n - 1]
}

export fn top_atom(p Parser) Int {
	return p.atom[top(p)]
}

export fn oe_top_atom(p Parser) Int {
	n := p.oe.length()
	if n == 0 { return 0 }

	return p.atom[p.oe[n - 1]]
}

// Computes the scope marks of open element `i` from the entry below it.
export fn mark(var p Parser, i Int) Void {
	n := p.oe[i]
	html := p.ns[n] == NS_HTML
	a := p.atom[n]
	var below_p = 0
	var below_stop = 0

	if i > 0 {
		below_p = p.oe_p[i - 1]
		below_stop = p.oe_stop[i - 1]
	}

	var pp = below_p
	var stop = below_stop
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

export fn oe_remark(var p Parser, start Int) Void {
	while p.oe_p.length() > start {
		p.oe_p.pop()
		p.oe_stop.pop()
	}

	for i in start..p.oe.length() {
		mark(p, i)
	}
}

export fn oe_push(var p Parser, n Int) Void {
	p.oe.append(n)
	mark(p, p.oe.length() - 1)
}

export fn oe_pop(var p Parser) Int {
	if p.oe.is_empty() { return -1 }

	p.oe_p.pop()
	p.oe_stop.pop()
	return p.oe.pop() or (-1)
}

export fn oe_truncate(var p Parser, len Int) Void {
	while p.oe.length() > len {
		p.oe.pop()
		p.oe_p.pop()
		p.oe_stop.pop()
	}
}

export fn oe_insert(var p Parser, at, n Int) Void {
	p.oe.insert(at, n)
	oe_remark(p, at)
}

export fn oe_set(var p Parser, i, n Int) Void {
	p.oe[i] = n
	oe_remark(p, i)
}

export fn oe_remove(var p Parser, n Int) Void {
	i := oe_index(p, n)

	if i >= 0 {
		p.oe.remove(i)
		oe_remark(p, i)
	}
}

// The position of the last occurrence of `n` in the open elements, or -1.
export fn oe_index(p Parser, n Int) Int {
	var i = p.oe.length() - 1

	while i >= 0 {
		if p.oe[i] == n { return i }

		i -= 1
	}

	return -1
}

export fn afe_index(p Parser, n Int) Int {
	var i = p.afe.length() - 1

	while i >= 0 {
		if p.afe[i] == n { return i }

		i -= 1
	}

	return -1
}

export fn afe_remove(var p Parser, n Int) Void {
	i := afe_index(p, n)
	if i >= 0 { p.afe.remove(i) }
}

export fn afe_truncate_pop(var p Parser) Int {
	r := p.afe.pop()
	return r or (-1)
}

// Whether an HTML element with the atom is open.
export fn oe_contains(p Parser, atom Int) Bool {
	for n in p.oe {
		if p.atom[n] == atom and p.ns[n] == NS_HTML { return true }
	}
	return false
}

export fn is_special_element(p Parser, n Int) Bool {
	a := p.atom[n]
	v := p.ns[n]
	if v == NS_HTML { return is_special_atom(a) }
	if v == NS_MATH { return is_math_stop(a) }

	return is_svg_stop(a)
}

export fn delegate(var p Parser, im Int) Bool {
	p.delegate_im = im
	return false
}

export fn imply(var p Parser, ty, atom Int) Bool {
	p.implied_ty = ty
	p.implied_atom = atom
	return false
}
