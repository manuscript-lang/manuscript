import (
	A_BUTTON,
	A_HTML,
	A_OL,
	A_OPTGROUP,
	A_OPTION,
	A_P,
	A_TABLE,
	A_TBODY,
	A_TEMPLATE,
	A_TFOOT,
	A_THEAD,
	A_TR,
	A_UL from "@std/internal/html_atoms.ms",
	is_implied_end, stop_atom, tag_matches from "@std/internal/html_atomsets.ms",
	K_ELEMENT,
	NS_HTML,
	SCOPE_BUTTON,
	SCOPE_LIST_ITEM,
	SCOPE_SELECT,
	SCOPE_TABLE,
	SCOPE_TABLE_BODY,
	SCOPE_TABLE_ROW from "@std/internal/html_consts.ms",
	NONE, Parser, oe_truncate from "@std/internal/html_parser.ms",
)

// Whether the atom is in the list.
export fn atom_in(set &List[Int], a Int) Bool {
	for x in set {
		if x == a { return true }
	}
	return false
}

// The index of the open `p` in button scope, or `NONE`, from the cached scope marks.
fn p_in_button_scope(p &Parser) UInt {
	top := p.oe.length() - 1
	mark_p := p.oe_p.get_or(top, 0)
	mark_stop := p.oe_stop.get_or(top, 0)
	if mark_p > mark_stop { return mark_p - 1 }

	return NONE
}

// Whether an HTML element with the atom ends a search in a scope beyond the default
// boundaries.
fn scope_blocks(s, a Int) Bool {
	if s == SCOPE_LIST_ITEM { return a == A_OL or a == A_UL }
	if s == SCOPE_BUTTON { return a == A_BUTTON }
	if s == SCOPE_TABLE { return a == A_HTML or a == A_TABLE or a == A_TEMPLATE }
	if s == SCOPE_SELECT { return a != A_OPTGROUP and a != A_OPTION }

	return false
}

// The index of the nearest open element matching one of the atoms (-2 as the first atom
// matches any heading) before a boundary of the scope, or `NONE`.
export fn scope_index(p &Parser, s, m1, m2, m3 Int) UInt {
	if s == SCOPE_BUTTON and m1 == A_P and m2 == -1 { return p_in_button_scope(p) }

	var i = p.oe.length()

	while i > 0 {
		i -= 1

		n := p.oe[i]
		a := p.nodes[n].atom
		v := p.nodes[n].ns

		if v == NS_HTML {
			if tag_matches(a, m1, m2, m3) { return i }
			if scope_blocks(s, a) { return NONE }
		}

		if s <= SCOPE_BUTTON and stop_atom(v, a) { return NONE }
	}

	return NONE
}

export fn pop_until(var p &Parser, s, m1, m2, m3 Int) Bool {
	i := scope_index(p, s, m1, m2, m3)
	if i == NONE { return false }

	oe_truncate(p, i)
	return true
}

export fn element_in_scope(p &Parser, s, m1, m2, m3 Int) Bool {
	return scope_index(p, s, m1, m2, m3) != NONE
}

// Whether an element with the atom is where clearing the stack to a table context
// stops.
fn context_stop(s, a Int) Bool {
	if a == A_HTML or a == A_TEMPLATE {
		return s == SCOPE_TABLE or s == SCOPE_TABLE_ROW or s == SCOPE_TABLE_BODY
	}
	if s == SCOPE_TABLE { return a == A_TABLE }
	if s == SCOPE_TABLE_ROW { return a == A_TR }
	if s == SCOPE_TABLE_BODY { return a == A_TBODY or a == A_TFOOT or a == A_THEAD }

	return false
}

export fn clear_stack_to_context(var p &Parser, s Int) Void {
	var i = p.oe.length()

	while i > 0 {
		i -= 1

		if context_stop(s, p.nodes[p.oe[i]].atom) {
			oe_truncate(p, i + 1)
			return
		}
	}
}

// Pops elements whose end tags are implied, stopping before an element with atom
// `skip_atom` (-1 for none).
export fn generate_implied_end_tags(var p &Parser, skip_atom Int) Void {
	var i = p.oe.length()

	while i > 0 {
		n := p.oe[i - 1]
		if p.nodes[n].kind != K_ELEMENT { break }

		a := p.nodes[n].atom
		if not is_implied_end(a) { break }
		if a == skip_atom { break }

		i -= 1
	}

	oe_truncate(p, i)
}
