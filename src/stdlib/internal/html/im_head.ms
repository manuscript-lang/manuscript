import (
	* as ht_atom from "@std/internal/html/atoms.ms",
	* as ht_const from "@std/internal/html/consts.ms",
	InsertionMode from "@std/internal/html/consts.ms",
	Parser, delegate, imply, oe_contains, oe_pop,
	oe_truncate from "@std/internal/html/parser.ms",
	generate_implied_end_tags from "@std/internal/html/stack.ms",
	add_comment, add_element, add_leading_whitespace, clear_active_formatting_elements,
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
		pop_void_head(p)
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

// Pop the current element and clear the self-closing flag.
fn pop_void_head(var p &Parser) Void {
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
