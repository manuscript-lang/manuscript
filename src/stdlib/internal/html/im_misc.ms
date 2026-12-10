import (
	A_BASE,
	A_BASEFONT,
	A_BGSOUND,
	A_CAPTION,
	A_COL,
	A_COLGROUP,
	A_FRAME,
	A_FRAMESET,
	A_HTML,
	A_IFRAME,
	A_INPUT,
	A_KEYGEN,
	A_LINK,
	A_META,
	A_NOEMBED,
	A_NOFRAMES,
	A_NOSCRIPT,
	A_OPTGROUP,
	A_OPTION,
	A_PLAINTEXT,
	A_SCRIPT,
	A_SELECT,
	A_STYLE,
	A_TABLE,
	A_TBODY,
	A_TD,
	A_TEMPLATE,
	A_TEXTAREA,
	A_TFOOT,
	A_TH,
	A_THEAD,
	A_TITLE,
	A_TR,
	A_XMP from "@std/internal/html/atoms.ms",
	IM_AFTER_AFTER_BODY,
	IM_AFTER_AFTER_FRAMESET,
	IM_AFTER_FRAMESET,
	IM_IN_BODY,
	IM_IN_COLUMN_GROUP,
	IM_IN_ROW,
	IM_IN_TABLE,
	IM_IN_TABLE_BODY,
	K_COMMENT,
	NS_HTML,
	SCOPE_SELECT,
	SCOPE_TABLE,
	T_COMMENT,
	T_DOCTYPE,
	T_END,
	T_ERROR,
	T_START,
	T_TEXT from "@std/internal/html/consts.ms",
	in_body_im from "@std/internal/html/im_body.ms",
	in_head_im from "@std/internal/html/im_head.ms",
	Parser,
	alloc,
	append_child,
	imply,
	oe_contains,
	oe_pop,
	oe_top_atom,
	oe_truncate,
	top_atom from "@std/internal/html/parser.ms",
	atom_in,
	element_in_scope,
	generate_implied_end_tags,
	pop_until from "@std/internal/html/stack.ms",
	is_blank from "@std/internal/html/text.ms",
	add_comment,
	add_element,
	add_text,
	append_doc_comment,
	clear_active_formatting_elements,
	next_is_not_raw_text,
	reset_insertion_mode,
	set_template_top,
	tok_whitespace_only from "@std/internal/html/tree.ms",
)

// Start tags whose content is raw text in HTML but not here.
SELECT_RAW := [
	A_IFRAME, A_NOEMBED, A_NOFRAMES, A_NOSCRIPT, A_PLAINTEXT, A_STYLE, A_TITLE, A_XMP
]
// Form controls that end an open select.
SELECT_CONTROLS := [A_INPUT, A_KEYGEN, A_TEXTAREA]
// Start tags that run the head rules.
SCRIPT_TAGS := [A_SCRIPT, A_TEMPLATE]
// Table parts that close a select inside a table.
SELECT_TABLE_PARTS := [A_CAPTION, A_TABLE, A_TBODY, A_TFOOT, A_THEAD, A_TR, A_TD, A_TH]
// Start tags a template handles with the head rules.
TEMPLATE_HEAD_TAGS := [
	A_BASE, A_BASEFONT, A_BGSOUND, A_LINK, A_META, A_NOFRAMES, A_SCRIPT, A_STYLE,
	A_TEMPLATE, A_TITLE
]
// Start tags that make a template parse as a table.
TEMPLATE_TABLE_TAGS := [A_CAPTION, A_COLGROUP, A_TBODY, A_TFOOT, A_THEAD]

// Inserts an option or optgroup, closing the option or group it follows.
fn select_open_option(var p &Parser, a Int) Void {
	if top_atom(p) == A_OPTION { void oe_pop(p) }
	if a == A_OPTGROUP and top_atom(p) == A_OPTGROUP { void oe_pop(p) }
	add_element(p)
}

// Closes the select when one is in select scope.
fn select_close(var p &Parser) Bool {
	if pop_until(p, SCOPE_SELECT, A_SELECT, -1, -1) { reset_insertion_mode(p) }
	return true
}

// A form control ends an open select first, and is otherwise dropped.
fn select_form_control(var p &Parser) Bool {
	if element_in_scope(p, SCOPE_SELECT, A_SELECT, -1, -1) {
		return imply(p, T_END, A_SELECT)
	}

	next_is_not_raw_text(p)
	return true
}

// A start tag in a select.
fn select_start(var p &Parser) Bool {
	a := p.tok_atom
	if a == A_HTML { return in_body_im(p) }

	if a == A_OPTION or a == A_OPTGROUP {
		select_open_option(p, a)
		return true
	}

	if a == A_SELECT { return select_close(p) }
	if atom_in(SELECT_CONTROLS, a) { return select_form_control(p) }
	if atom_in(SCRIPT_TAGS, a) { return in_head_im(p) }

	if atom_in(SELECT_RAW, a) { next_is_not_raw_text(p) }
	return true
}

// An optgroup end tag closes the group, and the option inside it.
fn select_end_optgroup(var p &Parser) Void {
	var i = p.oe.length() - 1
	if p.nodes[p.oe[i]].atom == A_OPTION { i -= 1 }
	if p.nodes[p.oe[i]].atom == A_OPTGROUP { oe_truncate(p, i) }
}

// An end tag in a select.
fn select_end(var p &Parser) Bool {
	a := p.tok_atom

	if a == A_OPTION {
		if top_atom(p) == A_OPTION { void oe_pop(p) }
		return true
	}

	if a == A_OPTGROUP { select_end_optgroup(p) }
	if a == A_SELECT { return select_close(p) }
	if a == A_TEMPLATE { return in_head_im(p) }

	return true
}

export fn in_select_im(var p &Parser) Bool {
	ty := p.tok_ty

	if ty == T_TEXT {
		add_text(p, p.tok_data.replace("\u{0}", ""))
		return true
	}

	if ty == T_START { return select_start(p) }
	if ty == T_END { return select_end(p) }

	if ty == T_COMMENT {
		add_comment(p)
		return true
	}

	if ty == T_ERROR { return in_body_im(p) }

	return true
}

// Pops the open elements up to and including the nearest select.
fn pop_to_select(var p &Parser) Void {
	var i = p.oe.length()

	while i > 0 {
		i -= 1

		if p.nodes[p.oe[i]].atom == A_SELECT {
			oe_truncate(p, i)
			return
		}
	}
}

// A table part inside a select closes it and runs again in the reset mode.
fn select_table_part(var p &Parser) Bool {
	if p.tok_ty == T_END and not element_in_scope(p, SCOPE_TABLE, p.tok_atom, -1, -1) {
		return true
	}

	pop_to_select(p)
	reset_insertion_mode(p)
	return false
}

export fn in_select_in_table_im(var p &Parser) Bool {
	is_tag := p.tok_ty == T_START or p.tok_ty == T_END
	if is_tag and atom_in(SELECT_TABLE_PARTS, p.tok_atom) {
		return select_table_part(p)
	}

	return in_select_im(p)
}

// The mode a template switches to for the first start tag in it.
fn template_mode(a Int) Int {
	if atom_in(TEMPLATE_TABLE_TAGS, a) { return IM_IN_TABLE }
	if a == A_COL { return IM_IN_COLUMN_GROUP }
	if a == A_TR { return IM_IN_TABLE_BODY }
	if a == A_TD or a == A_TH { return IM_IN_ROW }

	return IM_IN_BODY
}

// A start tag in a template.
fn template_start(var p &Parser) Bool {
	a := p.tok_atom
	if atom_in(TEMPLATE_HEAD_TAGS, a) { return in_head_im(p) }

	set_template_top(p, template_mode(a))
	return false
}

// Pops the open elements up to and including the nearest HTML template.
fn pop_to_template(var p &Parser) Void {
	var i = p.oe.length()

	while i > 0 {
		i -= 1

		n := p.oe[i]

		if p.nodes[n].ns == NS_HTML and p.nodes[n].atom == A_TEMPLATE {
			oe_truncate(p, i)
			return
		}
	}
}

// End of input in a template: close it, if open, and reprocess in the reset mode.
fn template_eof(var p &Parser) Bool {
	if not oe_contains(p, A_TEMPLATE) { return true }

	generate_implied_end_tags(p, -1)
	pop_to_template(p)
	clear_active_formatting_elements(p)
	void p.template_stack.pop()
	reset_insertion_mode(p)
	return false
}

export fn in_template_im(var p &Parser) Bool {
	ty := p.tok_ty
	if ty == T_TEXT or ty == T_COMMENT or ty == T_DOCTYPE { return in_body_im(p) }
	if ty == T_START { return template_start(p) }

	if ty == T_END {
		if p.tok_atom == A_TEMPLATE { return in_head_im(p) }
		return true
	}

	if ty == T_ERROR { return template_eof(p) }

	return false
}

export fn after_body_im(var p &Parser) Bool {
	if p.tok_ty == T_ERROR { return true }

	if p.tok_ty == T_TEXT {
		if is_blank(p.tok_data) { return in_body_im(p) }
	} else if p.tok_ty == T_START {
		if p.tok_atom == A_HTML { return in_body_im(p) }
	} else if p.tok_ty == T_END {
		if p.tok_atom == A_HTML {
			p.im = IM_AFTER_AFTER_BODY
			return true
		}
	} else if p.tok_ty == T_COMMENT {
		n := alloc(p, K_COMMENT, 0, p.tok_data.clone())
		append_child(p, p.oe[0], n)
		return true
	}

	p.im = IM_IN_BODY
	return false
}

// A start tag in a frameset.
fn frameset_start(var p &Parser) Bool {
	a := p.tok_atom
	if a == A_HTML { return in_body_im(p) }

	if a == A_FRAMESET { add_element(p) }

	if a == A_FRAME {
		add_element(p)
		void oe_pop(p)
		p.has_self_closing = false
	}

	if a == A_NOFRAMES { return in_head_im(p) }

	return true
}

// A frameset end tag pops it, unless it is the root, and may finish the frameset.
fn frameset_end(var p &Parser) Bool {
	if p.tok_atom != A_FRAMESET or oe_top_atom(p) == A_HTML { return true }

	void oe_pop(p)
	if oe_top_atom(p) != A_FRAMESET { p.im = IM_AFTER_FRAMESET }
	return true
}

export fn in_frameset_im(var p &Parser) Bool {
	ty := p.tok_ty

	if ty == T_COMMENT {
		add_comment(p)
	} else if ty == T_TEXT {
		s := tok_whitespace_only(p)
		if s != "" { add_text(p, s) }
	} else if ty == T_START {
		return frameset_start(p)
	} else if ty == T_END {
		return frameset_end(p)
	}

	return true
}

export fn after_frameset_im(var p &Parser) Bool {
	if p.tok_ty == T_COMMENT {
		add_comment(p)
	} else if p.tok_ty == T_TEXT {
		s := tok_whitespace_only(p)
		if s != "" { add_text(p, s) }
	} else if p.tok_ty == T_START {
		if p.tok_atom == A_HTML { return in_body_im(p) }
		if p.tok_atom == A_NOFRAMES { return in_head_im(p) }
	} else if p.tok_ty == T_END and p.tok_atom == A_HTML {
		p.im = IM_AFTER_AFTER_FRAMESET
		return true
	}

	return true
}

export fn after_after_body_im(var p &Parser) Bool {
	if p.tok_ty == T_ERROR { return true }

	if p.tok_ty == T_TEXT {
		if is_blank(p.tok_data) { return in_body_im(p) }
	} else if p.tok_ty == T_START {
		if p.tok_atom == A_HTML { return in_body_im(p) }
	} else if p.tok_ty == T_COMMENT {
		append_doc_comment(p)
		return true
	} else if p.tok_ty == T_DOCTYPE {
		return in_body_im(p)
	}

	p.im = IM_IN_BODY
	return false
}

export fn after_after_frameset_im(var p &Parser) Bool {
	if p.tok_ty == T_COMMENT {
		append_doc_comment(p)
	} else if p.tok_ty == T_TEXT {
		s := tok_whitespace_only(p)

		if s != "" {
			p.tok_data = s
			return in_body_im(p)
		}
	} else if p.tok_ty == T_START {
		if p.tok_atom == A_HTML { return in_body_im(p) }
		if p.tok_atom == A_NOFRAMES { return in_head_im(p) }
	} else if p.tok_ty == T_DOCTYPE {
		return in_body_im(p)
	}

	return true
}
