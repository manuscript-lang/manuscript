// ms: allow_effect ffi

/*
Terminal detection, size, and raw input with cursor and screen control, on Linux, macOS and Windows.

`terminal_capabilities` reports whether the standard streams are terminals and how many colors they support. `raw_mode` acquires a `RawTerminal` whose `events()` stream yields keys, text, pastes and resizes.

Bracketed paste and the extended keyboard protocols are on while the `RawTerminal` is held. A paste arrives as one `Paste` event, and on terminals that report them, Shift-Enter and Ctrl-Enter arrive as an `enter` key with modifiers. Cursor moves, erasing, the title and raw `write` go through the terminal, so they stay ordered with buffered program output.

Styling and width helpers are in `@std/cli/style.ms`; the diffed redraw is in `@std/cli/screen.ms`.
*/
import (
	Bytes from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	Queue from "@std/collections/queue.ms",
	ReadStream from "@std/io/io.ms",

	msstd_process_environment_map from "@std/internal/abi/process.ms",
	NativeRawTerminalRaw, ms_host_tty_bits, ms_terminal_raw_terminal_free,
	ms_terminal_read_bytes, msstd_terminal_raw_mode, msstd_terminal_raw_terminal_close,
	msstd_terminal_raw_terminal_share, msstd_terminal_raw_terminal_size,
	msstd_terminal_raw_terminal_write,
	msstd_terminal_size from "@std/internal/abi/runtime.ms",
	lossy_utf8 from "@std/internal/fs/path.ms",
	msstd_process_environment_is_set,
	msstd_system_is_windows from "@std/internal/process/process.ms",
	esc from "@std/internal/text/ascii.ms",
	utf8_sequence_size from "@std/internal/text/utf8.ms",
)

// Character columns and rows of a terminal window.
export type TerminalSize {
	// Width in character columns.
	columns UInt
	// Height in character rows.
	rows UInt
}

/*
What the current process can do with its standard streams as a terminal.
`colors` is 0 when output is not a terminal, `NO_COLOR` is set, or `TERM` is
`dumb`; otherwise 16, 256, or 16777216 from `TERM` and `COLORTERM`.
*/
export type TerminalCapabilities {
	// True when standard input is a terminal.
	input_is_terminal Bool
	// True when standard output is a terminal.
	output_is_terminal Bool
	// True when standard error is a terminal.
	error_is_terminal Bool
	// True when `raw_mode` can succeed on this host and the streams are terminals.
	raw_mode Bool
	// True when raw terminals deliver `Resize` events.
	resize_events Bool
	// Supported color count, or 0 when color output should be avoided.
	colors Int
}

/*
One decoded terminal input event. `Text` carries printable characters typed
together. `Key` names a non-printing or modified key: `enter`, `tab`,
`backspace`, `escape`, `space`, `up`, `down`, `left`, `right`, `home`, `end`,
`insert`, `delete`, `page_up`, `page_down`, `f1` to `f12`, or a letter with
`ctrl` or `alt` set. `Paste` carries text pasted as one unit, line breaks as `\n`. `Resize`
carries the new size.
*/
export enum TerminalEvent {
	// Printable characters typed together.
	Text(
		// The typed characters in order, as valid UTF-8 text.
		text String
	)
	// A named or modified key press.
	Key(
		// The key name, such as `enter`, `up`, or a lowercase letter.
		name String,
		// True when Control was held.
		ctrl Bool,
		// True when Alt was held.
		alt Bool,
		// True when Shift was held for a named key.
		shift Bool
	)
	// The terminal window changed size.
	Resize(
		// The new width in columns.
		columns UInt,
		// The new height in rows.
		rows UInt
	)
	// Text pasted through bracketed paste, delivered whole.
	Paste(
		// The pasted text with line breaks as `\n`.
		text String
	)
}

// The part of the screen cleared by `RawTerminal.erase`.
export enum EraseRegion {
	Screen  // Every cell of the screen; the cursor does not move.
	Line  // The whole cursor line.
	LineEnd  // From the cursor to the end of the line.
	LineStart  // From the start of the line to the cursor.
	ScreenEnd  // From the cursor to the end of the screen.
	ScreenStart  // From the start of the screen to the cursor.
	Scrollback  // The scrollback buffer above the screen.
}

// How far the input got in reading one escape sequence.
enum Scan {
	Incomplete  // More input is needed.
	Decoded  // A known event.
	Dropped  // Complete but unknown: skipped.
	Overlong  // Too long to be real: skip the rest of it.
	PasteStart  // The start of a bracketed paste.
}

// What one escape sequence in the input turned out to be.
type Parsed {
	kind Scan
	// Scalars consumed.
	used UInt
	event TerminalEvent?
}

fn key(name &String, ctrl, alt, shift Bool) TerminalEvent {
	return TerminalEvent.Key(name.clone(), ctrl, alt, shift)
}

fn plain(name &String) TerminalEvent {
	return key(name, false, false, false)
}

fn control(b Int, alt Bool) TerminalEvent {
	if b == 13 or b == 10 { return key("enter", false, alt, false) }
	if b == 9 { return key("tab", false, alt, false) }
	if b == 127 or b == 8 { return key("backspace", false, alt, false) }
	if b == 0 { return key("space", true, alt, false) }

	letters := "abcdefghijklmnopqrstuvwxyz[\\]^_"
	return key(ascii_at(letters, b - 1, "?"), true, alt, false)
}

// The character at byte `index` of the ASCII `table`, or `fallback` outside it.
fn ascii_at(table &String, index Int, fallback &String) String {
	at := index.to_uint64()
	if at == null or at >= table.length() { return fallback.clone() }

	return table.view(at, at + 1).clone()
}

// The name of function key `n` of a `CSI n ~` sequence, which skips 16 and 22.
fn function_key(n Int) String {
	if n == 16 or n == 22 { return "" }

	number := if n <= 15 { n - 10 } else if n <= 21 { n - 11 } else { n - 12 }
	return f"f{number}"
}

fn tilde_key(n Int) String {
	named := [
		"", "home", "insert", "delete", "end", "page_up", "page_down", "home", "end"
	]
	if n >= 1 and n <= 8 { return named[n].clone() }
	if n >= 11 and n <= 24 { return function_key(n) }

	return ""
}

fn letter_key(c Int) String {
	if c >= 65 and c <= 68 { return ["up", "down", "right", "left"][c - 65].clone() }
	if c >= 80 and c <= 83 { return f"f{c - 79}" }
	if c == 72 { return "home" }
	if c == 70 { return "end" }

	return ""
}

// Applies an xterm modifier parameter (1 plus shift 1, alt 2, ctrl 4) to a key event.
fn with_modifiers(event &TerminalEvent, modifier Int) TerminalEvent {
	if modifier <= 1 { return event.clone() }

	bits := modifier - 1

	match event {
		Key(name, _, _, _) => {
			return key(name, bits / 4 % 2 == 1, bits / 2 % 2 == 1, bits % 2 == 1)
		}
		Text(_) => return event.clone()
		Resize(_, _) => return event.clone()
		Paste(_) => return event.clone()
	}
}

ascii := " !\"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_`abcdefghijklmnopqrstuvwxyz{|}~"

// The key a Unicode code point reported by `CSI u` or modifyOtherKeys names.
fn code_key(code Int) TerminalEvent? {
	if code == 13 or code == 57414 { return plain("enter") }
	if code == 9 { return plain("tab") }
	if code == 27 { return plain("escape") }
	if code == 127 or code == 8 { return plain("backspace") }
	if code == 32 { return plain("space") }
	if code < 32 { return null }

	// Printable ASCII only; other code points are not reported as keys.
	if code > 126 { return null }

	return plain(ascii_at(ascii, code - 32, " "))
}

// The first colon-separated sub-parameter of a CSI parameter, as a number.
fn first_number(part &String) Int {
	head := part.split(":")[0]
	return head.parse_int() or 0
}

// The key a CSI sequence with parameters `params` and final byte `last` reports, if
// any.
fn csi_key(params &String, last Int) TerminalEvent? {
	numbers := params.split(";").map(first_number)
	modifier := numbers.get_or(1, 1)

	if last == 90 {
		// Backtab always carries Shift; a modifier parameter adds Control and Alt.
		bits := if modifier > 1 { modifier - 1 } else { 0 }
		return key("tab", bits / 4 % 2 == 1, bits / 2 % 2 == 1, true)
	}

	var event TerminalEvent? = null

	if last == 117 {
		event = code_key(numbers[0])
	} else if last == 126 and numbers[0] == 27 {
		event = code_key(numbers.get_or(2, 0))
	} else if last == 126 {
		name := tilde_key(numbers[0])
		if not name.is_empty() { event = plain(name) }
	} else {
		name := letter_key(last)
		if not name.is_empty() { event = plain(name) }
	}

	found := event
	if found != null { return with_modifiers(found, modifier) }

	return null
}

fn parsed(kind Scan, used UInt) Parsed {
	return Parsed(kind: kind, event: null, used: used)
}

fn decoded(event TerminalEvent, used UInt) Parsed {
	return Parsed(kind: Scan.Decoded, event: event, used: used)
}

// The scalar value of a one-scalar string.
fn code_of(c &String) Int {
	return c.scalar_at(0, -1)
}

// A CSI sequence whose final byte `c` is at `j`: a bracketed-paste start, a key, or an
// unknown sequence to skip.
fn csi_final(buf &List[String], at, j UInt, c Int) Parsed {
	params := buf.slice(at + 2, j).clone().get_or(List[String]()).join("")
	if c == 126 and params == "200" { return parsed(Scan.PasteStart, j + 1 - at) }

	event := csi_key(params, c)
	if event != null { return decoded(event, j + 1 - at) }

	return parsed(Scan.Dropped, j + 1 - at)
}

// Reads the CSI sequence starting at `at` (`ESC [`).
fn csi_at(buf &List[String], at UInt) Parsed {
	start := at + 2
	var j UInt = start

	while j < buf.length() {
		c := code_of(buf[j])
		is_param := c >= 32 and c <= 63
		if j - start >= 128 and is_param { return parsed(Scan.Overlong, j - at) }
		if c >= 64 and c <= 126 { return csi_final(buf, at, j, c) }
		if not is_param { return parsed(Scan.Dropped, j - at) }

		j += 1
	}

	return parsed(Scan.Incomplete, 0)
}

// Reads the escape sequence starting at `at`, which holds ESC.
fn escape_at(buf &List[String], at UInt) Parsed {
	if at + 1 >= buf.length() { return parsed(Scan.Incomplete, 0) }

	c := code_of(buf[at + 1])
	if c == 91 { return csi_at(buf, at) }

	if c == 79 {
		if at + 2 >= buf.length() { return parsed(Scan.Incomplete, 0) }

		name := letter_key(code_of(buf[at + 2]))
		if name.is_empty() { return parsed(Scan.Dropped, 3) }

		return decoded(plain(name), 3)
	}

	if c == 27 { return decoded(plain("escape"), 1) }
	if c < 32 or c == 127 { return decoded(control(c, true), 2) }
	if c == 32 { return decoded(key("space", false, true, false), 2) }

	return decoded(key(buf[at + 1], false, true, false), 2)
}

// A paste longer than this many scalars keeps its most recent ones.
max_paste UInt := 16777216

// Paste text with CRLF and lone CR line breaks turned into LF.
fn normalise_paste(body &List[String]) String {
	return body.join("").replace_each({"\r\n": "\n", "\r": "\n"})
}

// Ends the run of plain characters as one Text event.
fn end_run(var run &List[String], var out &List[TerminalEvent]) Void {
	if run.is_empty() { return }

	out.append(TerminalEvent.Text(run.join("")))
	run = List[String]()
}

/*
Turns terminal input text into `TerminalEvent`s. `decode` takes what a read returned and may hold back an
incomplete escape sequence for the next call; `flush` resolves a held lone escape into the Escape key once input
has gone quiet. Bracketed pastes become one `Paste` event however the input is split. `Resize` events do not come
from input; the event stream adds them.
*/
export type TerminalDecoder {
	// Characters of an escape sequence that is not complete yet.
	pending List[String]
	// True between the paste start and end markers.
	pasting Bool
	// Characters of the paste so far.
	paste List[String]
	// True while the rest of an overlong CSI sequence is being dropped.
	discarding Bool
}

// True when an escape sequence is waiting for more input.
fn TerminalDecoder.partial() Bool {
	return not self.pending.is_empty() and not self.pasting
}

// Resolves a held lone escape into the Escape key and drops any other unfinished
// sequence.
fn var TerminalDecoder.flush() List[TerminalEvent] {
	var out = List[TerminalEvent]()
	if not self.partial() { return out }

	if self.pending.length() == 1 {
		out.append(plain("escape"))
	}
	self.pending = List[String]()
	return out
}

// Takes pasted characters from `buf` at `at`; returns where ordinary input resumes.
fn var TerminalDecoder.take_paste(
	buf &List[String], at UInt, var out &List[TerminalEvent]
) UInt {
	old := self.paste.length()
	self.paste.extend(buf.drop(at))

	end_marker := ["\u{1b}", "[", "2", "0", "1", "~"]
	start UInt := if old > 5 { old - 5 } else { 0 }

	for j in start..(self.paste.length() + 1) {
		if j + 6 > self.paste.length() { break }

		if part := self.paste.slice(j, j + 6) {
			if part == end_marker {
				out.append(TerminalEvent.Paste(normalise_paste(self.paste.take(j))))

				used := j + 6 - old
				self.paste = List[String]()
				self.pasting = false
				return at + used
			}
		}
	}

	if self.paste.length() > max_paste {
		self.paste = self.paste.drop(max_paste / 2)
	}
	return buf.length()
}

// Drops a character of an overlong CSI sequence; the sequence ends at a final byte or
// any character that is not part of one. Returns where reading resumes.
fn var TerminalDecoder.skip_discarded(b Int, i UInt) UInt {
	if b >= 32 and b <= 126 {
		if b >= 64 { self.discarding = false }
		return i + 1
	}

	self.discarding = false
	return i
}

// Reads the escape sequence at `i`; returns where reading resumes, or `null` when it
// is incomplete and was kept for the next call.
fn var TerminalDecoder.take_escape(
	buf &List[String], i UInt, var out &List[TerminalEvent]
) UInt? {
	r := escape_at(buf, i)

	if r.kind == Scan.Incomplete {
		self.pending = buf.drop(i)
		return null
	}

	if r.kind == Scan.Overlong { self.discarding = true }

	if r.kind == Scan.PasteStart {
		self.pasting = true
		self.paste = List[String]()
	}

	event := r.event
	if event != null { out.append(event.clone()) }
	return i + r.used
}

// Handles the character at `i`; returns where reading resumes, or `null` to stop.
fn var TerminalDecoder.step(
	buf &List[String], i UInt, var run &List[String], var out &List[TerminalEvent]
) UInt? {
	b := code_of(buf[i])
	if self.pasting { return self.take_paste(buf, i, out) }
	if self.discarding { return self.skip_discarded(b, i) }

	if b != 27 and b >= 32 and b != 127 {
		run.append(buf[i].clone())
		return i + 1
	}

	end_run(run, out)

	if b != 27 {
		out.append(control(b, false))
		return i + 1
	}

	return self.take_escape(buf, i, out)
}

// Decodes input text into events.
fn var TerminalDecoder.decode(text &String) List[TerminalEvent] {
	buf := self.pending.concat(text.chars())
	self.pending = List[String]()

	var out = List[TerminalEvent]()
	var run = List[String]()
	var i UInt = 0

	while i < buf.length() {
		next := self.step(buf, i, run, out)
		if next == null { return out }

		i = next
	}

	end_run(run, out)
	return out
}

// A decoder with nothing pending.
export fn terminal_decoder() TerminalDecoder {
	return TerminalDecoder(
		pending: List[String](), pasting: false, paste: List[String](),
		discarding: false
	)
}

fn read_size(handle &NativeRawTerminal) TerminalSize? {
	if raw := msstd_terminal_raw_terminal_size(handle.raw) { return raw }
	return null
}

fn resized(now &TerminalSize, before &TerminalSize?) Bool {
	last := before
	if last != null { return last.columns != now.columns or last.rows != now.rows }

	return false
}

fn incomplete_tail(raw &Bytes) UInt {
	n := raw.length()
	limit := n.min(3)
	var back UInt = 1

	while back <= limit {
		byte := raw[n - back]

		if (byte.to_int() & 192) != 128 {
			if utf8_sequence_size(byte.to_int()) > back { return back }
			return 0
		}

		back += 1
	}

	return 0
}

// Reads bytes from a raw terminal's native handle and decodes them into events.
type TerminalEvents {
	handle RawHandle
	decoder TerminalDecoder
	queue Queue[TerminalEvent]
	size TerminalSize?
	carry Bytes = "".to_bytes()
}

// The next event already decoded, if any.
fn var TerminalEvents.pop() TerminalEvent? {
	return self.queue.dequeue()
}

// Queues decoded events behind those already waiting.
fn var TerminalEvents.push(events List[TerminalEvent]) Void {
	for event in events {
		void self.queue.enqueue(event)
	}
}

// A resize wakes the read without input (SIGWINCH on Unix, a console record on
// Windows), so the size is compared on every wake.
fn var TerminalEvents.resize_event() TerminalEvent? {
	current := read_size(self.handle.native)
	if current == null { return null }

	changed := resized(current, self.size)
	self.size = current.clone()
	if not changed { return null }

	return TerminalEvent.Resize(current.columns, current.rows)
}

// Reads bytes and decodes them into the queue; a quiet pause resolves a lone escape
// into the Escape key.
fn var TerminalEvents.fill() Void! {
	waiting := self.decoder.partial()
	raw := ms_terminal_read_bytes(self.handle.native.raw, waiting)?

	if raw == null {
		if waiting { self.push(self.decoder.flush()) }
		return ok(void)
	}

	all := if self.carry.is_empty() { raw } else { self.carry.concat(raw) }
	tail := incomplete_tail(all)
	complete := all.length() - tail
	text := lossy_utf8(all.view(0, complete))
	self.carry = all.view(complete, all.length()).clone()

	if not text.is_empty() {
		self.push(self.decoder.decode(text))
	} else if waiting {
		self.push(self.decoder.flush())
	}
}

fn var TerminalEvents.next() TerminalEvent?! {
	while true {
		queued := self.pop()
		if queued != null { return ok(queued) }

		resized_event := self.resize_event()
		if resized_event != null { return ok(resized_event) }

		self.fill()?
	}
}

fn move TerminalEvents.close() Void! {
	return ok()
}

// Cursor positions beyond this are refused: older terminals cannot take larger numbers.
max_position := 65534

/*
Raw terminal input and cursor control. Closing it, or leaving the
scope that acquired it by return, error, fault, or cancellation, restores the
original terminal settings, shows the cursor, and leaves the alternate screen.
In raw mode, Ctrl-C arrives as a `c` key with `ctrl` set instead of cancelling.
*/
export opaque type RawTerminal {
	// The runtime handle; the event stream holds another on the same terminal.
	handle RawHandle
}

// Restores the terminal; closing again does nothing.
fn move RawTerminal.close() Void! {
	msstd_terminal_raw_terminal_close(self.handle.native.raw)
}

// Input events as a stream: keys, text and resizes, one per read. Waits honor
// cancellation and promise timeouts. The stream ends with an error once the
// terminal is closed; closing the stream leaves the terminal open.
fn RawTerminal.events() ReadStream[TerminalEvent] {
	return ReadStream[TerminalEvent](TerminalEvents(
		RawHandle(NativeRawTerminal(
			raw: msstd_terminal_raw_terminal_share(self.handle.native.raw)
		)),
		terminal_decoder(),
		Queue[TerminalEvent](),
		read_size(self.handle.native),
		"".to_bytes(),
	))
}

// Returns the current terminal size, or `EBADF` after close.
fn RawTerminal.size() TerminalSize! {
	return msstd_terminal_raw_terminal_size(self.handle.native.raw)
}

// Writes text or escape sequences to the terminal, after any buffered program
// output. Fails with `EBADF` after close.
fn RawTerminal.write(text &String) Void! {
	return msstd_terminal_raw_terminal_write(self.handle.native.raw, text)
}

// Moves the cursor to a zero-based row and column; negative or very large values
// return `EINVAL`.
fn RawTerminal.move_cursor(row, column Int) Void! {
	if row < 0 or column < 0 or row > max_position or column > max_position {
		return error(Error("position out of range", kind: "EINVAL"))
	}
	return self.write(f"{esc}[{row + 1};{column + 1}H")
}

// Moves the cursor down by `rows` and right by `columns`; negative values move up
// and left. The cursor stops at the screen edge.
fn RawTerminal.move_by(rows, columns Int) Void! {
	var out = ""
	if rows < 0 { out = f"{out}{esc}[{0 - rows}A" }
	if rows > 0 { out = f"{out}{esc}[{rows}B" }
	if columns > 0 { out = f"{out}{esc}[{columns}C" }
	if columns < 0 { out = f"{out}{esc}[{0 - columns}D" }
	if out.is_empty() { return ok() }

	return self.write(out)
}

// Moves the cursor to a zero-based column of its current row.
fn RawTerminal.move_to_column(column Int) Void! {
	if column < 0 or column > max_position {
		return error(Error("position out of range", kind: "EINVAL"))
	}
	return self.write(f"{esc}[{column + 1}G")
}

// Remembers the cursor position for `restore_cursor`.
fn RawTerminal.save_cursor() Void! {
	return self.write(f"{esc}7")
}

// Returns to the position remembered by `save_cursor`.
fn RawTerminal.restore_cursor() Void! {
	return self.write(f"{esc}8")
}

// Shows or hides the cursor until the terminal is restored on close.
fn RawTerminal.show_cursor(visible Bool) Void! {
	return self.write(if visible { f"{esc}[?25h" } else { f"{esc}[?25l" })
}

// Erases the selected screen region without moving the cursor.
fn RawTerminal.erase(region EraseRegion) Void! {
	return match region {
		Screen => self.write(f"{esc}[2J")
		Line => self.write(f"{esc}[2K")
		LineEnd => self.write(f"{esc}[K")
		LineStart => self.write(f"{esc}[1K")
		ScreenEnd => self.write(f"{esc}[J")
		ScreenStart => self.write(f"{esc}[1J")
		Scrollback => self.write(f"{esc}[3J")
	}
}

// Erases the screen and moves the cursor to the top left.
fn RawTerminal.clear() Void! {
	return self.write(f"{esc}[2J{esc}[H")
}

// Sets the window title. BEL, ESC, and U+009C are removed first, so the text cannot end
// the title early or start another escape sequence.
fn RawTerminal.set_title(title &String) Void! {
	clean := title.replace("\u{7}", "").replace(esc, "").replace("\u{9c}", "")
	return self.write(f"{esc}]2;{clean}\u{7}")
}

// What the native `raw_mode` returns: the runtime handle itself.
export opaque type RawHandle {
	// The runtime terminal handle.
	native NativeRawTerminal
}

// Reports terminal availability and color support without changing terminal state.
// ms: effect std.console.read
export fn terminal_capabilities() TerminalCapabilities {
	bits := ms_host_tty_bits()
	in_tty := (bits & 1) != 0
	out_tty := (bits & 2) != 0
	err_tty := (bits & 4) != 0
	raw := in_tty and out_tty
	var colors = 0

	if out_tty and not msstd_process_environment_is_set("NO_COLOR") {
		win := msstd_system_is_windows()
		colorterm := env_text("COLORTERM", win)
		colors = color_depth(win, env_text("TERM", win) or "", colorterm)
	}

	return TerminalCapabilities(
		input_is_terminal: in_tty, output_is_terminal: out_tty,
		error_is_terminal: err_tty, raw_mode: raw, resize_events: raw, colors: colors
	)
}

// Returns the terminal size, or `ENOTTY` when output is redirected.
// ms: effect std.console.read
export fn terminal_size() TerminalSize! {
	return msstd_terminal_size()
}

// Acquires raw input and, when `alternate_screen` is true, switches to the alternate
// screen. Returns `EBUSY` while another raw terminal is open and `ENOTTY` when the
// streams are redirected.
// ms: effect std.console.read
// ms: effect std.console.write
export fn raw_mode(alternate_screen Bool = false) RawTerminal! {
	leave := if alternate_screen { f"{esc}[?1049l" } else { "" }
	enter := if alternate_screen { f"{esc}[?1049h" } else { "" }

	// The restore text runs on close, at scope exit and at process exit: cursor, key
	// protocols, paste, screen.
	native := NativeRawTerminal(
		raw: msstd_terminal_raw_mode(
			f"{esc}[?25h{esc}[<u{esc}[>4;0m{esc}[?2004l{leave}"
		)?
	)
	msstd_terminal_raw_terminal_write(
		native.raw, f"{enter}{esc}[?2004h{esc}[>4;2m{esc}[>1u"
	)?
	return ok(RawTerminal(handle: RawHandle(native)))
}

type NativeRawTerminal {
	raw Ptr[NativeRawTerminalRaw]?
}

fn move NativeRawTerminal.drop() Void {
	ms_terminal_raw_terminal_free(self.raw)
}

fn env_text(name &String, win Bool) String? {
	env := msstd_process_environment_map()
	if env.is_error() { return null }

	for entry in env.get() {
		key := if win { entry.key.upper() } else { entry.key.clone() }
		if key == name { return entry.value.clone() }
	}

	return null
}

fn color_depth(win Bool, term &String, colorterm &String?) Int {
	if term == "dumb" { return 0 }
	if win {
		return if colorterm == null and term.contains(
			"256color"
		) { 256 } else { 16777216 }
	}
	if colorterm == "truecolor" or colorterm == "24bit" { return 16777216 }

	return if term.contains("256color") { 256 } else { 16 }
}
