import (
	A_ANNOTATION_XML,
	A_FONT,
	A_MALIGNMARK,
	A_MGLYPH,
	A_SVG,
	atom_of_text from "@std/internal/html_atoms.ms",
	is_breakout_atom,
	is_math_text_atom,
	is_svg_stop from "@std/internal/html_atomsets.ms",
	K_ELEMENT,
	NS_HTML,
	NS_MATH,
	NS_SVG,
	T_COMMENT,
	T_END,
	T_ERROR,
	T_START,
	T_TEXT from "@std/internal/html_consts.ms",
	NONE,
	Parser,
	delegate,
	oe_pop,
	oe_top,
	oe_truncate,
	tag_name,
	tok_name,
	top from "@std/internal/html_parser.ms",
	ascii_equal_fold,
	is_blank,
	is_foreign_attribute,
	svg_attribute,
	svg_tag from "@std/internal/html_text.ms",
	add_comment,
	add_element,
	add_text,
	next_is_not_raw_text from "@std/internal/html_tree.ms",
)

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
		key := p.tok_attrs[i].key.clone()
		if not key.starts_with("x") or not is_foreign_attribute(key) { continue }

		colon := key.index_of(":")

		if colon != null {
			at := colon
			p.tok_attrs[i].ns = key.view(0, at).clone()
			p.tok_attrs[i].key = key.view(at + 1, key.length()).clone()
		}
	}
}

export fn html_integration_point(p &Parser, n UInt) Bool {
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

export fn math_text_integration_point(p &Parser, n UInt) Bool {
	return p.nodes[n].ns == NS_MATH and is_math_text_atom(p.nodes[n].atom)
}

export fn tok_font_has_style_attribute(p &Parser) Bool {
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
