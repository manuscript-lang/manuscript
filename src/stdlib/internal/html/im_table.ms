import (
	* as ht_atom from "@std/internal/html/atoms.ms",
	* as ht_set from "@std/internal/html/atomsets.ms",
	* as ht_const from "@std/internal/html/consts.ms",
	InsertionMode from "@std/internal/html/consts.ms",
	in_body_im from "@std/internal/html/im_body.ms",
	in_head_im from "@std/internal/html/im_head.ms",
	NONE, Parser, imply, oe_contains, oe_pop, oe_top_atom,
	top_atom from "@std/internal/html/parser.ms",
	clear_stack_to_context, element_in_scope,
	pop_until from "@std/internal/html/stack.ms",
	is_blank from "@std/internal/html/text.ms",
	add_comment, add_element, add_leading_whitespace, add_text,
	clear_active_formatting_elements, reconstruct_active_formatting_elements,
	reset_insertion_mode, tok_attr_is_hidden_input from "@std/internal/html/tree.ms",
)

// Table sections.
SECTIONS := [ht_atom.A_TBODY, ht_atom.A_TFOOT, ht_atom.A_THEAD]
// Tags that run the style, script and template rules of the head.
HEAD_TAGS := [ht_atom.A_STYLE, ht_atom.A_SCRIPT, ht_atom.A_TEMPLATE]
// End tags ignored in a table.
TABLE_IGNORE_END := [
	ht_atom.A_BODY, ht_atom.A_CAPTION, ht_atom.A_COL, ht_atom.A_COLGROUP,
	ht_atom.A_HTML, ht_atom.A_TBODY, ht_atom.A_TD, ht_atom.A_TFOOT, ht_atom.A_TH,
	ht_atom.A_THEAD, ht_atom.A_TR
]
// Start tags that close a caption.
CAPTION_RESTART := [
	ht_atom.A_CAPTION, ht_atom.A_COL, ht_atom.A_COLGROUP, ht_atom.A_TBODY, ht_atom.A_TD,
	ht_atom.A_TFOOT, ht_atom.A_THEAD, ht_atom.A_TR
]
// End tags ignored in a caption.
CAPTION_IGNORE_END := [
	ht_atom.A_BODY, ht_atom.A_COL, ht_atom.A_COLGROUP, ht_atom.A_HTML, ht_atom.A_TBODY,
	ht_atom.A_TD, ht_atom.A_TFOOT, ht_atom.A_TH, ht_atom.A_THEAD, ht_atom.A_TR
]
// Start tags that close a table section.
BODY_RESTART := [
	ht_atom.A_CAPTION, ht_atom.A_COL, ht_atom.A_COLGROUP, ht_atom.A_TBODY,
	ht_atom.A_TFOOT, ht_atom.A_THEAD
]
// End tags ignored in a table section.
BODY_IGNORE_END := [
	ht_atom.A_BODY, ht_atom.A_CAPTION, ht_atom.A_COL, ht_atom.A_COLGROUP,
	ht_atom.A_HTML, ht_atom.A_TD, ht_atom.A_TH, ht_atom.A_TR
]
// Start tags that close a row.
ROW_RESTART := [
	ht_atom.A_CAPTION, ht_atom.A_COL, ht_atom.A_COLGROUP, ht_atom.A_TBODY,
	ht_atom.A_TFOOT, ht_atom.A_THEAD, ht_atom.A_TR
]
// End tags ignored in a row.
ROW_IGNORE_END := [
	ht_atom.A_BODY, ht_atom.A_CAPTION, ht_atom.A_COL, ht_atom.A_COLGROUP,
	ht_atom.A_HTML, ht_atom.A_TD, ht_atom.A_TH
]
// Start tags that close a cell.
CELL_RESTART := [
	ht_atom.A_CAPTION, ht_atom.A_COL, ht_atom.A_COLGROUP, ht_atom.A_TBODY, ht_atom.A_TD,
	ht_atom.A_TFOOT, ht_atom.A_TH, ht_atom.A_THEAD, ht_atom.A_TR
]
// End tags ignored in a cell.
CELL_IGNORE_END := [
	ht_atom.A_BODY, ht_atom.A_CAPTION, ht_atom.A_COL, ht_atom.A_COLGROUP, ht_atom.A_HTML
]
// End tags that close the cell they are in.
CELL_CLOSE_END := [
	ht_atom.A_TABLE, ht_atom.A_TBODY, ht_atom.A_TFOOT, ht_atom.A_THEAD, ht_atom.A_TR
]

// Pops the current element and switches to a mode.
fn pop_to(var p &Parser, im InsertionMode) Void {
	void oe_pop(p)
	p.im = im
}

// Closes the nearest table element named by the atoms, then reprocesses in `im`.
fn leave_to(var p &Parser, im InsertionMode, m1, m2, m3 Int) Bool {
	if pop_until(p, ht_const.SCOPE_TABLE, m1, m2, m3) {
		p.im = im
		return false
	}

	return true
}

// Inserts the current start tag and enters the mode that handles its children.
fn open_element(var p &Parser, im InsertionMode) Bool {
	add_element(p)
	p.im = im
	return true
}

// Inserts a select, which is parsed in its table variant inside a table part.
fn enter_select_in_table(var p &Parser) Bool {
	reconstruct_active_formatting_elements(p)
	add_element(p)
	p.frameset_ok = false
	p.im = InsertionMode.InSelectInTable
	return true
}

// Runs the in-body rules with foster parenting on.
fn foster_in_body(var p &Parser) Bool {
	p.foster_parenting = true

	r := in_body_im(p)
	p.foster_parenting = false
	return r
}

// Text in a table: whitespace under a table part is kept, anything else is fostered.
fn table_text(var p &Parser) Bool? {
	if p.tok_data.contains("\u{0}") {
		p.tok_data = p.tok_data.replace("\u{0}", "")
	}

	if ht_set.is_table_context(oe_top_atom(p)) and is_blank(p.tok_data) {
		add_text(p, p.tok_data.clone())
		return true
	}

	return null
}

// Opens a caption, column group or table section under the table.
fn open_table_child(var p &Parser, im InsertionMode) Bool {
	clear_stack_to_context(p, ht_const.SCOPE_TABLE)
	if im == InsertionMode.InCaption { p.afe.append(0) }
	return open_element(p, im)
}

// The start tags that create caption, column group, section and row structure.
fn table_start_structure(var p &Parser, a Int) Bool? {
	if a == ht_atom.A_CAPTION { return open_table_child(p, InsertionMode.InCaption) }
	if a == ht_atom.A_COLGROUP {
		return open_table_child(p, InsertionMode.InColumnGroup)
	}
	if a == ht_atom.A_COL { return imply(p, ht_const.T_START, ht_atom.A_COLGROUP) }
	if SECTIONS.contains(a) { return open_table_child(p, InsertionMode.InTableBody) }
	if a == ht_atom.A_TD or a == ht_atom.A_TH or a == ht_atom.A_TR {
		return imply(p, ht_const.T_START, ht_atom.A_TBODY)
	}

	return null
}

// A hidden input is inserted in place; any other input is fostered.
fn table_input(var p &Parser) Bool? {
	if not tok_attr_is_hidden_input(p) { return null }

	add_element(p)
	void oe_pop(p)
	return true
}

// A form is inserted and popped at once; the token then also runs in body.
fn table_form(var p &Parser) Bool? {
	if oe_contains(p, ht_atom.A_TEMPLATE) or p.form != NONE { return true }

	add_element(p)
	p.form = oe_pop(p)
	return null
}

// A select is inserted, fostered when directly under a table part.
fn table_select(var p &Parser) Bool {
	reconstruct_active_formatting_elements(p)
	if ht_set.is_table_context(top_atom(p)) { p.foster_parenting = true }
	add_element(p)
	p.foster_parenting = false
	p.frameset_ok = false
	p.im = InsertionMode.InSelectInTable
	return true
}

// A start tag in a table; null means the in-body rules run with foster parenting.
fn table_start(var p &Parser) Bool? {
	a := p.tok_atom
	r := table_start_structure(p, a)
	if r != null { return r }
	if a == ht_atom.A_TABLE { return not pop_until_table(p) }
	if HEAD_TAGS.contains(a) { return in_head_im(p) }
	if a == ht_atom.A_INPUT { return table_input(p) }
	if a == ht_atom.A_FORM { return table_form(p) }
	if a == ht_atom.A_SELECT { return table_select(p) }

	return null
}

// Closes the table; whether it was open.
fn pop_until_table(var p &Parser) Bool {
	if not pop_until(p, ht_const.SCOPE_TABLE, ht_atom.A_TABLE, -1, -1) { return false }

	reset_insertion_mode(p)
	return true
}

// An end tag in a table; null means the in-body rules run with foster parenting.
fn table_end(var p &Parser) Bool? {
	a := p.tok_atom

	if a == ht_atom.A_TABLE {
		void pop_until_table(p)
		return true
	}

	if TABLE_IGNORE_END.contains(a) { return true }
	if a == ht_atom.A_TEMPLATE { return in_head_im(p) }

	return null
}

// A token in a table; null means the in-body rules run with foster parenting.
fn table_token(var p &Parser) Bool? {
	ty := p.tok_ty
	if ty == ht_const.T_TEXT { return table_text(p) }
	if ty == ht_const.T_START { return table_start(p) }
	if ty == ht_const.T_END { return table_end(p) }

	if ty == ht_const.T_COMMENT {
		add_comment(p)
		return true
	}

	if ty == ht_const.T_DOCTYPE { return true }
	if ty == ht_const.T_ERROR { return in_body_im(p) }

	return null
}

export fn in_table_im(var p &Parser) Bool {
	r := table_token(p)
	if r != null { return r }

	return foster_in_body(p)
}

// Closes the caption and returns to the table; `again` is whether the token runs again.
fn close_caption(var p &Parser, again Bool) Bool {
	if not pop_until(p, ht_const.SCOPE_TABLE, ht_atom.A_CAPTION, -1, -1) { return true }

	clear_active_formatting_elements(p)
	p.im = InsertionMode.InTable
	return again
}

// A start tag in a caption.
fn caption_start(var p &Parser) Bool? {
	a := p.tok_atom
	if CAPTION_RESTART.contains(a) { return close_caption(p, false) }
	if a == ht_atom.A_SELECT { return enter_select_in_table(p) }

	return null
}

// An end tag in a caption.
fn caption_end(var p &Parser) Bool? {
	a := p.tok_atom
	if a == ht_atom.A_CAPTION { return close_caption(p, true) }
	if a == ht_atom.A_TABLE { return close_caption(p, false) }
	if CAPTION_IGNORE_END.contains(a) { return true }

	return null
}

// A token in a caption; null means the fallback rules run.
fn caption_token(var p &Parser) Bool? {
	ty := p.tok_ty
	if ty == ht_const.T_START { return caption_start(p) }
	if ty == ht_const.T_END { return caption_end(p) }

	return null
}

export fn in_caption_im(var p &Parser) Bool {
	r := caption_token(p)
	if r != null { return r }

	return in_body_im(p)
}

// A start tag in a column group.
fn column_group_start(var p &Parser) Bool? {
	a := p.tok_atom
	if a == ht_atom.A_HTML { return in_body_im(p) }
	if a == ht_atom.A_TEMPLATE { return in_head_im(p) }
	if a != ht_atom.A_COL { return null }

	add_element(p)
	void oe_pop(p)
	p.has_self_closing = false
	return true
}

// An end tag in a column group.
fn column_group_end(var p &Parser) Bool? {
	a := p.tok_atom
	if a == ht_atom.A_TEMPLATE { return in_head_im(p) }
	if a == ht_atom.A_COL { return true }
	if a != ht_atom.A_COLGROUP { return null }

	if oe_top_atom(p) == ht_atom.A_COLGROUP { pop_to(p, InsertionMode.InTable) }
	return true
}

// A token in a column group; null means the column group closes.
fn column_group_token(var p &Parser) Bool? {
	ty := p.tok_ty

	if ty == ht_const.T_TEXT {
		if add_leading_whitespace(p) { return true }
		return null
	}

	if ty == ht_const.T_COMMENT {
		add_comment(p)
		return true
	}

	if ty == ht_const.T_DOCTYPE { return true }
	if ty == ht_const.T_START { return column_group_start(p) }
	if ty == ht_const.T_END { return column_group_end(p) }
	if ty == ht_const.T_ERROR { return in_body_im(p) }

	return null
}

export fn in_column_group_im(var p &Parser) Bool {
	r := column_group_token(p)
	if r != null { return r }
	if oe_top_atom(p) != ht_atom.A_COLGROUP { return true }

	pop_to(p, InsertionMode.InTable)
	return false
}

// A start tag in a table section.
fn table_body_start(var p &Parser) Bool? {
	a := p.tok_atom

	if a == ht_atom.A_TR {
		clear_stack_to_context(p, ht_const.SCOPE_TABLE_BODY)
		return open_element(p, InsertionMode.InRow)
	}

	if a == ht_atom.A_TD or a == ht_atom.A_TH {
		return imply(p, ht_const.T_START, ht_atom.A_TR)
	}
	if BODY_RESTART.contains(a) {
		return leave_to(
			p, InsertionMode.InTable, ht_atom.A_TBODY, ht_atom.A_THEAD, ht_atom.A_TFOOT
		)
	}

	return null
}

// Closes the section when its end tag has a section in scope.
fn close_table_body(var p &Parser, a Int) Bool {
	if element_in_scope(p, ht_const.SCOPE_TABLE, a, -1, -1) {
		clear_stack_to_context(p, ht_const.SCOPE_TABLE_BODY)
		pop_to(p, InsertionMode.InTable)
	}

	return true
}

// An end tag in a table section.
fn table_body_end(var p &Parser) Bool? {
	a := p.tok_atom
	if SECTIONS.contains(a) { return close_table_body(p, a) }
	if a == ht_atom.A_TABLE {
		return leave_to(
			p, InsertionMode.InTable, ht_atom.A_TBODY, ht_atom.A_THEAD, ht_atom.A_TFOOT
		)
	}
	if BODY_IGNORE_END.contains(a) { return true }

	return null
}

// A token in a table body; null means the fallback rules run.
fn table_body_token(var p &Parser) Bool? {
	ty := p.tok_ty
	if ty == ht_const.T_START { return table_body_start(p) }
	if ty == ht_const.T_END { return table_body_end(p) }

	if ty == ht_const.T_COMMENT {
		add_comment(p)
		return true
	}

	return null
}

export fn in_table_body_im(var p &Parser) Bool {
	r := table_body_token(p)
	if r != null { return r }

	return in_table_im(p)
}

// A start tag in a row.
fn row_start(var p &Parser) Bool? {
	a := p.tok_atom

	if a == ht_atom.A_TD or a == ht_atom.A_TH {
		clear_stack_to_context(p, ht_const.SCOPE_TABLE_ROW)
		add_element(p)
		p.afe.append(0)
		p.im = InsertionMode.InCell
		return true
	}

	if ROW_RESTART.contains(a) {
		return leave_to(p, InsertionMode.InTableBody, ht_atom.A_TR, -1, -1)
	}

	return null
}

// An end tag in a row.
fn row_end(var p &Parser) Bool? {
	a := p.tok_atom

	if a == ht_atom.A_TR {
		void leave_to(p, InsertionMode.InTableBody, ht_atom.A_TR, -1, -1)
		return true
	}

	if a == ht_atom.A_TABLE {
		return leave_to(p, InsertionMode.InTableBody, ht_atom.A_TR, -1, -1)
	}

	if SECTIONS.contains(a) {
		if element_in_scope(p, ht_const.SCOPE_TABLE, a, -1, -1) {
			return imply(p, ht_const.T_END, ht_atom.A_TR)
		}
		return true
	}

	if ROW_IGNORE_END.contains(a) { return true }

	return null
}

// A token in a row; null means the fallback rules run.
fn row_token(var p &Parser) Bool? {
	ty := p.tok_ty
	if ty == ht_const.T_START { return row_start(p) }
	if ty == ht_const.T_END { return row_end(p) }

	return null
}

export fn in_row_im(var p &Parser) Bool {
	r := row_token(p)
	if r != null { return r }

	return in_table_im(p)
}

// Closes the cell and returns to the row.
fn close_cell(var p &Parser) Void {
	if pop_until(p, ht_const.SCOPE_TABLE, ht_atom.A_TD, ht_atom.A_TH, -1) {
		clear_active_formatting_elements(p)
	}
	p.im = InsertionMode.InRow
}

// A start tag in a cell.
fn cell_start(var p &Parser) Bool? {
	a := p.tok_atom
	if a == ht_atom.A_SELECT { return enter_select_in_table(p) }
	if not CELL_RESTART.contains(a) { return null }

	if pop_until(p, ht_const.SCOPE_TABLE, ht_atom.A_TD, ht_atom.A_TH, -1) {
		clear_active_formatting_elements(p)
		p.im = InsertionMode.InRow
		return false
	}

	return true
}

// An end tag in a cell.
fn cell_end(var p &Parser) Bool? {
	a := p.tok_atom

	if a == ht_atom.A_TD or a == ht_atom.A_TH {
		if pop_until(p, ht_const.SCOPE_TABLE, a, -1, -1) {
			clear_active_formatting_elements(p)
			p.im = InsertionMode.InRow
		}

		return true
	}

	if CELL_IGNORE_END.contains(a) { return true }
	if not CELL_CLOSE_END.contains(a) { return null }
	if not element_in_scope(p, ht_const.SCOPE_TABLE, a, -1, -1) { return true }

	close_cell(p)
	return false
}

// A token in a cell; null means the fallback rules run.
fn cell_token(var p &Parser) Bool? {
	ty := p.tok_ty
	if ty == ht_const.T_START { return cell_start(p) }
	if ty == ht_const.T_END { return cell_end(p) }

	return null
}

export fn in_cell_im(var p &Parser) Bool {
	r := cell_token(p)
	if r != null { return r }

	return in_body_im(p)
}
