import (
	A_BODY,
	A_CAPTION,
	A_COLGROUP,
	A_FRAMESET,
	A_HEAD,
	A_HTML,
	A_P,
	A_SELECT,
	A_TABLE,
	A_TBODY,
	A_TD,
	A_TEMPLATE,
	A_TFOOT,
	A_TH,
	A_THEAD,
	A_TR from "@std/internal/html/atoms.ms",
	is_table_context from "@std/internal/html/atomsets.ms",
	IM_AFTER_HEAD,
	IM_BEFORE_HEAD,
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
	IM_TEXT,
	K_COMMENT,
	K_ELEMENT,
	K_MARKER,
	K_TEXT,
	NS_HTML,
	RAW_NONE,
	SCOPE_BUTTON,
	T_START from "@std/internal/html/consts.ms",
	NONE,
	Parser,
	afe_remove,
	afe_truncate_pop,
	alloc,
	append_child,
	clone_node,
	insert_before,
	oe_index,
	oe_push,
	top,
	top_atom from "@std/internal/html/parser.ms",
	pop_until from "@std/internal/html/stack.ms",
	ascii_equal_fold, trim_left_len from "@std/internal/html/text.ms",
)

export fn parse_generic_raw_text_element(var p &Parser) Void {
	add_element(p)
	p.original_im = p.im
	p.im = IM_TEXT
}

export fn add_child(var p &Parser, n UInt) Void {
	if should_foster_parent(p) {
		foster_parent(p, n)
	} else {
		append_child(p, top(p), n)
	}

	if p.kind[n] == K_ELEMENT {
		oe_push(p, n)
	}
}

export fn should_foster_parent(p &Parser) Bool {
	return p.foster_parenting and is_table_context(top_atom(p))
}

export fn oe_last_atom(p &Parser, atom Int) UInt {
	var i UInt = p.oe.length()

	while i > 0 {
		i -= 1
		if p.atom[p.oe[i]] == atom { return i }
	}

	return NONE
}

// The open template that takes foster-parented nodes instead of the table, or `NONE`.
fn foster_template(p &Parser, table_i UInt) UInt {
	template_j := oe_last_atom(p, A_TEMPLATE)
	if template_j != NONE and (table_i == NONE or template_j > table_i) {
		return p.oe[template_j]
	}

	return NONE
}

// The parent that foster-parented nodes go under, for the table at open-element index
// `table_i`.
fn foster_parent_of(p &Parser, table, table_i UInt) UInt {
	if table == NONE { return p.oe[0] }
	if p.parent[table] != NONE { return p.parent[table] }

	return p.oe[table_i - 1]
}

export fn foster_parent(var p &Parser, n UInt) Void {
	table_i := oe_last_atom(p, A_TABLE)
	template := foster_template(p, table_i)

	if template != NONE {
		append_child(p, template, n)
		return
	}

	var table UInt = NONE
	if table_i != NONE { table = p.oe[table_i] }

	parent := foster_parent_of(p, table, table_i)
	var before UInt = p.last[parent]
	if table != NONE { before = p.prev[table] }

	if before != NONE and p.kind[before] == K_TEXT and p.kind[n] == K_TEXT {
		p.data[before] = p.data[before].concat(p.data[n])
		p.data[n] = ""
		return
	}

	insert_before(p, parent, n, table)
}

export fn add_text(var p &Parser, text &String) Void {
	if text == "" { return }

	if should_foster_parent(p) {
		n := alloc(p, K_TEXT, 0, text)
		foster_parent(p, n)
		return
	}

	t := top(p)
	l := p.last[t]

	if l != NONE and p.kind[l] == K_TEXT {
		p.data[l] = p.data[l].concat(text)
		return
	}

	n := alloc(p, K_TEXT, 0, text)
	add_child(p, n)
}

export fn add_comment(var p &Parser) Void {
	n := alloc(p, K_COMMENT, 0, p.tok_data.clone())
	add_child(p, n)
}

export fn append_doc_comment(var p &Parser) Void {
	n := alloc(p, K_COMMENT, 0, p.tok_data.clone())
	append_child(p, 1, n)
}

// Copies the current token's attributes onto node `id`, which has none yet.
export fn set_token_attributes(var p &Parser, id UInt) Void {
	p.attr_start[id] = p.akey.length()

	for i in 0..p.tok_n {
		p.akey.append(p.tok_keys[i].clone())
		p.aval.append(p.tok_vals[i].clone())
		p.ans.append(p.tok_nss[i].clone())
	}

	p.attr_count[id] = p.tok_n
}

export fn add_element(var p &Parser) Void {
	data := if p.tok_atom == 0 { p.tok_data.clone() } else { "" }
	id := alloc(p, K_ELEMENT, p.tok_atom, data)
	if p.tok_n > 0 { set_token_attributes(p, id) }
	add_child(p, id)
}

// Whether node `n` and the current token have the same attributes (name, namespace and
// value), in any order.
export fn same_attributes(p &Parser, n UInt) Bool {
	count := p.attr_count[n]
	if count != p.tok_n { return false }

	start := p.attr_start[n]

	for i in 0..count {
		var found = false

		for j in 0..p.tok_n {
			if (
				p.akey[start + i] == p.tok_keys[j] and p.ans[start + i] == p.tok_nss[j]
				and p.aval[start + i] == p.tok_vals[j]
			) {
				found = true
				break
			}
		}

		if not found { return false }
	}

	return true
}

export fn add_formatting_element(var p &Parser) Void {
	tag_atom := p.tok_atom
	add_element(p)

	var identical = 0
	var i = p.afe.length()

	while i > 0 {
		i -= 1

		id := p.afe[i]
		if p.kind[id] == K_MARKER { break }
		if (
			p.kind[id] != K_ELEMENT or p.ns[id] != NS_HTML or p.atom[id] != tag_atom
			or not same_attributes(p, id)
		) {
			continue
		}

		identical += 1
		if identical >= 3 { afe_remove(p, id) }
	}

	p.afe.append(top(p))
}

export fn clear_active_formatting_elements(var p &Parser) Void {
	while true {
		n := afe_truncate_pop(p)
		if p.afe.is_empty() or n == NONE or p.kind[n] == K_MARKER { return }
	}
}

export fn reconstruct_active_formatting_elements(var p &Parser) Void {
	if p.afe.is_empty() { return }

	top := p.afe[p.afe.length() - 1]
	if p.kind[top] == K_MARKER or oe_index(p, top) != NONE { return }

	// Rewind to the entry after the last marker or open element.
	var i = p.afe.length() - 1

	while i > 0 {
		n := p.afe[i - 1]
		if p.kind[n] == K_MARKER or oe_index(p, n) != NONE { break }

		i -= 1
	}

	while true {
		clone := clone_node(p, p.afe[i])
		add_child(p, clone)
		p.afe[i] = clone
		if i == p.afe.length() - 1 { break }

		i += 1
	}
}

// Open elements that select an insertion mode by name alone, and the modes they select.
RESET_ATOMS := [
	A_TD, A_TH, A_TR, A_TBODY, A_THEAD, A_TFOOT, A_CAPTION, A_COLGROUP, A_TABLE, A_HEAD,
	A_BODY, A_FRAMESET
]
RESET_MODES := [
	IM_IN_CELL, IM_IN_CELL, IM_IN_ROW, IM_IN_TABLE_BODY, IM_IN_TABLE_BODY,
	IM_IN_TABLE_BODY, IM_IN_CAPTION, IM_IN_COLUMN_GROUP, IM_IN_TABLE, IM_IN_HEAD,
	IM_IN_BODY, IM_IN_FRAMESET
]

// The insertion mode for a select open element: in a table unless a template
// intervenes.
fn select_mode(p &Parser, n UInt) Int {
	first := p.oe[0]
	var ancestor UInt = n

	while ancestor != first {
		idx := oe_index(p, ancestor)
		var at UInt = 0
		if idx != NONE and idx > 0 { at = idx - 1 }
		ancestor = p.oe[at]

		anc := p.atom[ancestor]
		if anc == A_TEMPLATE { return IM_IN_SELECT }
		if anc == A_TABLE { return IM_IN_SELECT_IN_TABLE }
	}

	return IM_IN_SELECT
}

// The insertion mode for an open template: its own, or in body without one; -1 for
// foreign.
fn template_mode(p &Parser, n UInt) Int {
	if p.ns[n] != NS_HTML { return -1 }
	if p.template_stack.is_empty() { return IM_IN_BODY }

	return p.template_stack[p.template_stack.length() - 1]
}

// The insertion mode the open element at index `i` selects, or -1 to keep looking.
fn mode_of_open_element(p &Parser, i UInt) Int {
	n := p.oe[i]
	a := p.atom[n]
	if a == A_SELECT and i > 0 { return select_mode(p, n) }
	if a == A_SELECT { return IM_IN_SELECT }
	if a == A_TEMPLATE { return template_mode(p, n) }

	if a == A_HTML {
		if p.head == NONE { return IM_BEFORE_HEAD }
		return IM_AFTER_HEAD
	}

	for k in 0..RESET_ATOMS.length() {
		if RESET_ATOMS[k] == a { return RESET_MODES[k] }
	}
	if i == 0 { return IM_IN_BODY }

	return -1
}

export fn reset_insertion_mode(var p &Parser) Void {
	var i UInt = p.oe.length()

	while i > 0 {
		i -= 1

		mode := mode_of_open_element(p, i)

		if mode >= 0 {
			p.im = mode
			return
		}
	}
}

// Adds the current token's attributes that node `dst` lacks, after its own.
export fn copy_attributes(var p &Parser, dst UInt) Void {
	if p.tok_n == 0 { return }

	count := p.attr_count[dst]
	start := p.attr_start[dst]
	var keys List[String] = []
	var vals List[String] = []
	var nss List[String] = []

	for i in 0..count {
		keys.append(p.akey[start + i].clone())
		vals.append(p.aval[start + i].clone())
		nss.append(p.ans[start + i].clone())
	}

	for j in 0..p.tok_n {
		var present = false

		for i in 0..count {
			if p.akey[start + i] == p.tok_keys[j] {
				present = true
				break
			}
		}

		if not present {
			keys.append(p.tok_keys[j].clone())
			vals.append(p.tok_vals[j].clone())
			nss.append(p.tok_nss[j].clone())
		}
	}

	p.attr_start[dst] = p.akey.length()
	p.attr_count[dst] = keys.length()

	for k in 0..keys.length() {
		p.akey.append(keys[k].clone())
		p.aval.append(vals[k].clone())
		p.ans.append(nss[k].clone())
	}
}

export fn tok_attr_is_hidden_input(p &Parser) Bool {
	for i in 0..p.tok_n {
		if p.tok_keys[i] == "type" and ascii_equal_fold(p.tok_vals[i], "hidden") {
			return true
		}
	}
	return false
}

export fn next_is_not_raw_text(var p &Parser) Void {
	p.raw_tag = RAW_NONE
}

export fn pop_p(var p &Parser) Void {
	void pop_until(p, SCOPE_BUTTON, A_P, -1, -1)
}

// Splits leading whitespace off a text token and adds it; true when nothing remains.
export fn add_leading_whitespace(var p &Parser) Bool {
	d := p.tok_data.clone()
	cut := trim_left_len(d)

	if cut > 0 {
		ws := d.view(0, cut).clone()
		add_text(p, ws)
		if cut == d.length() { return true }

		p.tok_data = d.view(cut, d.length()).clone()
	}

	return false
}

export fn trim_tok_left(var p &Parser) Bool {
	cut := trim_left_len(p.tok_data)
	if cut > 0 {
		p.tok_data = p.tok_data.view(cut, p.tok_data.length()).clone()
	}
	return p.tok_data == ""
}

export fn set_template_top(var p &Parser, im Int) Void {
	void p.template_stack.pop()
	p.template_stack.append(im)
	p.im = im
}

// The whitespace of the current text token; the framesets keep only that.
export fn tok_whitespace_only(p &Parser) String {
	var out = ""
	for c in p.tok_data.chars() {
		if c == " " or c == "\t" or c == "\n" or c == "\u{C}" or c == "\r" { out += c }
	}
	return out
}

// Inserts an element with no attributes for an implied start tag.
export fn add_implied_element(var p &Parser, atom Int) Void {
	real_ty := p.tok_ty
	real_atom := p.tok_atom
	real_data := p.tok_data.clone()
	real_n := p.tok_n
	p.tok_ty = T_START
	p.tok_atom = atom
	p.tok_data = ""
	p.tok_n = 0
	add_element(p)
	p.tok_ty = real_ty
	p.tok_atom = real_atom
	p.tok_data = real_data
	p.tok_n = real_n
}
