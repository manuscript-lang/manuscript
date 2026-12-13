import (
	A_ANNOTATION_XML, A_BODY, A_BUTTON, A_CAPTION, A_COLGROUP, A_FONT, A_FRAMESET,
	A_HEAD, A_HTML, A_MALIGNMARK, A_MGLYPH, A_OL, A_OPTGROUP, A_OPTION, A_P, A_SELECT,
	A_SVG, A_TABLE, A_TBODY, A_TD, A_TEMPLATE, A_TFOOT, A_TH, A_THEAD, A_TR, A_UL,
	atom_of_text, is_breakout_atom, is_implied_end, is_math_text_atom, is_svg_stop,
	is_table_context, stop_atom, tag_matches from "@std/internal/html/atoms.ms",
	NONE, Parser, afe_remove, afe_truncate_pop, alloc, append_child, clone_node,
	delegate, insert_before, oe_contains, oe_index, oe_pop, oe_push, oe_top,
	oe_truncate, tag_name, tok_name, top, top_atom from "@std/internal/html/parser.ms",
	InsertionMode, K_COMMENT, K_ELEMENT, K_MARKER, K_TEXT, NS_HTML, NS_MATH, NS_SVG,
	RAW_NONE, SCOPE_BUTTON, SCOPE_LIST_ITEM, SCOPE_SELECT, SCOPE_TABLE,
	SCOPE_TABLE_BODY, SCOPE_TABLE_ROW, T_COMMENT, T_END, T_ERROR, T_START, T_TEXT,
	is_blank, is_foreign_attribute, svg_attribute, svg_tag,
	trim_left_len from "@std/internal/html/text.ms",
	ascii_equal_fold from "@std/internal/text/ascii.ms",
)

// The index of the open `p` in button scope, or `NONE`, from the cached scope marks.
fn p_in_button_scope(p &Parser) UInt {
	top := p.oe.length() - 1
	mark_p := p.oe_p.get_or(top, 0)
	mark_stop := p.oe_stop.get_or(top, 0)
	if mark_p > mark_stop { return mark_p - 1 }

	return NONE
}

// Whether an HTML element with the atom ends a search in a scope beyond the default
// boundaries.
fn scope_blocks(s, a Int) Bool {
	if s == SCOPE_LIST_ITEM { return a == A_OL or a == A_UL }
	if s == SCOPE_BUTTON { return a == A_BUTTON }
	if s == SCOPE_TABLE { return a == A_HTML or a == A_TABLE or a == A_TEMPLATE }
	if s == SCOPE_SELECT { return a != A_OPTGROUP and a != A_OPTION }

	return false
}

// The index of the nearest open element matching one of the atoms (-2 as the first atom
// matches any heading) before a boundary of the scope, or `NONE`.
export fn scope_index(p &Parser, s, m1, m2, m3 Int) UInt {
	if s == SCOPE_BUTTON and m1 == A_P and m2 == -1 { return p_in_button_scope(p) }

	var i = p.oe.length()

	while i > 0 {
		i -= 1

		n := p.oe[i]
		a := p.nodes[n].atom
		v := p.nodes[n].ns

		if v == NS_HTML {
			if tag_matches(a, m1, m2, m3) { return i }
			if scope_blocks(s, a) { return NONE }
		}

		if s <= SCOPE_BUTTON and stop_atom(v, a) { return NONE }
	}

	return NONE
}

export fn pop_until(var p &Parser, s, m1, m2, m3 Int) Bool {
	i := scope_index(p, s, m1, m2, m3)
	if i == NONE { return false }

	oe_truncate(p, i)
	return true
}

export fn element_in_scope(p &Parser, s, m1, m2, m3 Int) Bool {
	return scope_index(p, s, m1, m2, m3) != NONE
}

// Whether an element with the atom is where clearing the stack to a table context
// stops.
fn context_stop(s, a Int) Bool {
	if a == A_HTML or a == A_TEMPLATE {
		return s == SCOPE_TABLE or s == SCOPE_TABLE_ROW or s == SCOPE_TABLE_BODY
	}
	if s == SCOPE_TABLE { return a == A_TABLE }
	if s == SCOPE_TABLE_ROW { return a == A_TR }
	if s == SCOPE_TABLE_BODY { return a == A_TBODY or a == A_TFOOT or a == A_THEAD }

	return false
}

export fn clear_stack_to_context(var p &Parser, s Int) Void {
	var i = p.oe.length()

	while i > 0 {
		i -= 1

		if context_stop(s, p.nodes[p.oe[i]].atom) {
			oe_truncate(p, i + 1)
			return
		}
	}
}

// Pops elements whose end tags are implied, stopping before an element with atom
// `skip_atom` (-1 for none).
export fn generate_implied_end_tags(var p &Parser, skip_atom Int) Void {
	var i = p.oe.length()

	while i > 0 {
		n := p.oe[i - 1]
		if p.nodes[n].kind != K_ELEMENT { break }

		a := p.nodes[n].atom
		if not is_implied_end(a) { break }
		if a == skip_atom { break }

		i -= 1
	}

	oe_truncate(p, i)
}

export fn parse_generic_raw_text_element(var p &Parser) Void {
	add_element(p)
	p.original_im = p.im
	p.im = InsertionMode.Text
}

fn add_child(var p &Parser, n UInt) Void {
	if should_foster_parent(p) {
		foster_parent(p, n)
	} else {
		append_child(p, top(p), n)
	}

	if p.nodes[n].kind == K_ELEMENT {
		oe_push(p, n)
	}
}

fn should_foster_parent(p &Parser) Bool {
	return p.foster_parenting and is_table_context(top_atom(p))
}

export fn oe_last_atom(p &Parser, atom Int) UInt {
	var i UInt = p.oe.length()

	while i > 0 {
		i -= 1
		if p.nodes[p.oe[i]].atom == atom { return i }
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
	if p.nodes[table].parent != NONE { return p.nodes[table].parent }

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
	var before UInt = p.nodes[parent].last
	if table != NONE { before = p.nodes[table].prev }

	if before != NONE and p.nodes[before].kind == K_TEXT and p.nodes[n].kind == K_TEXT {
		p.nodes[before].data = p.nodes[before].data.concat(p.nodes[n].data)
		p.nodes[n].data = ""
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
	l := p.nodes[t].last

	if l != NONE and p.nodes[l].kind == K_TEXT {
		p.nodes[l].data = p.nodes[l].data.concat(text)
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

export fn add_element(var p &Parser) Void {
	data := if p.tok_atom == 0 { p.tok_data } else { "" }
	id := alloc(p, K_ELEMENT, p.tok_atom, data)
	if p.tok_n > 0 { p.nodes[id].attrs = p.tok_attrs.take(p.tok_n) }
	add_child(p, id)
}

// Whether node `n` and the current token have the same attributes (name, namespace and
// value), in any order.
fn same_attributes(p &Parser, n UInt) Bool {
	count := p.nodes[n].attrs.length()
	if count != p.tok_n { return false }

	for i in 0..count {
		var found = false

		for j in 0..p.tok_n {
			if p.nodes[n].attrs[i] == p.tok_attrs[j] {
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
		if p.nodes[id].kind == K_MARKER { break }
		if (
			p.nodes[id].kind != K_ELEMENT or p.nodes[id].ns != NS_HTML
			or p.nodes[id].atom != tag_atom or not same_attributes(p, id)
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
		if p.afe.is_empty() or n == NONE or p.nodes[n].kind == K_MARKER { return }
	}
}

export fn reconstruct_active_formatting_elements(var p &Parser) Void {
	if p.afe.is_empty() { return }

	top := p.afe[p.afe.length() - 1]
	if p.nodes[top].kind == K_MARKER or oe_index(p, top) != NONE { return }

	// Rewind to the entry after the last marker or open element.
	var i = p.afe.length() - 1

	while i > 0 {
		n := p.afe[i - 1]
		if p.nodes[n].kind == K_MARKER or oe_index(p, n) != NONE { break }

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
RESET_MODES Map[Int, InsertionMode] := {
	A_TD: InsertionMode.InCell, A_TH: InsertionMode.InCell, A_TR: InsertionMode.InRow,
	A_TBODY: InsertionMode.InTableBody, A_THEAD: InsertionMode.InTableBody,
	A_TFOOT: InsertionMode.InTableBody, A_CAPTION: InsertionMode.InCaption,
	A_COLGROUP: InsertionMode.InColumnGroup, A_TABLE: InsertionMode.InTable,
	A_HEAD: InsertionMode.InHead, A_BODY: InsertionMode.InBody,
	A_FRAMESET: InsertionMode.InFrameset
}

// The insertion mode for a select open element: in a table unless a template
// intervenes.
fn select_mode(p &Parser, n UInt) InsertionMode {
	first := p.oe[0]
	var ancestor UInt = n

	while ancestor != first {
		idx := oe_index(p, ancestor)
		var at UInt = 0
		if idx != NONE and idx > 0 { at = idx - 1 }
		ancestor = p.oe[at]

		anc := p.nodes[ancestor].atom
		if anc == A_TEMPLATE { return InsertionMode.InSelect }
		if anc == A_TABLE { return InsertionMode.InSelectInTable }
	}

	return InsertionMode.InSelect
}

// The insertion mode for an open template: its own, or in body without one; -1 for
// foreign.
fn template_mode(p &Parser, n UInt) InsertionMode? {
	if p.nodes[n].ns != NS_HTML { return null }
	if p.template_stack.is_empty() { return InsertionMode.InBody }

	return p.template_stack[p.template_stack.length() - 1]
}

// The insertion mode the open element at index `i` selects, or null to keep looking.
fn mode_of_open_element(p &Parser, i UInt) InsertionMode? {
	n := p.oe[i]
	a := p.nodes[n].atom
	if a == A_SELECT and i > 0 { return select_mode(p, n) }
	if a == A_SELECT { return InsertionMode.InSelect }
	if a == A_TEMPLATE { return template_mode(p, n) }

	if a == A_HTML {
		if p.head == NONE { return InsertionMode.BeforeHead }
		return InsertionMode.AfterHead
	}

	reset := RESET_MODES.get(a)
	if reset != null { return reset.clone() }
	if i == 0 { return InsertionMode.InBody }

	return null
}

export fn reset_insertion_mode(var p &Parser) Void {
	var i UInt = p.oe.length()

	while i > 0 {
		i -= 1

		mode := mode_of_open_element(p, i)

		if mode != null {
			p.im = mode
			return
		}
	}
}

// Adds the current token's attributes that node `dst` lacks, after its own.
export fn copy_attributes(var p &Parser, dst UInt) Void {
	count := p.nodes[dst].attrs.length()

	for j in 0..p.tok_n {
		var present = false

		for i in 0..count {
			if p.nodes[dst].attrs[i].key == p.tok_attrs[j].key {
				present = true
				break
			}
		}

		if not present { p.nodes[dst].attrs.append(p.tok_attrs[j].clone()) }
	}
}

export fn tok_attr_is_hidden_input(p &Parser) Bool {
	for i in 0..p.tok_n {
		if (
			p.tok_attrs[i].key == "type"
			and ascii_equal_fold(p.tok_attrs[i].value, "hidden")
		) {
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
		ws := d.view(0, cut)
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

export fn set_template_top(var p &Parser, im InsertionMode) Void {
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

// Closes the nearest HTML template element, resetting the insertion mode.
export fn close_template(var p &Parser, consumed Bool) Bool {
	if not oe_contains(p, A_TEMPLATE) { return true }

	generate_implied_end_tags(p, -1)

	var i = p.oe.length()

	while i > 0 {
		i -= 1

		n := p.oe[i]

		if p.nodes[n].ns == NS_HTML and p.nodes[n].atom == A_TEMPLATE {
			oe_truncate(p, i)
			break
		}
	}

	clear_active_formatting_elements(p)
	void p.template_stack.pop()
	reset_insertion_mode(p)
	return consumed
}

// Inserts an element with no attributes for an implied start tag.
export fn add_implied_element(var p &Parser, atom Int) Void {
	add_child(p, alloc(p, K_ELEMENT, atom, ""))
}

export fn adjust_math_attributes(var p &Parser) Void {
	for i in 0..p.tok_n {
		if p.tok_attrs[i].key == "definitionurl" {
			p.tok_attrs[i].key = "definitionURL"
		}
	}
}

export fn adjust_svg_attributes(var p &Parser) Void {
	for i in 0..p.tok_n {
		adjusted := svg_attribute(p.tok_attrs[i].key)
		if adjusted != "" { p.tok_attrs[i].key = adjusted }
	}
}

// Splits the prefix of the namespaced attribute names off into their namespace.
export fn adjust_foreign_attributes(var p &Parser) Void {
	for i in 0..p.tok_n {
		key := p.tok_attrs[i].key
		if not key.starts_with("x") or not is_foreign_attribute(key) { continue }

		colon := key.index_of(":")

		if colon != null {
			at := colon
			p.tok_attrs[i].ns = key.view(0, at).clone()
			p.tok_attrs[i].key = key.view(at + 1, key.length()).clone()
		}
	}
}

fn html_integration_point(p &Parser, n UInt) Bool {
	if p.nodes[n].kind != K_ELEMENT { return false }

	if p.nodes[n].ns == NS_MATH {
		if p.nodes[n].atom != A_ANNOTATION_XML { return false }

		for attr in p.nodes[n].attrs {
			if attr.key != "encoding" { continue }

			value := attr.value
			if (
				ascii_equal_fold(value, "text/html")
				or ascii_equal_fold(value, "application/xhtml+xml")
			) {
				return true
			}
		}

		return false
	}

	if p.nodes[n].ns == NS_SVG { return is_svg_stop(p.nodes[n].atom) }

	return false
}

fn math_text_integration_point(p &Parser, n UInt) Bool {
	return p.nodes[n].ns == NS_MATH and is_math_text_atom(p.nodes[n].atom)
}

fn tok_font_has_style_attribute(p &Parser) Bool {
	for i in 0..p.tok_n {
		key := p.tok_attrs[i].key
		if key == "color" or key == "face" or key == "size" { return true }
	}

	return false
}

// Text in foreign content: NUL becomes U+FFFD, and non-blank text ends frameset-ok.
fn foreign_text(var p &Parser) Void {
	if p.frameset_ok {
		cut := p.tok_data.replace("\u{0}", "")
		p.frameset_ok = is_blank(cut)
	}

	p.tok_data = p.tok_data.replace("\u{0}", "\u{FFFD}")
	add_text(p, p.tok_data.clone())
}

// Whether the start tag leaves foreign content.
fn is_breakout(p &Parser) Bool {
	if is_breakout_atom(p.tok_atom) { return true }
	return p.tok_atom == A_FONT and tok_font_has_style_attribute(p)
}

// Pops foreign elements until an HTML element or an integration point is current.
fn pop_foreign(var p &Parser) Void {
	var i = p.oe.length()

	while i > 0 {
		i -= 1

		n := p.oe[i]

		if (
			p.nodes[n].ns == NS_HTML or html_integration_point(p, n)
			or math_text_integration_point(p, n)
		) {
			oe_truncate(p, i + 1)
			return
		}
	}
}

// Adjusts the start tag's name and attributes for the namespace of the current node.
fn adjust_for_namespace(var p &Parser, v Int) Void {
	if v == NS_MATH { adjust_math_attributes(p) }
	if v != NS_SVG { return }

	adjusted := svg_tag(tok_name(p))

	if adjusted != "" {
		p.tok_atom = atom_of_text(adjusted)
		p.tok_data = adjusted
	}

	adjust_svg_attributes(p)
}

// A start tag in foreign content; false means it leaves foreign content and runs again.
fn foreign_start(var p &Parser) Bool {
	if is_breakout(p) {
		pop_foreign(p)
		return false
	}

	v := p.nodes[top(p)].ns
	adjust_for_namespace(p, v)
	adjust_foreign_attributes(p)
	add_element(p)
	p.nodes[top(p)].ns = v
	if v != NS_HTML { next_is_not_raw_text(p) }

	if p.has_self_closing {
		void oe_pop(p)
		p.has_self_closing = false
	}

	return true
}

// An end tag in foreign content closes the matching foreign element, or runs in the
// mode.
fn foreign_end(var p &Parser) Bool {
	var i = p.oe.length()

	while i > 0 {
		i -= 1

		n := p.oe[i]
		if p.nodes[n].ns == NS_HTML { return delegate(p, p.im) }

		if ascii_equal_fold(tag_name(p, n), tok_name(p)) {
			oe_truncate(p, i)
			break
		}
	}

	return true
}

export fn parse_foreign_content(var p &Parser) Bool {
	ty := p.tok_ty
	if ty == T_TEXT { foreign_text(p) }
	if ty == T_COMMENT { add_comment(p) }
	if ty == T_START { return foreign_start(p) }
	if ty == T_END { return foreign_end(p) }

	return true
}

// Whether the token is handled by the HTML rules at a MathML text integration point.
fn math_text_exits(p &Parser) Bool {
	if p.tok_ty == T_TEXT { return true }
	return p.tok_ty == T_START and p.tok_atom != A_MGLYPH and p.tok_atom != A_MALIGNMARK
}

// Whether the node is a MathML annotation-xml and the token an svg start tag.
fn annotation_svg(p &Parser, n UInt) Bool {
	if p.nodes[n].ns != NS_MATH or p.nodes[n].atom != A_ANNOTATION_XML { return false }
	return p.tok_ty == T_START and p.tok_atom == A_SVG
}

export fn in_foreign_content(p &Parser) Bool {
	n := oe_top(p)
	if n == NONE or p.nodes[n].ns == NS_HTML { return false }
	if math_text_integration_point(p, n) and math_text_exits(p) { return false }
	if annotation_svg(p, n) { return false }
	if html_integration_point(p, n) and (p.tok_ty == T_START or p.tok_ty == T_TEXT) {
		return false
	}

	return p.tok_ty != T_ERROR
}
