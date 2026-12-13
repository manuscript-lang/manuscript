import (
	parse_int from "@std/math/math.ms",
	from_scalars from "@std/string.ms",

	ascii_digit from "@std/internal/text/ascii.ms",
	utf8_width from "@std/internal/text/utf8.ms",
	Context, Flow, advance, blank_trim_view, cur, flow_indicator, flow_invalid,
	flow_position, peek, separates_colon,
	yaml_unsupported from "@std/internal/yaml/base.ms",
)

// Scalar syntax for the YAML parser: quoted strings, plain scalar classification, tags
// and anchor names. Everything here works on text and returns text or a classification.

// How a plain scalar resolves under the core schema.
export enum ScalarKind {
	Null
	True
	False
	Number
	Text
}

// Escape letters after a backslash and the text each stands for, in the same order.
escape_letters := "0abt\tnvfreN_LP"
escape_texts := [
	"\u{0}", "\u{7}", "\u{8}", "\t", "\t", "\n", "\u{b}", "\u{c}", "\r", "\u{1b}",
	"\u{85}", "\u{a0}", "\u{2028}", "\u{2029}"
]

// Reads the empty lines after a line break inside a quoted scalar, whose first break
// has been consumed. With no empty lines the break folds to one space; with empty lines
// each becomes a newline and the first break adds nothing. An escaped break adds
// nothing even when no empty lines follow it.
fn folded_break(var flow &Flow, escaped Bool) String {
	var result = ""

	while true {
		while peek(flow) == " " or peek(flow) == "\t" { advance(flow) }
		if peek(flow) != "\n" { break }

		advance(flow)
		result = result.concat("\n")
	}

	if result == "" and not escaped { return " " }

	return result
}

// The text of a `\x`, `\u` or `\U` escape, whose letter has been consumed.
fn hex_escape(var flow &Flow, letter &String) String! {
	var digits = if letter == "u" { 4 } else if letter == "U" { 8 } else { 2 }
	var hex = ""

	while digits > 0 {
		digit := advance(flow)
		if digit == "" or not "0123456789abcdefABCDEF".contains(digit) {
			return error(flow_invalid(flow, "invalid Unicode escape"))
		}

		hex = hex.concat(digit)
		digits -= 1
	}

	parsed := parse_int(hex, 16)
	if parsed.is_error() { return error(flow_invalid(flow, "invalid Unicode escape")) }
	if text := from_scalars([parsed.get()]) { return ok(text) }

	return error(flow_invalid(flow, "invalid Unicode scalar"))
}

// Appends the text of the escape `letter`, which follows a backslash.
fn escape_into(var flow &Flow, var result &String, letter &String) Void! {
	if letter == "" { return error(flow_invalid(flow, "invalid string escape")) }

	at := escape_letters.index_of(letter)

	if at != null {
		result += escape_texts[at]
		return ok()
	}

	if " \"/\\".contains(letter) {
		result += letter
		return ok()
	}

	if letter == "x" or letter == "u" or letter == "U" {
		result += hex_escape(flow, letter)?
		return ok()
	}

	return error(flow_invalid(flow, "invalid string escape"))
}

// Reads the escape after a backslash into `result`.
fn quoted_escape(var flow &Flow, var result &String) Void! {
	letter := advance(flow)

	if letter == "\n" {
		result += folded_break(flow, escaped: true)
		return ok()
	}

	return escape_into(flow, result, letter)
}

// Handles a quote character inside a quoted scalar and reports whether it closes the
// scalar: a doubled single quote is one literal quote.
fn close_quote(var flow &Flow, quote &String, var result, whitespace &String) Bool {
	result += whitespace
	whitespace = ""

	if quote == "'" and peek(flow) == "'" {
		advance(flow)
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

// The byte offset of the scalar at position `index` of `text`; the length when the
// position is past the end. The parser counts source columns in scalars and slices text
// by bytes.
export fn byte_at_scalar(text &String, index UInt) UInt {
	var at UInt = 0
	var seen UInt = 0

	for c in text.chars() {
		if seen == index { break }

		at += c.length()
		seen += 1
	}

	return at
}

fn digit_text(text &String) Bool {
	if text == "" { return false }

	for code in text.scalar_values() {
		if code < 48 or code > 57 { return false }
	}
	return true
}

fn spelled(text, lower, title, upper &String) Bool {
	return text == lower or text == title or text == upper
}

// `text` without one leading sign, borrowed from `text`.
fn signed_rest(hold text &String) &String {
	if text.starts_with("+") or text.starts_with("-") {
		return text.view(1, text.length())
	}
	return text.view(0, text.length())
}

// An optionally signed run of digits.
fn signed_digits(text &String) Bool {
	return digit_text(signed_rest(text))
}

// Whether a first scalar can begin a number.
fn number_start(first Int) Bool {
	return first == 43 or first == 45 or first == 46 or ascii_digit(first)
}

// The `.inf` spellings, which take a sign, and the `.nan` spellings, which do not.
fn nonfinite(text, clean &String) Bool {
	return (
		spelled(clean, ".inf", ".Inf", ".INF") or spelled(text, ".nan", ".NaN", ".NAN")
	)
}

// An unsigned `0x` or `0o` integer.
fn based_number(clean, text &String) Bool {
	if clean != text { return false }

	alphabet := if clean.starts_with(
		"0x"
	) { "0123456789abcdefABCDEF" } else { "01234567" }
	digits := clean.slice(2, clean.length())
	if digits == "" { return false }

	for c in digits.split("") {
		if not alphabet.contains(c) { return false }
	}
	return true
}

// Digits with an optional fraction, as in `12`, `1.5`, `.5` or `1.`.
fn mantissa_number(text &String) Bool {
	parts := text.split(".")
	if parts.length() > 2 { return false }
	if parts.length() == 1 { return digit_text(parts[0]) }

	whole := parts[0]
	fraction := parts[1]
	if whole == "" and fraction == "" { return false }

	return (
		(whole == "" or digit_text(whole)) and (fraction == "" or digit_text(fraction))
	)
}

// A decimal mantissa with an optional exponent.
fn decimal_number(clean &String) Bool {
	exponent := clean.lower().split("e")
	if exponent.length() > 2 { return false }
	if exponent.length() == 2 and not signed_digits(exponent[1]) { return false }

	return mantissa_number(exponent[0])
}

fn numeric(text &String) Bool {
	if not number_start(text.scalar_at(0, default: 0)) { return false }

	clean := signed_rest(text)
	if nonfinite(text, clean) { return true }
	if clean.starts_with("0x") or clean.starts_with("0o") {
		return based_number(clean, text)
	}

	return decimal_number(clean)
}

// Whether a scalar can begin a null, boolean or tilde spelling.
fn keyword_start(first Int) Bool {
	return (
		first == 126 or first == 110 or first == 78 or first == 116 or first == 84
		or first == 102 or first == 70
	)
}

// The null or boolean `text` spells, or a text kind when it spells neither.
fn keyword_kind(text &String) ScalarKind {
	if text == "~" or spelled(text, "null", "Null", "NULL") { return ScalarKind.Null }
	if spelled(text, "true", "True", "TRUE") { return ScalarKind.True }
	if spelled(text, "false", "False", "FALSE") { return ScalarKind.False }

	return ScalarKind.Text
}

// How the plain scalar `text` resolves: null, a boolean, a number or a string.
export fn plain_kind(text &String) ScalarKind {
	if text == "" { return ScalarKind.Null }

	if keyword_start(text.scalar_at(0, default: 0)) {
		kind := keyword_kind(text)
		if kind != ScalarKind.Text { return kind }
	}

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

		if first {
			result += trimmed
		} else if blanks == 0 {
			result += " "
			result += trimmed
		} else {
			result += "\n".repeat(blanks)
			result += trimmed
		}

		blanks = 0
		first = false
	}

	return result
}

// The name of an anchor or alias after its `&` or `*`.
export fn anchor_name(var flow &Flow) String! {
	var name = ""
	while peek(flow) != "" and not " \t\n,[]{}".contains(peek(flow)) {
		name = name.concat(advance(flow))
	}
	if name == "" { return error(flow_invalid(flow, "empty anchor name")) }

	return ok(name)
}

// A verbatim tag `!<uri>`, with the cursor on its `<`.
fn verbatim_tag(var flow &Flow) String! {
	advance(flow)

	var uri = ""
	while peek(flow) != "" and peek(flow) != ">" and not " \t\n".contains(peek(flow)) {
		uri = uri.concat(advance(flow))
	}
	if peek(flow) != ">" {
		return error(flow_invalid(flow, "unterminated verbatim tag"))
	}

	advance(flow)
	if uri == "" { return error(flow_invalid(flow, "empty verbatim tag")) }

	return ok(uri)
}

// The tag `name` after its first `!`, expanded through the declared handles.
fn tag_name(flow &Flow, handles &Map[String, String], name &String) String! {
	// `!!name` and `!handle!name` expand through the declared prefixes.
	if name.starts_with("!") {
		var prefix = "tag:yaml.org,2002:"
		declared := handles.get("!!")
		if declared != null { prefix = declared.clone() }
		return ok(f"{prefix}{name.slice(1, name.length())}")
	}

	bang := name.index_of("!")
	if bang != null { return handle_tag(flow, handles, name, bang) }

	if name != "" {
		prefix := handles.get("!")
		if prefix != null { return ok(f"{prefix}{name}") }
	}

	return ok(f"!{name}")
}

// The tag `!handle!rest`, whose handle ends at byte offset `bang` of `name`.
fn handle_tag(
	flow &Flow, handles &Map[String, String], name &String, bang UInt
) String! {
	prefix := handles.get(f"!{name.slice(0, bang + 1)}")
	if prefix != null { return ok(f"{prefix}{name.slice(bang + 1, name.length())}") }

	return error(flow_invalid(flow, "undeclared tag handle"))
}

// The resolved tag at the cursor, which sits on `!`: a verbatim `!<uri>`, `!!name` (the
// core schema unless a `%TAG` directive redeclares `!!`), `!handle!name` for a declared
// handle, `!` alone (the non-specific tag), or a local `!name`.
export fn tag_token(var flow &Flow, handles &Map[String, String]) String! {
	advance(flow)
	if peek(flow) == "<" { return verbatim_tag(flow) }

	var name = ""
	while peek(flow) != "" and not " \t\n,[]{}".contains(peek(flow)) {
		name = name.concat(advance(flow))
	}
	return tag_name(flow, handles, name)
}

// A plain scalar cannot start with one of `]`, `}`, `,`, `%`, `@` or a backtick, nor
// with `-` or `?` followed by a space, tab or the end.
export fn plain_may_start(text &String) Bool {
	first := text.scalar_at(0, default: 0)
	if first == 0 { return true }
	if reserved_start(first) { return false }

	if first == 45 or first == 63 {
		second := text.scalar_at(1, default: 0)
		return not (second == 0 or second == 32 or second == 9)
	}

	return true
}

fn reserved_start(first Int) Bool {
	return (
		first == 93 or first == 125 or first == 44 or first == 37 or first == 64
		or first == 96
	)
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

export interface Build[V] {
	fn null_value() V
	// The value a plain scalar of this kind and spelling resolves to.
	fn scalar(kind ScalarKind, text String) V
	fn text(text String) V
	fn array(items List[V]) V
	fn object(entries Map[String, V]) V
	// The mapping key a scalar node stands for; null for a collection.
	fn key_text(value &V) String?
	// The entries a `<<` merge of `value` brings in: those of the mapping, or of each
	// mapping in the sequence, the first of a repeated key winning.
	fn merge_source(line UInt, column Int, value &V) Map[String, V]!
	// Number of containers and leaves in a value, excluding keys.
	fn size(value &V) UInt
	fn is_null(value &V) Bool
}

// The document being parsed: the line context, the value builder and the anchors
// defined so far.
export type Parser[V Clonable, B Build[V]] {
	ctx Context
	build B
	anchors Map[String, V] = Map[String, V]()
}

// Records an anchor and the size of its value so aliases can be charged before they are
// copied.
export fn define_anchor[V Clonable, B Build[V]](
	var p &Parser[V, B], name &String, value &V
) Void {
	p.anchors.add(name.clone(), value.clone())
	p.ctx.sizes.add(name.clone(), p.build.size(value))
}

// Adds the entries a `<<` merge of `value` brings in to `target`, unless it has them.
export fn merge_into[V Clonable, B Build[V]](
	p &Parser[V, B], line UInt, column Int, var target &Map[String, V], value &V
) Void! {
	source := p.build.merge_source(line, column, value)?
	for entry in source {
		if not target.contains(entry.key) {
			target.add(entry.key.clone(), entry.value.clone())
		}
	}
}
