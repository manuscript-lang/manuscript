import (
	A_BASE,
	A_BASEFONT,
	A_BGSOUND,
	A_BODY,
	A_BR,
	A_HEAD,
	A_HTML,
	A_LINK,
	A_META,
	A_NOFRAMES,
	A_NOSCRIPT,
	A_SCRIPT,
	A_STYLE,
	A_TEMPLATE,
	A_TITLE from "@std/internal/html_atoms.ms",
	IM_AFTER_HEAD,
	IM_IGNORE_REMAINING,
	IM_IN_BODY,
	IM_IN_TEMPLATE,
	IM_TEXT,
	NS_HTML,
	T_COMMENT,
	T_DOCTYPE,
	T_END,
	T_START,
	T_TEXT from "@std/internal/html_consts.ms",
	Parser,
	delegate,
	imply,
	oe_contains,
	oe_pop,
	oe_truncate from "@std/internal/html_parser.ms",
	generate_implied_end_tags from "@std/internal/html_stack.ms",
	add_comment,
	add_element,
	add_leading_whitespace,
	clear_active_formatting_elements,
	parse_generic_raw_text_element,
	reset_insertion_mode from "@std/internal/html_tree.ms",
)

// Whether a tag is an empty element allowed in the head.
fn is_head_void(a Int) Bool {
	return (
		a == A_BASE or a == A_BASEFONT or a == A_BGSOUND or a == A_LINK or a == A_META
	)
}

// A template start tag in the head.
fn head_template_start(var p Parser) Bool {
	for e in p.oe {
		if p.ns[e] != NS_HTML {
			p.im = IM_IGNORE_REMAINING
			return true
		}
	}

	add_element(p)
	p.afe.append(0)
	p.frameset_ok = false
	p.im = IM_IN_TEMPLATE
	p.template_stack.append(IM_IN_TEMPLATE)
	return true
}

// Start tags in the head; unknown ones close the head.
fn head_start(var p Parser) Bool {
	a := p.tok_atom
	if a == A_HTML { return delegate(p, IM_IN_BODY) }

	if is_head_void(a) {
		add_element(p)
		pop_void_head(p)
		return true
	}

	if a == A_NOSCRIPT or a == A_NOFRAMES or a == A_STYLE {
		parse_generic_raw_text_element(p)
		return true
	}

	if a == A_SCRIPT or a == A_TITLE {
		add_element(p)
		p.original_im = p.im
		p.im = IM_TEXT
		return true
	}

	if a == A_HEAD { return true }
	if a == A_TEMPLATE { return head_template_start(p) }

	return imply(p, T_END, A_HEAD)
}

// Pop the current element and clear the self-closing flag.
fn pop_void_head(var p Parser) Void {
	_popped := oe_pop(p)
	p.has_self_closing = false
}

// A template end tag in the head.
fn head_template_end(var p Parser) Bool {
	if not oe_contains(p, A_TEMPLATE) { return true }

	generate_implied_end_tags(p, -1)

	var i = p.oe.length() - 1

	while i >= 0 {
		n := p.oe[i]

		if p.ns[n] == NS_HTML and p.atom[n] == A_TEMPLATE {
			oe_truncate(p, i)
			break
		}

		i -= 1
	}

	clear_active_formatting_elements(p)

	_templates := p.template_stack.pop()
	reset_insertion_mode(p)
	return true
}

// End tags in the head.
fn head_end(var p Parser) Bool {
	a := p.tok_atom

	if a == A_HEAD {
		_popped := oe_pop(p)
		p.im = IM_AFTER_HEAD
		return true
	}

	if a == A_BODY or a == A_HTML or a == A_BR {
		return imply(p, T_END, A_HEAD)
	}
	if a == A_TEMPLATE { return head_template_end(p) }

	return true
}

export fn in_head_im(var p Parser) Bool {
	if p.tok_ty == T_START { return head_start(p) }
	if p.tok_ty == T_END { return head_end(p) }

	if p.tok_ty == T_COMMENT {
		add_comment(p)
		return true
	}

	if p.tok_ty == T_DOCTYPE { return true }
	if p.tok_ty == T_TEXT and add_leading_whitespace(p) { return true }

	return imply(p, T_END, A_HEAD)
}
