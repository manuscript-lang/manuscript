import (
	* as ht_atom from "@std/internal/html/atoms.ms",
	in_body_im from "@std/internal/html/im_body.ms",
	in_head_im from "@std/internal/html/im_head.ms",
	NONE, Parser, add_doctype, alloc, append_child, imply, oe_contains, oe_pop, oe_push,
	oe_remove, oe_top_atom, oe_truncate, top,
	top_atom from "@std/internal/html/parser.ms",
	* as ht_const from "@std/internal/html/text.ms",
	InsertionMode, is_blank from "@std/internal/html/text.ms",
	add_comment, add_element, add_implied_element, add_leading_whitespace, add_text,
	append_doc_comment, clear_active_formatting_elements, element_in_scope,
	generate_implied_end_tags, next_is_not_raw_text, pop_until, reset_insertion_mode,
	set_template_top, tok_whitespace_only,
	trim_tok_left from "@std/internal/html/tree.ms",
)

export fn initial_im(var p &Parser) Bool {
	if p.tok_ty == ht_const.T_TEXT {
		if trim_tok_left(p) { return true }
	} else if p.tok_ty == ht_const.T_COMMENT {
		append_doc_comment(p)
		return true
	} else if p.tok_ty == ht_const.T_DOCTYPE {
		p.quirks = add_doctype(p, p.tok_data.clone())
		p.im = InsertionMode.BeforeHtml
		return true
	}

	p.quirks = true
	p.im = InsertionMode.BeforeHtml
	return false
}

// Whether an end tag implies the missing head, body or html element.
fn is_implying_end(a Int) Bool {
	return (
		a == ht_atom.A_HEAD or a == ht_atom.A_BODY or a == ht_atom.A_HTML
		or a == ht_atom.A_BR
	)
}

export fn before_html_im(var p &Parser) Bool {
	if p.tok_ty == ht_const.T_DOCTYPE { return true }

	if p.tok_ty == ht_const.T_COMMENT {
		append_doc_comment(p)
		return true
	}

	if p.tok_ty == ht_const.T_TEXT and trim_tok_left(p) { return true }

	if p.tok_ty == ht_const.T_START and p.tok_atom == ht_atom.A_HTML {
		add_element(p)
		p.im = InsertionMode.BeforeHead
		return true
	}

	if p.tok_ty == ht_const.T_END and not is_implying_end(p.tok_atom) { return true }

	return imply(p, ht_const.T_START, ht_atom.A_HTML)
}

// A start tag before the head: `head` opens it, `html` merges, others imply it.
fn before_head_start(var p &Parser) Bool {
	if p.tok_atom == ht_atom.A_HEAD {
		add_element(p)
		p.head = top(p)
		p.im = InsertionMode.InHead
		return true
	}

	if p.tok_atom == ht_atom.A_HTML { return in_body_im(p) }

	return imply(p, ht_const.T_START, ht_atom.A_HEAD)
}

export fn before_head_im(var p &Parser) Bool {
	if p.tok_ty == ht_const.T_START { return before_head_start(p) }
	if p.tok_ty == ht_const.T_DOCTYPE { return true }

	if p.tok_ty == ht_const.T_COMMENT {
		add_comment(p)
		return true
	}

	if p.tok_ty == ht_const.T_TEXT and trim_tok_left(p) { return true }
	if p.tok_ty == ht_const.T_END and not is_implying_end(p.tok_atom) { return true }

	return imply(p, ht_const.T_START, ht_atom.A_HEAD)
}

// Whether a start tag after the head belongs to the head.
fn is_head_content(a Int) Bool {
	return (
		a == ht_atom.A_BASE or a == ht_atom.A_BASEFONT or a == ht_atom.A_BGSOUND
		or a == ht_atom.A_LINK or a == ht_atom.A_META or a == ht_atom.A_NOFRAMES
		or a == ht_atom.A_SCRIPT or a == ht_atom.A_STYLE or a == ht_atom.A_TEMPLATE
		or a == ht_atom.A_TITLE
	)
}

// Process a head-content start tag by reopening the head element.
fn after_head_in_head(var p &Parser) Bool {
	var head = p.head
	if head == NONE { head = 1 }
	oe_push(p, head)

	r := in_head_im(p)
	oe_remove(p, head)
	return r
}

// Open an implied body and let the driver reprocess the token in it.
fn after_head_body(var p &Parser) Bool {
	add_implied_element(p, ht_atom.A_BODY)
	p.frameset_ok = true
	p.im = InsertionMode.InBody
	return p.tok_ty == ht_const.T_ERROR
}

// A start tag after the head.
fn after_head_start(var p &Parser) Bool {
	a := p.tok_atom
	if a == ht_atom.A_HTML { return in_body_im(p) }

	if a == ht_atom.A_BODY {
		add_element(p)
		p.frameset_ok = false
		p.im = InsertionMode.InBody
		return true
	}

	if a == ht_atom.A_FRAMESET {
		add_element(p)
		p.im = InsertionMode.InFrameset
		return true
	}

	if is_head_content(a) { return after_head_in_head(p) }
	if a == ht_atom.A_HEAD { return true }

	return after_head_body(p)
}

// An end tag after the head: only body, html and br open an implied body.
fn after_head_end(var p &Parser) Bool {
	a := p.tok_atom
	if a == ht_atom.A_TEMPLATE { return in_head_im(p) }
	if a != ht_atom.A_BODY and a != ht_atom.A_HTML and a != ht_atom.A_BR {
		return true
	}

	return after_head_body(p)
}

export fn after_head_im(var p &Parser) Bool {
	if p.tok_ty == ht_const.T_START { return after_head_start(p) }
	if p.tok_ty == ht_const.T_END { return after_head_end(p) }

	if p.tok_ty == ht_const.T_COMMENT {
		add_comment(p)
		return true
	}

	if p.tok_ty == ht_const.T_DOCTYPE { return true }
	if p.tok_ty == ht_const.T_TEXT and add_leading_whitespace(p) { return true }

	return after_head_body(p)
}

// Start tags whose content is raw text in HTML but not here.
SELECT_RAW := [
	ht_atom.A_IFRAME, ht_atom.A_NOEMBED, ht_atom.A_NOFRAMES, ht_atom.A_NOSCRIPT,
	ht_atom.A_PLAINTEXT, ht_atom.A_STYLE, ht_atom.A_TITLE, ht_atom.A_XMP
]
// Form controls that end an open select.
SELECT_CONTROLS := [ht_atom.A_INPUT, ht_atom.A_KEYGEN, ht_atom.A_TEXTAREA]
// Start tags that run the head rules.
SCRIPT_TAGS := [ht_atom.A_SCRIPT, ht_atom.A_TEMPLATE]
// Table parts that close a select inside a table.
SELECT_TABLE_PARTS := [
	ht_atom.A_CAPTION, ht_atom.A_TABLE, ht_atom.A_TBODY, ht_atom.A_TFOOT,
	ht_atom.A_THEAD, ht_atom.A_TR, ht_atom.A_TD, ht_atom.A_TH
]
// Start tags a template handles with the head rules.
TEMPLATE_HEAD_TAGS := [
	ht_atom.A_BASE, ht_atom.A_BASEFONT, ht_atom.A_BGSOUND, ht_atom.A_LINK,
	ht_atom.A_META, ht_atom.A_NOFRAMES, ht_atom.A_SCRIPT, ht_atom.A_STYLE,
	ht_atom.A_TEMPLATE, ht_atom.A_TITLE
]
// Start tags that make a template parse as a table.
TEMPLATE_TABLE_TAGS := [
	ht_atom.A_CAPTION, ht_atom.A_COLGROUP, ht_atom.A_TBODY, ht_atom.A_TFOOT,
	ht_atom.A_THEAD
]

// Inserts an option or optgroup, closing the option or group it follows.
fn select_open_option(var p &Parser, a Int) Void {
	if top_atom(p) == ht_atom.A_OPTION { void oe_pop(p) }
	if a == ht_atom.A_OPTGROUP and top_atom(p) == ht_atom.A_OPTGROUP {
		void oe_pop(p)
	}
	add_element(p)
}

// Closes the select when one is in select scope.
fn select_close(var p &Parser) Bool {
	if pop_until(p, ht_const.SCOPE_SELECT, ht_atom.A_SELECT, -1, -1) {
		reset_insertion_mode(p)
	}
	return true
}

// A form control ends an open select first, and is otherwise dropped.
fn select_form_control(var p &Parser) Bool {
	if element_in_scope(p, ht_const.SCOPE_SELECT, ht_atom.A_SELECT, -1, -1) {
		return imply(p, ht_const.T_END, ht_atom.A_SELECT)
	}

	next_is_not_raw_text(p)
	return true
}

// A start tag in a select.
fn select_start(var p &Parser) Bool {
	a := p.tok_atom
	if a == ht_atom.A_HTML { return in_body_im(p) }

	if a == ht_atom.A_OPTION or a == ht_atom.A_OPTGROUP {
		select_open_option(p, a)
		return true
	}

	if a == ht_atom.A_SELECT { return select_close(p) }
	if SELECT_CONTROLS.contains(a) { return select_form_control(p) }
	if SCRIPT_TAGS.contains(a) { return in_head_im(p) }

	if SELECT_RAW.contains(a) { next_is_not_raw_text(p) }
	return true
}

// An optgroup end tag closes the group, and the option inside it.
fn select_end_optgroup(var p &Parser) Void {
	var i = p.oe.length() - 1
	if p.nodes[p.oe[i]].atom == ht_atom.A_OPTION { i -= 1 }
	if p.nodes[p.oe[i]].atom == ht_atom.A_OPTGROUP { oe_truncate(p, i) }
}

// An end tag in a select.
fn select_end(var p &Parser) Bool {
	a := p.tok_atom

	if a == ht_atom.A_OPTION {
		if top_atom(p) == ht_atom.A_OPTION { void oe_pop(p) }
		return true
	}

	if a == ht_atom.A_OPTGROUP { select_end_optgroup(p) }
	if a == ht_atom.A_SELECT { return select_close(p) }
	if a == ht_atom.A_TEMPLATE { return in_head_im(p) }

	return true
}

export fn in_select_im(var p &Parser) Bool {
	ty := p.tok_ty

	if ty == ht_const.T_TEXT {
		add_text(p, p.tok_data.replace("\u{0}", ""))
		return true
	}

	if ty == ht_const.T_START { return select_start(p) }
	if ty == ht_const.T_END { return select_end(p) }

	if ty == ht_const.T_COMMENT {
		add_comment(p)
		return true
	}

	if ty == ht_const.T_ERROR { return in_body_im(p) }

	return true
}

// Pops the open elements up to and including the nearest select.
fn pop_to_select(var p &Parser) Void {
	var i = p.oe.length()

	while i > 0 {
		i -= 1

		if p.nodes[p.oe[i]].atom == ht_atom.A_SELECT {
			oe_truncate(p, i)
			return
		}
	}
}

// A table part inside a select closes it and runs again in the reset mode.
fn select_table_part(var p &Parser) Bool {
	if (
		p.tok_ty == ht_const.T_END
		and not element_in_scope(p, ht_const.SCOPE_TABLE, p.tok_atom, -1, -1)
	) {
		return true
	}

	pop_to_select(p)
	reset_insertion_mode(p)
	return false
}

export fn in_select_in_table_im(var p &Parser) Bool {
	is_tag := p.tok_ty == ht_const.T_START or p.tok_ty == ht_const.T_END
	if is_tag and SELECT_TABLE_PARTS.contains(p.tok_atom) {
		return select_table_part(p)
	}

	return in_select_im(p)
}

// The mode a template switches to for the first start tag in it.
fn template_mode(a Int) InsertionMode {
	if TEMPLATE_TABLE_TAGS.contains(a) { return InsertionMode.InTable }
	if a == ht_atom.A_COL { return InsertionMode.InColumnGroup }
	if a == ht_atom.A_TR { return InsertionMode.InTableBody }
	if a == ht_atom.A_TD or a == ht_atom.A_TH { return InsertionMode.InRow }

	return InsertionMode.InBody
}

// A start tag in a template.
fn template_start(var p &Parser) Bool {
	a := p.tok_atom
	if TEMPLATE_HEAD_TAGS.contains(a) { return in_head_im(p) }

	set_template_top(p, template_mode(a))
	return false
}

// Pops the open elements up to and including the nearest HTML template.
fn pop_to_template(var p &Parser) Void {
	var i = p.oe.length()

	while i > 0 {
		i -= 1

		n := p.oe[i]

		if p.nodes[n].ns == ht_const.NS_HTML and p.nodes[n].atom == ht_atom.A_TEMPLATE {
			oe_truncate(p, i)
			return
		}
	}
}

// End of input in a template: close it, if open, and reprocess in the reset mode.
fn template_eof(var p &Parser) Bool {
	if not oe_contains(p, ht_atom.A_TEMPLATE) { return true }

	generate_implied_end_tags(p, -1)
	pop_to_template(p)
	clear_active_formatting_elements(p)
	void p.template_stack.pop()
	reset_insertion_mode(p)
	return false
}

export fn in_template_im(var p &Parser) Bool {
	ty := p.tok_ty
	if ty == ht_const.T_TEXT or ty == ht_const.T_COMMENT or ty == ht_const.T_DOCTYPE {
		return in_body_im(p)
	}
	if ty == ht_const.T_START { return template_start(p) }

	if ty == ht_const.T_END {
		if p.tok_atom == ht_atom.A_TEMPLATE { return in_head_im(p) }
		return true
	}

	if ty == ht_const.T_ERROR { return template_eof(p) }

	return false
}

export fn after_body_im(var p &Parser) Bool {
	if p.tok_ty == ht_const.T_ERROR { return true }

	if p.tok_ty == ht_const.T_TEXT {
		if is_blank(p.tok_data) { return in_body_im(p) }
	} else if p.tok_ty == ht_const.T_START {
		if p.tok_atom == ht_atom.A_HTML { return in_body_im(p) }
	} else if p.tok_ty == ht_const.T_END {
		if p.tok_atom == ht_atom.A_HTML {
			p.im = InsertionMode.AfterAfterBody
			return true
		}
	} else if p.tok_ty == ht_const.T_COMMENT {
		n := alloc(p, ht_const.K_COMMENT, 0, p.tok_data.clone())
		append_child(p, p.oe[0], n)
		return true
	}

	p.im = InsertionMode.InBody
	return false
}

// A start tag in a frameset.
fn frameset_start(var p &Parser) Bool {
	a := p.tok_atom
	if a == ht_atom.A_HTML { return in_body_im(p) }

	if a == ht_atom.A_FRAMESET { add_element(p) }

	if a == ht_atom.A_FRAME {
		add_element(p)
		void oe_pop(p)
		p.has_self_closing = false
	}

	if a == ht_atom.A_NOFRAMES { return in_head_im(p) }

	return true
}

// A frameset end tag pops it, unless it is the root, and may finish the frameset.
fn frameset_end(var p &Parser) Bool {
	if p.tok_atom != ht_atom.A_FRAMESET or oe_top_atom(p) == ht_atom.A_HTML {
		return true
	}

	void oe_pop(p)
	if oe_top_atom(p) != ht_atom.A_FRAMESET { p.im = InsertionMode.AfterFrameset }
	return true
}

export fn in_frameset_im(var p &Parser) Bool {
	ty := p.tok_ty

	if ty == ht_const.T_COMMENT {
		add_comment(p)
	} else if ty == ht_const.T_TEXT {
		s := tok_whitespace_only(p)
		if s != "" { add_text(p, s) }
	} else if ty == ht_const.T_START {
		return frameset_start(p)
	} else if ty == ht_const.T_END {
		return frameset_end(p)
	}

	return true
}

export fn after_frameset_im(var p &Parser) Bool {
	if p.tok_ty == ht_const.T_COMMENT {
		add_comment(p)
	} else if p.tok_ty == ht_const.T_TEXT {
		s := tok_whitespace_only(p)
		if s != "" { add_text(p, s) }
	} else if p.tok_ty == ht_const.T_START {
		if p.tok_atom == ht_atom.A_HTML { return in_body_im(p) }
		if p.tok_atom == ht_atom.A_NOFRAMES { return in_head_im(p) }
	} else if p.tok_ty == ht_const.T_END and p.tok_atom == ht_atom.A_HTML {
		p.im = InsertionMode.AfterAfterFrameset
		return true
	}

	return true
}

export fn after_after_body_im(var p &Parser) Bool {
	if p.tok_ty == ht_const.T_ERROR { return true }

	if p.tok_ty == ht_const.T_TEXT {
		if is_blank(p.tok_data) { return in_body_im(p) }
	} else if p.tok_ty == ht_const.T_START {
		if p.tok_atom == ht_atom.A_HTML { return in_body_im(p) }
	} else if p.tok_ty == ht_const.T_COMMENT {
		append_doc_comment(p)
		return true
	} else if p.tok_ty == ht_const.T_DOCTYPE {
		return in_body_im(p)
	}

	p.im = InsertionMode.InBody
	return false
}

export fn after_after_frameset_im(var p &Parser) Bool {
	if p.tok_ty == ht_const.T_COMMENT {
		append_doc_comment(p)
	} else if p.tok_ty == ht_const.T_TEXT {
		s := tok_whitespace_only(p)

		if s != "" {
			p.tok_data = s
			return in_body_im(p)
		}
	} else if p.tok_ty == ht_const.T_START {
		if p.tok_atom == ht_atom.A_HTML { return in_body_im(p) }
		if p.tok_atom == ht_atom.A_NOFRAMES { return in_head_im(p) }
	} else if p.tok_ty == ht_const.T_DOCTYPE {
		return in_body_im(p)
	}

	return true
}
