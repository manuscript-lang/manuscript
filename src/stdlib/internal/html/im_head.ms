import (
	* as ht_atom from "@std/internal/html/atoms.ms",
	* as ht_set from "@std/internal/html/atoms.ms",
	NONE, Parser, afe_index, afe_remove, append_child, clone_node, delegate, detach,
	imply, is_special_element, oe_contains, oe_index, oe_insert, oe_pop, oe_remove,
	oe_set, oe_top, oe_truncate, reparent_children,
	tag_name from "@std/internal/html/parser.ms",
	* as ht_const from "@std/internal/html/text.ms",
	InsertionMode from "@std/internal/html/text.ms",
	add_comment, add_element, add_leading_whitespace, clear_active_formatting_elements,
	element_in_scope, foster_parent, generate_implied_end_tags,
	parse_generic_raw_text_element,
	reset_insertion_mode from "@std/internal/html/tree.ms",
)

// Whether a tag is an empty element allowed in the head.
fn is_head_void(a Int) Bool {
	return (
		a == ht_atom.A_BASE or a == ht_atom.A_BASEFONT or a == ht_atom.A_BGSOUND
		or a == ht_atom.A_LINK or a == ht_atom.A_META
	)
}

// A template start tag in the head.
fn head_template_start(var p &Parser) Bool {
	for e in p.oe {
		if p.nodes[e].ns != ht_const.NS_HTML {
			p.im = InsertionMode.IgnoreRemaining
			return true
		}
	}

	add_element(p)
	p.afe.append(0)
	p.frameset_ok = false
	p.im = InsertionMode.InTemplate
	p.template_stack.append(InsertionMode.InTemplate)
	return true
}

// Start tags in the head; unknown ones close the head.
fn head_start(var p &Parser) Bool {
	a := p.tok_atom
	if a == ht_atom.A_HTML { return delegate(p, InsertionMode.InBody) }

	if is_head_void(a) {
		add_element(p)
		pop_void(p)
		return true
	}

	if a == ht_atom.A_NOSCRIPT or a == ht_atom.A_NOFRAMES or a == ht_atom.A_STYLE {
		parse_generic_raw_text_element(p)
		return true
	}

	if a == ht_atom.A_SCRIPT or a == ht_atom.A_TITLE {
		add_element(p)
		p.original_im = p.im
		p.im = InsertionMode.Text
		return true
	}

	if a == ht_atom.A_HEAD { return true }
	if a == ht_atom.A_TEMPLATE { return head_template_start(p) }

	return imply(p, ht_const.T_END, ht_atom.A_HEAD)
}

// Pop the current element and clear the self-closing flag, for void elements.
export fn pop_void(var p &Parser) Void {
	void oe_pop(p)
	p.has_self_closing = false
}

// A template end tag in the head.
fn head_template_end(var p &Parser) Bool {
	if not oe_contains(p, ht_atom.A_TEMPLATE) { return true }

	generate_implied_end_tags(p, -1)

	var i = p.oe.length()

	while i > 0 {
		i -= 1

		n := p.oe[i]

		if p.nodes[n].ns == ht_const.NS_HTML and p.nodes[n].atom == ht_atom.A_TEMPLATE {
			oe_truncate(p, i)
			break
		}
	}

	clear_active_formatting_elements(p)
	void p.template_stack.pop()
	reset_insertion_mode(p)
	return true
}

// End tags in the head.
fn head_end(var p &Parser) Bool {
	a := p.tok_atom

	if a == ht_atom.A_HEAD {
		void oe_pop(p)
		p.im = InsertionMode.AfterHead
		return true
	}

	if a == ht_atom.A_BODY or a == ht_atom.A_HTML or a == ht_atom.A_BR {
		return imply(p, ht_const.T_END, ht_atom.A_HEAD)
	}
	if a == ht_atom.A_TEMPLATE { return head_template_end(p) }

	return true
}

export fn in_head_im(var p &Parser) Bool {
	if p.tok_ty == ht_const.T_START { return head_start(p) }
	if p.tok_ty == ht_const.T_END { return head_end(p) }

	if p.tok_ty == ht_const.T_COMMENT {
		add_comment(p)
		return true
	}

	if p.tok_ty == ht_const.T_DOCTYPE { return true }
	if p.tok_ty == ht_const.T_TEXT and add_leading_whitespace(p) { return true }

	return imply(p, ht_const.T_END, ht_atom.A_HEAD)
}

// The state of one round of the adoption agency algorithm.
type Adopt {
	formatting, furthest, bookmark, last_node UInt
}

// Close the most recent open element named by a tag the way an end tag does, stopping
// at special elements.
export fn in_body_end_tag_other(var p &Parser, tag_atom Int, tag_text &String) Void {
	var i UInt = p.oe.length()

	while i > 0 {
		i -= 1

		n := p.oe[i]

		if (
			p.nodes[n].atom == tag_atom
			and (tag_atom != 0 or p.nodes[n].data == tag_text)
		) {
			oe_truncate(p, i)
			break
		}

		if is_special_element(p, n) { break }
	}
}

// The latest formatting element after the last marker with this tag, or `NONE`.
fn adopt_find_formatting(p &Parser, tag_atom Int) UInt {
	var j UInt = p.afe.length()

	while j > 0 {
		j -= 1

		n := p.afe[j]
		if p.nodes[n].kind == ht_const.K_MARKER { return NONE }
		if p.nodes[n].atom == tag_atom { return n }
	}

	return NONE
}

// The topmost special element at or below the formatting element's stack index, or
// `NONE`.
fn adopt_find_furthest(p &Parser, fe_index UInt) UInt {
	for k in fe_index..p.oe.length() {
		if is_special_element(p, p.oe[k]) { return p.oe[k] }
	}
	return NONE
}

// Pop the stack through the formatting element and drop it from the list.
fn adopt_pop_through(var p &Parser, formatting UInt) Void {
	while true {
		e := oe_pop(p)
		if e == formatting or e == NONE { break }
	}

	afe_remove(p, formatting)
}

// Replace a node in both lists with a clone and move the last node under the clone.
fn adopt_replace(var p &Parser, var s &Adopt, node, ni UInt) Void {
	clone := clone_node(p, node)
	p.afe[ni] = clone

	oi := oe_index(p, node)
	if oi != NONE { oe_set(p, oi, clone) }
	if s.last_node == s.furthest {
		s.bookmark = afe_index(p, clone) + 1
	}
	detach(p, s.last_node)
	append_child(p, clone, s.last_node)
	s.last_node = clone
}

// Visit one node of the inner loop: drop it, or clone it and carry the last node into
// it.
fn adopt_visit(var p &Parser, var s &Adopt, node UInt, steps Int) Void {
	ni := afe_index(p, node)

	if ni == NONE {
		oe_remove(p, node)
		return
	}

	if steps > 3 {
		afe_remove(p, node)
		if ni <= s.bookmark and s.bookmark > 0 { s.bookmark -= 1 }
		return
	}

	adopt_replace(p, s, node, ni)
}

// Walk down the stack from the furthest block to the formatting element.
fn adopt_inner_loop(var p &Parser, var s &Adopt) Void {
	var x UInt = oe_index(p, s.furthest)
	var steps = 0

	while true {
		steps += 1
		x -= 1

		node := p.oe[x]
		if node == s.formatting { break }

		adopt_visit(p, s, node, steps)
	}
}

// Insert the last node at the appropriate place in the common ancestor.
fn adopt_place_last(var p &Parser, common_ancestor, last_node UInt) Void {
	detach(p, last_node)

	if ht_set.is_table_context(p.nodes[common_ancestor].atom) {
		foster_parent(p, last_node)
	} else {
		append_child(p, common_ancestor, last_node)
	}
}

// Give the furthest block a clone of the formatting element and put it at the bookmark.
fn adopt_finish(var p &Parser, s &Adopt) Void {
	formatting := s.formatting
	furthest := s.furthest
	var bookmark UInt = s.bookmark
	clone := clone_node(p, formatting)
	reparent_children(p, clone, furthest)
	append_child(p, furthest, clone)

	old := afe_index(p, formatting)
	if old != NONE and old < bookmark { bookmark -= 1 }
	afe_remove(p, formatting)

	var at UInt = bookmark
	if at == NONE { at = 0 }
	if at > p.afe.length() { at = p.afe.length() }
	p.afe.insert(at, clone)
	oe_remove(p, formatting)

	fi := oe_index(p, furthest)
	place := if fi != NONE { fi + 1 } else { 0 }
	oe_insert(p, place, clone)
}

// Run one outer-loop round; true means another round is needed.
fn adopt_round(var p &Parser, tag_atom Int, tag_text &String) Bool {
	formatting := adopt_find_formatting(p, tag_atom)

	if formatting == NONE {
		in_body_end_tag_other(p, tag_atom, tag_text)
		return false
	}

	fe_index := oe_index(p, formatting)

	if fe_index == NONE {
		afe_remove(p, formatting)
		return false
	}

	if not element_in_scope(p, ht_const.SCOPE_DEFAULT, tag_atom, -1, -1) {
		return false
	}

	furthest := adopt_find_furthest(p, fe_index)

	if furthest == NONE {
		adopt_pop_through(p, formatting)
		return false
	}

	common_ancestor := p.oe[fe_index - 1]
	var s = Adopt(
		formatting: formatting, furthest: furthest, bookmark: afe_index(p, formatting),
		last_node: furthest
	)
	adopt_inner_loop(p, s)
	adopt_place_last(p, common_ancestor, s.last_node)
	adopt_finish(p, s)
	return true
}

// The adoption agency algorithm.
export fn in_body_end_tag_formatting(
	var p &Parser, tag_atom Int, tag_text &String
) Void {
	current := oe_top(p)

	if (
		current != NONE and tag_name(p, current) == tag_text
		and afe_index(p, current) == NONE
	) {
		void oe_pop(p)
		return
	}

	for _round in 0..8 {
		if not adopt_round(p, tag_atom, tag_text) { return }
	}
}
