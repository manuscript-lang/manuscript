import (
	* as ht_atom from "@std/internal/html/atoms.ms",
	* as ht_set from "@std/internal/html/atoms.ms",
	in_body_end_tag_formatting, in_body_end_tag_other,
	in_head_im from "@std/internal/html/im_head.ms",
	NONE, Parser, afe_remove, detach, imply, is_special_element, oe_contains, oe_pop,
	oe_remove, oe_top, oe_truncate, top, top_atom from "@std/internal/html/parser.ms",
	* as ht_const from "@std/internal/html/text.ms",
	E_APPLET, E_BLOCK, E_BODY, E_BR, E_DD_DT, E_FORM, E_FORMATTING, E_HEADING, E_HTML,
	E_LI, E_P, E_TEMPLATE, InsertionMode, S_ANCHOR, S_APPLET, S_BLOCK, S_BODY, S_BUTTON,
	S_DD_DT, S_FOREIGN, S_FORM, S_FORMATTING, S_FRAMESET, S_HEADING, S_HEAD_LIKE, S_HR,
	S_HTML, S_IFRAME, S_IMAGE, S_LI, S_NOBR, S_NOSCRIPT, S_OPTION, S_PLAINTEXT, S_PRE,
	S_RUBY_BASE, S_RUBY_TEXT, S_SELECT, S_TABLE, S_TABLE_PART, S_TEXTAREA,
	S_VOID_REOPEN, S_XMP, body_end_class, body_start_class, is_blank,
	strip_leading_newline from "@std/internal/html/text.ms",
	add_comment, add_element, add_formatting_element, add_text,
	adjust_foreign_attributes, adjust_math_attributes, adjust_svg_attributes,
	clear_active_formatting_elements, copy_attributes, element_in_scope,
	generate_implied_end_tags, parse_generic_raw_text_element, pop_p, pop_until,
	reconstruct_active_formatting_elements, scope_index,
	tok_attr_is_hidden_input from "@std/internal/html/tree.ms",
)

// Pop the current element and clear the self-closing flag, for void elements.
fn pop_void(var p &Parser) Void {
	void oe_pop(p)
	p.has_self_closing = false
}

// Close an open list item (or `dd`/`dt`) before a new one starts.
fn close_list_item(var p &Parser, a1, a2 Int) Void {
	var i = p.oe.length()

	while i > 0 {
		i -= 1

		node := p.oe[i]
		a := p.nodes[node].atom

		if a == a1 or a == a2 {
			oe_truncate(p, i)
		} else if (
			a == ht_atom.A_ADDRESS or a == ht_atom.A_DIV or a == ht_atom.A_P
			or not is_special_element(p, node)
		) {
			continue
		}

		break
	}
}

// Merge attributes into the body element.
fn start_body(var p &Parser) Bool {
	if oe_contains(p, ht_atom.A_TEMPLATE) { return true }
	if p.oe.length() < 2 { return true }

	body := p.oe[1]

	if p.nodes[body].kind == ht_const.K_ELEMENT and p.nodes[body].atom == ht_atom.A_BODY {
		p.frameset_ok = false
		copy_attributes(p, body)
	}

	return true
}

// Replace the body with a frameset.
fn start_frameset(var p &Parser) Bool {
	if (
		not p.frameset_ok or p.oe.length() < 2
		or p.nodes[p.oe[1]].atom != ht_atom.A_BODY
	) {
		return true
	}

	body := p.oe[1]
	detach(p, body)
	oe_truncate(p, 1)
	add_element(p)
	p.im = InsertionMode.InFrameset
	return true
}

// Start tags for html, head-like elements, body and frameset.
fn start_document_part(var p &Parser, rule Int) Bool {
	if rule == S_HTML {
		if not oe_contains(p, ht_atom.A_TEMPLATE) { copy_attributes(p, p.oe[0]) }
		return true
	}

	if rule == S_HEAD_LIKE { return in_head_im(p) }
	if rule == S_BODY { return start_body(p) }
	if rule == S_FRAMESET { return start_frameset(p) }

	pop_p(p)
	add_element(p)
	return true
}

// Start tags for headings, pre, forms and list items.
fn start_block_like(var p &Parser, rule Int) Bool {
	if rule == S_HEADING {
		pop_p(p)
		if ht_set.is_heading(top_atom(p)) { void oe_pop(p) }
		add_element(p)
		return true
	}

	if rule == S_PRE {
		pop_p(p)
		add_element(p)
		p.frameset_ok = false
		return true
	}

	if rule == S_FORM { return start_form(p) }

	if rule == S_LI {
		p.frameset_ok = false
		close_list_item(p, ht_atom.A_LI, -1)
	} else {
		p.frameset_ok = false
		close_list_item(p, ht_atom.A_DD, ht_atom.A_DT)
	}

	pop_p(p)
	add_element(p)
	return true
}

// A form start tag.
fn start_form(var p &Parser) Bool {
	if p.form != NONE and not oe_contains(p, ht_atom.A_TEMPLATE) { return true }

	pop_p(p)
	add_element(p)
	if not oe_contains(p, ht_atom.A_TEMPLATE) { p.form = top(p) }
	return true
}

// A button start tag.
fn start_button(var p &Parser) Bool {
	void pop_until(p, ht_const.SCOPE_DEFAULT, ht_atom.A_BUTTON, -1, -1)
	reconstruct_active_formatting_elements(p)
	add_element(p)
	p.frameset_ok = false
	return true
}

// An anchor start tag: close an open anchor first.
fn start_anchor(var p &Parser) Bool {
	var i = p.afe.length()

	while i > 0 and p.nodes[p.afe[i - 1]].kind != ht_const.K_MARKER {
		i -= 1

		n := p.afe[i]

		if p.nodes[n].kind == ht_const.K_ELEMENT and p.nodes[n].atom == ht_atom.A_A {
			in_body_end_tag_formatting(p, ht_atom.A_A, "a")
			oe_remove(p, n)
			afe_remove(p, n)
			break
		}
	}

	reconstruct_active_formatting_elements(p)
	add_formatting_element(p)
	return true
}

// A nobr start tag.
fn start_nobr(var p &Parser) Bool {
	reconstruct_active_formatting_elements(p)

	if element_in_scope(p, ht_const.SCOPE_DEFAULT, ht_atom.A_NOBR, -1, -1) {
		in_body_end_tag_formatting(p, ht_atom.A_NOBR, "nobr")
		reconstruct_active_formatting_elements(p)
	}

	add_formatting_element(p)
	return true
}

// Start tags for buttons, formatting elements and applets.
fn start_inline_like(var p &Parser, rule Int) Bool {
	if rule == S_BUTTON { return start_button(p) }
	if rule == S_ANCHOR { return start_anchor(p) }
	if rule == S_NOBR { return start_nobr(p) }

	reconstruct_active_formatting_elements(p)

	if rule == S_FORMATTING {
		add_formatting_element(p)
		return true
	}

	add_element(p)
	p.afe.append(0)
	p.frameset_ok = false
	return true
}

// A table start tag.
fn start_table(var p &Parser) Bool {
	if not p.quirks { pop_p(p) }
	add_element(p)
	p.frameset_ok = false
	p.im = InsertionMode.InTable
	return true
}

// Void elements that reopen formatting, such as `br`, `img` and `input`.
fn start_void_reopen(var p &Parser) Bool {
	reconstruct_active_formatting_elements(p)
	add_element(p)
	pop_void(p)
	if p.tok_atom == ht_atom.A_INPUT and tok_attr_is_hidden_input(p) { return true }

	p.frameset_ok = false
	return true
}

// Start tags for tables, void elements and images.
fn start_void_like(var p &Parser, rule Int) Bool {
	if rule == S_TABLE { return start_table(p) }
	if rule == S_VOID_REOPEN { return start_void_reopen(p) }

	if rule == S_IMAGE {
		p.tok_atom = ht_atom.A_IMG
		p.tok_data = ""
		return false
	}

	if rule == S_HR { pop_p(p) }
	add_element(p)
	pop_void(p)
	if rule == S_HR { p.frameset_ok = false }
	return true
}

// Start tags that switch to raw text or text modes.
fn start_raw_text(var p &Parser, rule Int) Bool {
	if rule == S_TEXTAREA {
		add_element(p)
		p.original_im = p.im
		p.frameset_ok = false
		p.im = InsertionMode.Text
		return true
	}

	if rule == S_XMP {
		pop_p(p)
		reconstruct_active_formatting_elements(p)
	}

	if rule == S_XMP or rule == S_IFRAME { p.frameset_ok = false }
	parse_generic_raw_text_element(p)
	return true
}

// A select start tag.
fn start_select(var p &Parser) Bool {
	reconstruct_active_formatting_elements(p)
	add_element(p)
	p.frameset_ok = false
	p.im = InsertionMode.InSelect
	return true
}

// Start tags for option and ruby elements.
fn start_option_ruby(var p &Parser, rule Int) Bool {
	if rule == S_OPTION {
		if top_atom(p) == ht_atom.A_OPTION { void oe_pop(p) }
		reconstruct_active_formatting_elements(p)
	} else if element_in_scope(p, ht_const.SCOPE_DEFAULT, ht_atom.A_RUBY, -1, -1) {
		if rule == S_RUBY_BASE {
			generate_implied_end_tags(p, -1)
		} else {
			generate_implied_end_tags(p, ht_atom.A_RTC)
		}
	}

	add_element(p)
	return true
}

// A math or svg start tag.
fn start_foreign(var p &Parser) Bool {
	reconstruct_active_formatting_elements(p)

	is_math := p.tok_atom == ht_atom.A_MATH

	if is_math {
		adjust_math_attributes(p)
	} else {
		adjust_svg_attributes(p)
	}

	adjust_foreign_attributes(p)
	add_element(p)

	t := top(p)

	if is_math {
		p.nodes[t].ns = ht_const.NS_MATH
	} else {
		p.nodes[t].ns = ht_const.NS_SVG
	}

	if p.has_self_closing { pop_void(p) }
	return true
}

// Dispatch the rules from html through list items.
fn start_dispatch_a(var p &Parser, rule Int) Bool {
	if rule <= S_FRAMESET or rule == S_BLOCK { return start_document_part(p, rule) }
	return start_block_like(p, rule)
}

// Dispatch the rules for inline-level and void elements.
fn start_dispatch_b(var p &Parser, rule Int) Bool {
	if rule == S_PLAINTEXT {
		pop_p(p)
		add_element(p)
		return true
	}

	if rule <= S_APPLET { return start_inline_like(p, rule) }

	return start_void_like(p, rule)
}

// Dispatch the rules for text, select, option, ruby and foreign elements.
fn start_dispatch_c(var p &Parser, rule Int) Bool {
	if rule == S_SELECT { return start_select(p) }
	if rule == S_FOREIGN { return start_foreign(p) }
	if rule == S_TABLE_PART { return true }
	if rule == S_OPTION or rule == S_RUBY_BASE or rule == S_RUBY_TEXT {
		return start_option_ruby(p, rule)
	}
	if rule >= S_TEXTAREA and rule <= S_NOSCRIPT { return start_raw_text(p, rule) }

	reconstruct_active_formatting_elements(p)
	add_element(p)
	return true
}

export fn in_body_start_tag(var p &Parser) Bool {
	rule := body_start_class(p.tok_atom)
	if rule <= S_DD_DT and rule != 0 { return start_dispatch_a(p, rule) }
	if rule <= S_IMAGE and rule != 0 { return start_dispatch_b(p, rule) }

	return start_dispatch_c(p, rule)
}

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
