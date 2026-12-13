import (
	* as ht_atom from "@std/internal/html/atoms.ms",
	* as ht_set from "@std/internal/html/atomsets.ms",
	E_APPLET, E_BLOCK, E_BODY, E_BR, E_DD_DT, E_FORM, E_FORMATTING, E_HEADING, E_HTML,
	E_LI, E_P, E_TEMPLATE, body_end_class from "@std/internal/html/class.ms",
	* as ht_const from "@std/internal/html/consts.ms",
	InsertionMode from "@std/internal/html/consts.ms",
	in_body_end_tag_formatting,
	in_body_end_tag_other from "@std/internal/html/im_adopt.ms",
	in_body_start_tag from "@std/internal/html/im_body_start.ms",
	in_head_im from "@std/internal/html/im_head.ms",
	NONE, Parser, imply, oe_contains, oe_pop, oe_remove,
	oe_top from "@std/internal/html/parser.ms",
	element_in_scope, generate_implied_end_tags, pop_until,
	scope_index from "@std/internal/html/stack.ms",
	is_blank, strip_leading_newline from "@std/internal/html/text.ms",
	add_comment, add_text, clear_active_formatting_elements, pop_p,
	reconstruct_active_formatting_elements from "@std/internal/html/tree.ms",
)

// A text token in the body: strip a leading newline and NULs, then insert it.
fn in_body_text(var p &Parser) Void {
	var d = p.tok_data.clone()
	t := oe_top(p)

	if t != NONE and p.nodes[t].first == NONE {
		a := p.nodes[t].atom
		if a == ht_atom.A_PRE or a == ht_atom.A_LISTING { d = strip_leading_newline(d) }
	}

	if d.contains("\u{0}") {
		d = d.replace("\u{0}", "")
	}
	if d == "" { return }

	reconstruct_active_formatting_elements(p)
	if p.frameset_ok and not is_blank(d) { p.frameset_ok = false }
	add_text(p, d)
}

// The end of input in the body: defer to the template modes when any are open.
fn in_body_eof(var p &Parser) Bool {
	if not p.template_stack.is_empty() {
		p.im = InsertionMode.InTemplate
		return false
	}

	for e in p.oe {
		if not ht_set.is_end_ok_in_body(p.nodes[e].atom) { return true }
	}
	return true
}

export fn in_body_im(var p &Parser) Bool {
	if p.tok_ty == ht_const.T_TEXT {
		in_body_text(p)
		return true
	}

	if p.tok_ty == ht_const.T_START { return in_body_start_tag(p) }
	if p.tok_ty == ht_const.T_END { return in_body_end_tag(p) }

	if p.tok_ty == ht_const.T_COMMENT {
		add_comment(p)
		return true
	}

	if p.tok_ty == ht_const.T_ERROR { return in_body_eof(p) }

	return true
}

// A form end tag.
fn end_form(var p &Parser) Bool {
	if oe_contains(p, ht_atom.A_TEMPLATE) {
		i := scope_index(p, ht_const.SCOPE_DEFAULT, ht_atom.A_FORM, -1, -1)
		if i == NONE { return true }

		generate_implied_end_tags(p, -1)
		if p.nodes[p.oe[i]].atom != ht_atom.A_FORM { return true }

		void pop_until(p, ht_const.SCOPE_DEFAULT, ht_atom.A_FORM, -1, -1)
		return true
	}

	node := p.form
	p.form = NONE

	i := scope_index(p, ht_const.SCOPE_DEFAULT, ht_atom.A_FORM, -1, -1)
	if node == NONE or i == NONE or p.oe[i] != node { return true }

	generate_implied_end_tags(p, -1)
	oe_remove(p, node)
	return true
}

// A p end tag.
fn end_p(var p &Parser) Bool {
	if not element_in_scope(p, ht_const.SCOPE_BUTTON, ht_atom.A_P, -1, -1) {
		return imply(p, ht_const.T_START, ht_atom.A_P)
	}

	pop_p(p)
	return true
}

// A body or html end tag.
fn end_body_or_html(var p &Parser, rule Int) Bool {
	if not element_in_scope(p, ht_const.SCOPE_DEFAULT, ht_atom.A_BODY, -1, -1) {
		return true
	}

	if rule == E_BODY {
		p.im = InsertionMode.AfterBody
		return true
	}

	return imply(p, ht_const.T_END, ht_atom.A_BODY)
}

// End tags that close an element in scope.
fn end_scoped(var p &Parser, rule, tag Int) Bool {
	if rule == E_LI {
		void pop_until(p, ht_const.SCOPE_LIST_ITEM, ht_atom.A_LI, -1, -1)
	} else if rule == E_HEADING {
		void pop_until(p, ht_const.SCOPE_DEFAULT, -2, -1, -1)
	} else if rule == E_APPLET {
		if pop_until(p, ht_const.SCOPE_DEFAULT, tag, -1, -1) {
			clear_active_formatting_elements(p)
		}
	} else {
		void pop_until(p, ht_const.SCOPE_DEFAULT, tag, -1, -1)
	}

	return true
}

// End tags that need their own handling.
fn end_special(var p &Parser, rule, tag Int) Bool {
	if rule == E_FORM { return end_form(p) }
	if rule == E_P { return end_p(p) }

	if rule == E_BR {
		p.tok_ty = ht_const.T_START
		return false
	}

	if rule == E_TEMPLATE { return in_head_im(p) }

	if rule == E_FORMATTING {
		in_body_end_tag_formatting(p, tag, ht_atom.atom_name(tag))
		return true
	}

	in_body_end_tag_other(p, tag, p.tok_data.clone())
	return true
}

fn in_body_end_tag(var p &Parser) Bool {
	tag := p.tok_atom
	rule := body_end_class(tag)
	if rule == E_BODY or rule == E_HTML { return end_body_or_html(p, rule) }
	if (
		rule == E_BLOCK or rule == E_DD_DT or rule == E_LI or rule == E_HEADING
		or rule == E_APPLET
	) {
		return end_scoped(p, rule, tag)
	}

	return end_special(p, rule, tag)
}

export fn text_im(var p &Parser) Bool {
	if p.tok_ty == ht_const.T_ERROR {
		void oe_pop(p)
	} else if p.tok_ty == ht_const.T_TEXT {
		var d = p.tok_data.clone()
		t := oe_top(p)
		if (
			t != NONE and p.nodes[t].atom == ht_atom.A_TEXTAREA
			and p.nodes[t].first == NONE
		) {
			d = strip_leading_newline(d)
		}
		if d == "" { return true }

		add_text(p, d)
		return true
	} else if p.tok_ty == ht_const.T_END {
		void oe_pop(p)
	}

	p.im = InsertionMode.InBody

	original := p.original_im
	if original != null { p.im = original }
	p.original_im = null
	return p.tok_ty == ht_const.T_END
}
