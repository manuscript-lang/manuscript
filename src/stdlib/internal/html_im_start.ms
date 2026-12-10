import (
	A_BASE,
	A_BASEFONT,
	A_BGSOUND,
	A_BODY,
	A_BR,
	A_FRAMESET,
	A_HEAD,
	A_HTML,
	A_LINK,
	A_META,
	A_NOFRAMES,
	A_SCRIPT,
	A_STYLE,
	A_TEMPLATE,
	A_TITLE from "@std/internal/html_atoms.ms",
	IM_BEFORE_HEAD,
	IM_BEFORE_HTML,
	IM_IN_BODY,
	IM_IN_FRAMESET,
	IM_IN_HEAD,
	T_COMMENT,
	T_DOCTYPE,
	T_END,
	T_ERROR,
	T_START,
	T_TEXT from "@std/internal/html_consts.ms",
	add_doctype from "@std/internal/html_doctype.ms",
	in_body_im from "@std/internal/html_im_body.ms",
	in_head_im from "@std/internal/html_im_head.ms",
	NONE, Parser, imply, oe_push, oe_remove, top from "@std/internal/html_parser.ms",
	add_comment,
	add_element,
	add_implied_element,
	add_leading_whitespace,
	append_doc_comment,
	trim_tok_left from "@std/internal/html_tree.ms",
)

export fn initial_im(var p &Parser) Bool {
	if p.tok_ty == T_TEXT {
		if trim_tok_left(p) { return true }
	} else if p.tok_ty == T_COMMENT {
		append_doc_comment(p)
		return true
	} else if p.tok_ty == T_DOCTYPE {
		p.quirks = add_doctype(p, p.tok_data.clone())
		p.im = IM_BEFORE_HTML
		return true
	}

	p.quirks = true
	p.im = IM_BEFORE_HTML
	return false
}

// Whether an end tag implies the missing head, body or html element.
fn is_implying_end(a Int) Bool {
	return a == A_HEAD or a == A_BODY or a == A_HTML or a == A_BR
}

export fn before_html_im(var p &Parser) Bool {
	if p.tok_ty == T_DOCTYPE { return true }

	if p.tok_ty == T_COMMENT {
		append_doc_comment(p)
		return true
	}

	if p.tok_ty == T_TEXT and trim_tok_left(p) { return true }

	if p.tok_ty == T_START and p.tok_atom == A_HTML {
		add_element(p)
		p.im = IM_BEFORE_HEAD
		return true
	}

	if p.tok_ty == T_END and not is_implying_end(p.tok_atom) { return true }

	return imply(p, T_START, A_HTML)
}

// A start tag before the head: `head` opens it, `html` merges, others imply it.
fn before_head_start(var p &Parser) Bool {
	if p.tok_atom == A_HEAD {
		add_element(p)
		p.head = top(p)
		p.im = IM_IN_HEAD
		return true
	}

	if p.tok_atom == A_HTML { return in_body_im(p) }

	return imply(p, T_START, A_HEAD)
}

export fn before_head_im(var p &Parser) Bool {
	if p.tok_ty == T_START { return before_head_start(p) }
	if p.tok_ty == T_DOCTYPE { return true }

	if p.tok_ty == T_COMMENT {
		add_comment(p)
		return true
	}

	if p.tok_ty == T_TEXT and trim_tok_left(p) { return true }
	if p.tok_ty == T_END and not is_implying_end(p.tok_atom) { return true }

	return imply(p, T_START, A_HEAD)
}

// Whether a start tag after the head belongs to the head.
fn is_head_content(a Int) Bool {
	return (
		a == A_BASE or a == A_BASEFONT or a == A_BGSOUND or a == A_LINK or a == A_META
		or a == A_NOFRAMES or a == A_SCRIPT or a == A_STYLE or a == A_TEMPLATE
		or a == A_TITLE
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
	add_implied_element(p, A_BODY)
	p.frameset_ok = true
	p.im = IM_IN_BODY
	return p.tok_ty == T_ERROR
}

// A start tag after the head.
fn after_head_start(var p &Parser) Bool {
	a := p.tok_atom
	if a == A_HTML { return in_body_im(p) }

	if a == A_BODY {
		add_element(p)
		p.frameset_ok = false
		p.im = IM_IN_BODY
		return true
	}

	if a == A_FRAMESET {
		add_element(p)
		p.im = IM_IN_FRAMESET
		return true
	}

	if is_head_content(a) { return after_head_in_head(p) }
	if a == A_HEAD { return true }

	return after_head_body(p)
}

// An end tag after the head: only body, html and br open an implied body.
fn after_head_end(var p &Parser) Bool {
	a := p.tok_atom
	if a == A_TEMPLATE { return in_head_im(p) }
	if a != A_BODY and a != A_HTML and a != A_BR { return true }

	return after_head_body(p)
}

export fn after_head_im(var p &Parser) Bool {
	if p.tok_ty == T_START { return after_head_start(p) }
	if p.tok_ty == T_END { return after_head_end(p) }

	if p.tok_ty == T_COMMENT {
		add_comment(p)
		return true
	}

	if p.tok_ty == T_DOCTYPE { return true }
	if p.tok_ty == T_TEXT and add_leading_whitespace(p) { return true }

	return after_head_body(p)
}
