import max from "@std/math/math.ms"

// Horizontal placement of a cell within its column's measured display width.
// Example: `Table(columns: [Align.Left, Align.Right])`.
export enum Align {
	Left  // Places unused column space after the cell.
	Right  // Places unused column space before the cell.
	Center  // Splits unused space, putting an odd extra space after the cell.
}

fn table_invalid(message &String) Error {
	return Error(f"table: {message}", kind: "EBADMSG")
}

// The index of the last non-empty cell in `row`, or null when all are empty.
fn last_filled(row &List[String]) UInt? {
	var end = row.length()
	while end > 0 and row[end - 1].is_empty() { end -= 1 }
	if end == 0 { return null }

	return end - 1
}

/*
Aligned text columns for terminal output. `columns` gives one alignment per column; `padding` is the
number of spaces between columns (default 2) and `indent` the spaces before each
non-blank line. Rows are added one at a time and rendered as LF-separated lines with no final LF.

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import Align, Table from "@std/cli/table.ms"

fn render() String! {
    var table = Table(columns: [Align.Left, Align.Right])
    table.add(["tea", "2"])?
    table.add(["coffee", "30"])?
    return ok(table.render())
}
```

Unicode widths use `String.display_width`: cell bytes stay intact and widths are estimates, not a promise
for every font or terminal. Cells containing controls (tabs, CR/LF, ESC, C1, U+2028, U+2029) are rejected by
`add`, never expanded or interpreted. Trailing columns whose cells are empty are omitted, so no line ends in
added padding; a table without rows renders as "".
*/
export type Table {
	// One alignment per column; also fixes the number of cells every row must have.
	columns List[Align]
	// Spaces between adjacent columns; the default is 2.
	padding UInt = 2
	// Spaces before each non-blank line.
	indent UInt = 0
	// The rows added so far, in order; `add` appends to it.
	rows List[List[String]] = []
	// The display width of every cell in `rows`, in the same shape.
	cell_widths List[List[UInt]] = []
	// The widest cell of each column, in display width.
	widths List[UInt] = []
}

// Appends a row of exactly one cell per column. A wrong cell count or a cell with
// controls returns EBADMSG.
fn var Table.add(row &List[String]) Void! {
	count := self.columns.length()
	if row.length() != count {
		return error(table_invalid(f"row has {row.length()} cells, expected {count}"))
	}

	var measured = List[UInt](reserve: row.length())
	for cell in row {
		measured.append(cell.display_width()?)
	}
	if self.widths.is_empty() {
		for _unused in 0..count {
			self.widths.append(0)
		}
	}
	for col in 0..count {
		self.widths[col] = max(self.widths[col], measured[col])
	}
	self.cell_widths.append(measured)
	self.rows.append(row.clone())
}

// One laid-out row: cells up to `last`, aligned per column, no trailing padding.
fn Table.render_row(index, last UInt, lead, gap &String) String {
	row := self.rows[index]
	var out = ""
	out += lead

	for col in 0..last + 1 {
		if col > 0 { out += gap }

		spare := self.widths[col] - self.cell_widths[index][col]
		before := self.before(col, spare)
		out += "".pad_start(before, " ")
		out += row[col]
		if col < last { out += "".pad_start(spare - before, " ") }
	}

	return out
}

// Lays out the rows added so far; the table is unchanged and can keep growing.
fn Table.render() String {
	var out = ""
	lead := "".pad_start(self.indent, " ")
	gap := "".pad_start(self.padding, " ")

	for index in 0..self.rows.length() {
		if index > 0 { out += "\n" }

		last := last_filled(self.rows[index])
		if last == null { continue }

		out += self.render_row(index, last, lead, gap)
	}

	return out
}

// Spaces placed before a cell: all spare for Right, half for Center, null for Left.
fn Table.before(col, spare UInt) UInt {
	return match self.columns[col] {
		Left => 0
		Right => spare
		Center => spare / 2
	}
}
