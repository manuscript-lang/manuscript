import (
	* as ht_atom from "@std/internal/html/atoms.ms",
	* as ht_const from "@std/internal/html/consts.ms",
	InsertionMode from "@std/internal/html/consts.ms",
	add_doctype from "@std/internal/html/doctype.ms",
	in_body_im from "@std/internal/html/im_body.ms",
	in_head_im from "@std/internal/html/im_head.ms",
	NONE, Parser, imply, oe_push, oe_remove, top from "@std/internal/html/parser.ms",
	add_comment, add_element, add_implied_element, add_leading_whitespace,
	append_doc_comment, trim_tok_left from "@std/internal/html/tree.ms",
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
