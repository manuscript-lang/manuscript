import (
	Bytes from "@std/bytes.ms",
	YamlValue from "@std/data/yaml.ms",
	parse_int from "@std/math/math.ms",
	from_scalars from "@std/string.ms",
	is_digit, is_hex_digit from "@std/unicode.ms",

	utf8_width from "@std/internal/text/utf8.ms",
	Context, Flow, advance, blank, blank_trim_view, cur, flow_indicator, flow_invalid,
	flow_position, separates_colon, step, yaml_invalid,
	yaml_unsupported from "@std/internal/yaml/scan.ms",
)

// Scalar syntax for the YAML parser: quoted strings, plain scalar classification, tags
// and anchor names. Everything here works on text and returns text or a classification.

// How a plain scalar resolves under the core schema.
enum ScalarKind {
	Null
	True
	False
	Number
	Text
}

ESCAPE_MAP Map[String, String] := {
	"0": "\u{0}", "a": "\u{7}", "b": "\u{8}", "t": "\t", "\t": "\t", "n": "\n",
	"v": "\u{b}", "f": "\u{c}", "r": "\r", "e": "\u{1b}", "N": "\u{85}", "_": "\u{a0}",
	"L": "\u{2028}", "P": "\u{2029}", " ": " ", "\"": "\"", "/": "/", "\\": "\\"
}
KEYWORD_KINDS Map[String, ScalarKind] := {
	"~": ScalarKind.Null, "null": ScalarKind.Null, "Null": ScalarKind.Null,
	"NULL": ScalarKind.Null, "true": ScalarKind.True, "True": ScalarKind.True,
	"TRUE": ScalarKind.True, "false": ScalarKind.False, "False": ScalarKind.False,
	"FALSE": ScalarKind.False
}

// Reads the empty lines after a line break inside a quoted scalar, whose first break
// has been consumed. With no empty lines the break folds to one space; with empty lines
// each becomes a newline and the first break adds nothing. An escaped break adds
// nothing even when no empty lines follow it.
fn folded_break(var flow &Flow, escaped Bool) String {
	var result = ""

	while true {
		while blank(cur(flow)) { flow.pos += 1 }
		if cur(flow) != 10 { break }

		flow.pos += 1
		result = result.concat("\n")
	}

	if result == "" and not escaped { return " " }

	return result
}

// The text of a `\x`, `\u` or `\U` escape, whose letter has been consumed.
fn hex_escape(var flow &Flow, letter &String) String! {
	digits UInt := if letter == "u" { 4 } else if letter == "U" { 8 } else { 2 }
	start := flow.pos
	for ignored in 0..digits {
		if not is_hex_digit(step(flow)) {
			return error(flow_invalid(flow, "invalid Unicode escape"))
		}
	}

	parsed := parse_int(flow.text.view(start, flow.pos), 16)
	if parsed.is_error() { return error(flow_invalid(flow, "invalid Unicode escape")) }
	if text := from_scalars([parsed.get()]) { return ok(text) }

	return error(flow_invalid(flow, "invalid Unicode scalar"))
}

// Reads the escape after a backslash into `result`.
fn quoted_escape(var flow &Flow, var result &String) Void! {
	letter := advance(flow)

	if letter == "\n" {
		result += folded_break(flow, escaped: true)
		return ok()
	}

	if letter == "x" or letter == "u" or letter == "U" {
		result += hex_escape(flow, letter)?
		return ok()
	}

	mapped := ESCAPE_MAP.get(letter)
	if mapped == null { return error(flow_invalid(flow, "invalid string escape")) }

	result += mapped
}

// Handles a quote character inside a quoted scalar and reports whether it closes the
// scalar: a doubled single quote is one literal quote.
fn close_quote(var flow &Flow, quote &String, var result, whitespace &String) Bool {
	result += whitespace
	whitespace = ""

	if quote == "'" and cur(flow) == 39 {
		flow.pos += 1
		result += "'"
		return false
	}

	return true
}

// Reads one source character of a quoted scalar into `result`, holding blanks back in
// `whitespace` until a later character shows they are not trailing. Reports whether the
// closing quote was read.
fn quoted_char(var flow &Flow, quote &String, var result, whitespace &String) Bool! {
	c := advance(flow)
	if c == "" { return error(flow_invalid(flow, "unterminated string")) }
	if c == quote { return ok(close_quote(flow, quote, result, whitespace)) }

	if c == "\n" {
		whitespace = ""
		result += folded_break(flow, escaped: false)
		return ok(false)
	}

	if c == " " or c == "\t" {
		whitespace += c
		return ok(false)
	}

	result += whitespace
	whitespace = ""

	if c == "\\" and quote == "\"" {
		quoted_escape(flow, result)?
	} else {
		result += c
	}

	return ok(false)
}

// A single- or double-quoted scalar at the cursor, decoded.
export fn quoted(var flow &Flow) String! {
	quote := advance(flow)
	var result = ""
	var whitespace = ""
	while true {
		if quoted_char(flow, quote, result, whitespace)? { return ok(result) }
	}
}

fn digit_text(text &String) Bool {
	return text != "" and text.scalar_values().all(code => is_digit(code))
}

// `text` without one leading sign, borrowed from `text`.
fn signed_rest(hold text &String) &String {
	if text.starts_with("+") or text.starts_with("-") {
		return text.view(1, text.length())
	}
	return text.view(0, text.length())
}

// An unsigned `0x` or `0o` integer.
fn based_number(clean, text &String) Bool {
	if clean != text or clean.length() <= 2 { return false }

	is_hex := clean.starts_with("0x")
	return clean.view(2, clean.length()).scalar_values().all(
		c => if is_hex { is_hex_digit(c) } else { c >= 48 and c <= 55 }
	)
}

fn is_ascii_digit(b UInt8) Bool {
	return b >= b'0' and b <= b'9'
}

fn skip_ascii_digits(raw &Bytes, var i &UInt) Bool {
	start := i
	while i < raw.length() and is_ascii_digit(raw.get(i)) {
		i += 1
	}
	return i > start
}

fn decimal_exponent(raw &Bytes, start UInt) Bool {
	n := raw.length()
	e := raw.get(start)
	if e != b'e' and e != b'E' { return false }

	var i = start + 1
	if i < n and (raw.get(i) == b'+' or raw.get(i) == b'-') { i += 1 }
	return skip_ascii_digits(raw, i) and i == n
}

// A decimal mantissa (`12`, `1.5`, `.5`, `1.`) with an optional exponent
// (`e[+-]?[0-9]+`).
fn decimal_number(clean &String) Bool {
	raw := clean.view_bytes()
	n := raw.length()
	if n == 0 { return false }

	var i UInt = 0
	whole_digits := skip_ascii_digits(raw, i)
	var frac_digits = false

	if i < n and raw.get(i) == b'.' {
		i += 1
		frac_digits = skip_ascii_digits(raw, i)
	}

	if not whole_digits and not frac_digits { return false }
	if i == n { return true }

	return decimal_exponent(raw, i)
}

fn is_special_float(clean, text &String) Bool {
	return (
		clean == ".inf" or clean == ".Inf" or clean == ".INF" or text == ".nan"
		or text == ".NaN" or text == ".NAN"
	)
}

fn numeric(text &String) Bool {
	first := text.scalar_at(0, default: 0)
	if first != 43 and first != 45 and first != 46 and not is_digit(first) {
		return false
	}

	clean := signed_rest(text)
	if is_special_float(clean, text) { return true }
	if clean.starts_with("0x") or clean.starts_with("0o") {
		return based_number(clean, text)
	}

	return decimal_number(clean)
}

// How the plain scalar `text` resolves: null, a boolean, a number or a string.
export fn plain_kind(text &String) ScalarKind {
	if text == "" { return ScalarKind.Null }

	kind := KEYWORD_KINDS.get(text)
	if kind != null { return kind }
	if numeric(text) { return ScalarKind.Number }

	return ScalarKind.Text
}

// Whether a tag makes a scalar a string whatever its spelling.
export fn string_tag(tag &String) Bool {
	return tag == "!" or tag == "tag:yaml.org,2002:str"
}

// Folds a plain scalar that continues across lines: a single line break becomes one
// space, and each blank line becomes a newline.
fn fold_plain(text String) String {
	if not text.contains("\n") { return text }

	var result = ""
	var blanks UInt = 0
	var first = true

	for line in text.split("\n") {
		trimmed := blank_trim_view(line)

		if trimmed == "" {
			blanks += 1
			continue
		}

		if not first { result += if blanks == 0 { " " } else { "\n".repeat(blanks) } }
		result += trimmed
		blanks = 0
		first = false
	}

	return result
}

// Consumes characters until end of input or a character in `stop`.
fn read_until(var flow &Flow, stop &String) String {
	start := flow.pos
	rest := flow.text.view(start, flow.text.length())
	flow.pos = start + (rest.index_any(stop) or rest.length())
	return flow.text.slice(start, flow.pos)
}

// The name of an anchor or alias after its `&` or `*`.
export fn anchor_name(var flow &Flow) String! {
	name := read_until(flow, " \t\n,[]{}")
	if name == "" { return error(flow_invalid(flow, "empty anchor name")) }

	return ok(name)
}

// A verbatim tag `!<uri>`, with the cursor on its `<`.
fn verbatim_tag(var flow &Flow) String! {
	flow.pos += 1

	uri := read_until(flow, "> \t\n")
	if cur(flow) != 62 {
		return error(flow_invalid(flow, "unterminated verbatim tag"))
	}

	flow.pos += 1
	if uri == "" { return error(flow_invalid(flow, "empty verbatim tag")) }

	return ok(uri)
}

// The tag `name` after its first `!`, expanded through the declared handles.
fn tag_name(flow &Flow, handles &Map[String, String], name &String) String! {
	// `!!name` and `!handle!name` expand through the declared prefixes.
	if name.starts_with("!") {
		prefix := handles.get("!!").clone() or "tag:yaml.org,2002:"
		return ok(f"{prefix}{name.slice(1, name.length())}")
	}

	bang := name.index_of("!")

	if bang != null {
		prefix := handles.get(f"!{name.slice(0, bang + 1)}")
		if prefix == null { return error(flow_invalid(flow, "undeclared tag handle")) }

		return ok(f"{prefix}{name.slice(bang + 1, name.length())}")
	}

	if name != "" {
		prefix := handles.get("!")
		if prefix != null { return ok(f"{prefix}{name}") }
	}

	return ok(f"!{name}")
}

// The resolved tag at the cursor, which sits on `!`: a verbatim `!<uri>`, `!!name` (the
// core schema unless a `%TAG` directive redeclares `!!`), `!handle!name` for a declared
// handle, `!` alone (the non-specific tag), or a local `!name`.
export fn tag_token(var flow &Flow, handles &Map[String, String]) String! {
	flow.pos += 1
	if cur(flow) == 60 { return verbatim_tag(flow) }

	name := read_until(flow, " \t\n,[]{}")
	return tag_name(flow, handles, name)
}

// A plain scalar cannot start with one of `]`, `}`, `,`, `%`, `@` or a backtick, nor
// with `-` or `?` followed by a space, tab or the end.
export fn plain_may_start(text &String) Bool {
	first := text.scalar_at(0, default: 0)
	if first == 0 { return true }
	if [93, 125, 44, 37, 64, 96].contains(first) { return false }

	if first == 45 or first == 63 {
		second := text.scalar_at(1, default: 0)
		return not (second == 0 or second == 32 or second == 9)
	}

	return true
}

// A mapping key may be a lone `-` or `?`: the colon that follows makes it a key, so no
// space follows the indicator (`-: 1`).
export fn plain_key_may_start(text &String) Bool {
	return text == "-" or text == "?" or plain_may_start(text)
}

// Whether the cursor sits on a flow `?` that opens an explicit key.
export fn explicit_start(flow &Flow) Bool {
	return (
		cur(flow) == 63
		and separates_colon(flow.text.scalar_at(flow.pos + 1, default: 0), true)
	)
}

// Advances over a plain scalar to its end, `stop` or a delimiter or mapping colon.
fn plain_end(var flow &Flow, stop UInt, key, pair Bool) Void! {
	delimited := flow.delimited or key

	while flow.pos < stop {
		code := cur(flow)
		if code == 0 or (delimited and flow_indicator(code)) { break }

		next := flow.text.scalar_at(flow.pos + 1, default: 0)

		if code == 58 and separates_colon(next, delimited) {
			if key or pair { break }
			return error(flow_invalid(flow, "unexpected mapping colon"))
		}

		flow.pos += utf8_width(code)
	}
}

// Checks the text of a plain leaf that began at byte offset `start`.
fn check_plain_leaf(flow &Flow, text &String, start UInt, key Bool) Void! {
	if text == "?" or text.starts_with("? ") or text.starts_with("?\t") {
		return error(yaml_unsupported(
			line: flow_position(flow, start).line,
			reason: "explicit mapping keys are unsupported"
		))
	}
	if not (plain_may_start(text) or key and text == "-") {
		return error(flow_invalid(
			flow, "a plain scalar cannot start with an indicator character"
		))
	}
}

// The text of the plain leaf at the cursor, with continuation lines folded inside a
// delimited collection. In a key or one-entry pair a colon ends it.
export fn plain_leaf(var flow &Flow, key, pair Bool) String! {
	start := flow.pos
	while (flow.next_stop < flow.stops.length() and flow.stops[flow.next_stop] <= start) {
		flow.next_stop += 1
	}

	stop := flow.stops.get_or(flow.next_stop, flow.text.length())
	plain_end(flow, stop, key, pair)?

	text := blank_trim_view(flow.text.view(start, flow.pos)).clone()
	check_plain_leaf(flow, text, start, key)?
	if flow.delimited { return ok(fold_plain(text)) }

	return ok(text)
}

export fn scalar_value(kind ScalarKind, text String) YamlValue {
	return match kind {
		Null => YamlValue.Null
		True => YamlValue.BoolValue(true)
		False => YamlValue.BoolValue(false)
		Number => YamlValue.NumberValue(text)
		Text => YamlValue.StringValue(text)
	}
}

export fn key_text(value &YamlValue) String? {
	return match value {
		StringValue(text) => text.clone()
		NumberValue(text) => text.clone()
		BoolValue(flag) => flag.to_string()
		Null => "null"
		_ => null
	}
}

fn tree_size(value &YamlValue) UInt {
	var total UInt = 1

	match value {
		ArrayValue(values) => {
			for item in values { total += tree_size(item) }
		}
		ObjectValue(values) => {
			for entry in values { total += tree_size(entry.value) }
		}
		_ => void
	}

	return total
}

// The document being parsed: the line context and the anchors defined so far.
export type Parser {
	ctx Context
	anchors Map[String, YamlValue] = Map[String, YamlValue]()
}

// Records an anchor and the size of its value so aliases can be charged before they are
// copied.
export fn define_anchor(var p &Parser, name &String, value &YamlValue) Void {
	p.anchors.add(name.clone(), value.clone())
	p.ctx.sizes.add(name.clone(), tree_size(value))
}

// Adds the entries a `<<` merge of `value` brings in to `target`, unless it has them.
export fn merge_into(
	line UInt, column Int, var target &Map[String, YamlValue], value &YamlValue
) Void! {
	values := match value {
		ObjectValue(entries) => {
			for entry in entries {
				if not target.contains(entry.key) {
					target.add(entry.key.clone(), entry.value.clone())
				}
			}
			return ok()
		}
		ArrayValue(values) => values
		_ => return error(
			yaml_invalid(
				line: line, column: column, reason: "merge requires mappings"
			)
		)
	}

	for item in values {
		match item {
			ObjectValue(_) => merge_into(line, column, target, item)?
			_ => return error(yaml_invalid(
				line: line, column: column, reason: "merge requires mappings"
			))
		}
	}
}
