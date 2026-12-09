// ms: allow_effect std.console.read

/*
Diffed redraw of a block of terminal rows.

A `Screen` remembers the rows it drew last. `draw` takes the rows the program wants now, finds the first row that
differs, and rewrites only from there down, so a prompt that grows a line at a time or a streaming answer repaints a
few rows instead of the whole block. Rows are plain strings that may carry escape sequences (see `@std/cli/style.ms`)
and must not be wider than the terminal; `wrap_text` and `truncate_text` produce rows that fit. The block sits at
the bottom of normal output, so scrollback above it is kept; `Screen.draw` clears everything only when a changed row has
already scrolled out of view. Every redraw is one write inside synchronized-output markers, so terminals that support
them show no half-drawn frame.

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import screen from "@std/cli/screen.ms"
import raw_mode from "@std/cli/terminal.ms"

fn main() Void! {
    raw := raw_mode()?
    var out = screen()
    out.draw(raw, ["> hello", "status: ready"], 0, 7)?
}
```
*/
import RawTerminal, terminal_size from "@std/cli/terminal.ms"

esc := "\u{1b}"

// Rows drawn so far and where the cursor was left, for diffing the next draw.
export opaque type Screen {
	// The rows drawn last.
	previous List[String]
	// The row, within `previous`, where the cursor was left.
	cursor_row Int
	// Terminal height in rows, used to tell whether a changed row is still in view.
	height Int
}

// Draws `rows` on `terminal` and leaves the cursor at `cursor_row` (an index into
// `rows`; a negative value means the first row) and `cursor_column` (0 is the left
// edge).
fn var Screen.draw(
	terminal RawTerminal, rows List[String], cursor_row, cursor_column Int
) Void! {
	return terminal.write(self.render(rows, cursor_row, cursor_column))
}

// Each row from `from` on, its line cleared first, joined by line breaks; the cursor
// ends on the last row.
fn redraw(rows List[String], from Int) String {
	var out = ""

	for i in from..rows.length() {
		if i > from { out += "\r\n" }
		out += f"{esc}[2K"
		out += rows[i]
	}

	return out
}

// Moves from row `at` to row `goal` and across to `column`, then ends the synchronized
// update.
fn park(at, goal, column Int) String {
	var out = vertical(at, goal)
	if column > 0 { out += f"{esc}[{column}C" }
	return out + f"{esc}[?2026l"
}

// The row to move to before drawing from `diff`: the first changed row, kept on a drawn
// one.
fn approach_row(diff, last Int) Int {
	target := if diff > last { last } else { diff }
	return if target < 0 { 0 } else { target }
}

// The bytes that turn what was drawn last into `rows`, which also become what was
// drawn last. `draw` writes them; tests and custom outputs can use them directly.
fn var Screen.render(rows List[String], cursor_row, cursor_column Int) String {
	var diff = first_difference(self.previous, rows)
	last := self.previous.length() - 1
	unreachable := (
		not self.previous.is_empty() and diff < self.previous.length() - self.height
	)
	var out = f"{esc}[?2026h"
	var at = self.cursor_row

	if unreachable {
		// A changed row scrolled out of reach: clear screen and scrollback and draw
		// everything.
		out += f"{esc}[2J{esc}[3J{esc}[H"
		at = 0
		diff = 0
	} else {
		target := approach_row(diff, last)
		out += vertical(at, target)
		at = target

		if diff > last and last >= 0 and diff < rows.length() {
			// Only new rows: step below the last drawn one.
			out += "\r\n"
			at = diff
		}
	}

	if diff < rows.length() {
		out += redraw(rows, diff)
		at = rows.length() - 1
	}

	// Identical rows leave the cursor on the last drawn row; clearing from there would
	// erase it.
	if diff < rows.length() or diff < self.previous.length() { out += f"{esc}[J" }

	goal := if cursor_row < 0 { 0 } else { cursor_row }
	out += park(at, goal, cursor_column)
	self.previous = rows.clone()
	self.cursor_row = goal
	return out
}

// Forgets what was drawn, for use after something wrote to the terminal behind the
// screen; the next draw starts at the cursor.
fn var Screen.reset() Void {
	self.previous = List[String]()
	self.cursor_row = 0

	size := terminal_size()
	if size.is_ok() { self.height = size.get().rows }
}

// Updates the terminal height after a `Resize` event.
fn var Screen.resize(rows Int) Void {
	self.height = rows
}

// A screen that starts drawing at the current cursor row; the height is the terminal's,
// or 24 when unknown.
// ms: effect std.console.read
export fn screen() Screen {
	size := terminal_size()
	rows := if size.is_error() { 24 } else { size.get().rows }
	return Screen(previous: List[String](), cursor_row: 0, height: rows)
}

fn first_difference(before, after List[String]) Int {
	limit := if before.length() < after.length() { before.length() } else { after.length() }
	var i = 0
	while i < limit and before[i] == after[i] { i += 1 }
	return i
}

// The sequence moving the cursor from row `from` to row `to` within the block, then to
// the line start.
fn vertical(from, to Int) String {
	if from > to { return f"{esc}[{from - to}A\r" }
	if from < to { return f"{esc}[{to - from}B\r" }

	return "\r"
}
