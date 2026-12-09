// Configuration-oriented YAML 1.2 parser and writer implemented in Manuscript. Use
// `parse` for one document and `parse_all` for a stream.
//
// Mapping keys are strings. A scalar key (a number, boolean or null spelling, a quoted
// string, an empty key, or an alias to a scalar) becomes the text of that scalar, so
// `1` and `"1"` in one mapping are a duplicate key, which is an error. A sequence or
// mapping used as a key is rejected with an error that names its position.
//
// Tags other than `!` and `!!str` are read and ignored. Those two make a scalar a
// string, whatever its spelling.
import (
	quote_text from "@std/data/quote.ms",

	Context, count, invalid, within, yaml_invalid from "@std/internal/yaml_base.ms",
	block from "@std/internal/yaml_blocks.ms",
	Parser from "@std/internal/yaml_build.ms",
	check_limits,
	close_document,
	has_body,
	next_starts,
	open_document,
	open_text from "@std/internal/yaml_heads.ms",
	ScalarKind from "@std/internal/yaml_scalar.ms",
	indentation from "@std/internal/yaml_scan.ms",
)

// A YAML value represented as null, boolean, number text, string, array, or object.
export enum YamlValue {
	// YAML null, including an empty document or a plain null spelling.
	Null
	// A core-schema true or false value; yes and no remain strings.
	BoolValue(
		// The decoded boolean selected from YAML core-schema spellings.
		value Bool
	)
	// Numeric token text retained exactly instead of being coerced into Float.
	NumberValue(
		// Original numeric spelling, including supported base prefixes and nonfinite
		// spellings.
		text String
	)
	// Text decoded from a quoted, plain or block scalar.
	StringValue(
		// Resulting Unicode text after escape decoding, folding and chomping.
		value String
	)
	// An ordered YAML sequence with ordinary mutable list storage.
	ArrayValue(
		// Sequence entries in document order, retaining nested references.
		values List[YamlValue]
	)
	// A textual-key mapping, with insertion order and duplicate-key checks.
	ObjectValue(
		// Decoded string keys and their values; aliases may share nested payloads.
		values Map[String, YamlValue]
	)
}

// Limits for `parse` and `parse_all` on input bytes, nesting depth and parsed values.
// A limit set to null adds no limit. The defaults, depth 10,000 and 1,000,000 values,
// guard against deep nesting and alias expansion. A negative limit returns `EINVAL`,
// and a document that exceeds one returns `EOVERFLOW`.
export type YamlOptions {
	// Maximum UTF-8 input bytes before line-ending normalization; null adds no budget.
	max_bytes Int? = null
	// Maximum value depth, including scalar leaves, with the root at one.
	max_depth Int? = 10000
	// Maximum containers and leaves, excluding keys; aliases count at each checked
	// occurrence.
	max_values Int? = 1000000
}

// Builds `YamlValue`s for the generic parser.
type Maker { }

fn Maker.null_value() YamlValue {
	return YamlValue.Null
}

fn Maker.scalar(kind ScalarKind, move text String) YamlValue {
	match kind {
		Null => return YamlValue.Null
		True => return YamlValue.BoolValue(true)
		False => return YamlValue.BoolValue(false)
		Number => return YamlValue.NumberValue(text)
		Text => return YamlValue.StringValue(text)
	}
}

fn Maker.text(move text String) YamlValue {
	return YamlValue.StringValue(text)
}

fn Maker.array(move items List[YamlValue]) YamlValue {
	return YamlValue.ArrayValue(items)
}

fn Maker.object(move entries Map[String, YamlValue]) YamlValue {
	return YamlValue.ObjectValue(entries)
}

// The mapping key a scalar node stands for: its text. A collection cannot be a key.
fn Maker.key_text(value YamlValue) String? {
	match value {
		StringValue(text) => return text.clone()
		NumberValue(text) => return text.clone()
		BoolValue(flag) => {
			if flag { return "true" }
			return "false"
		}
		Null => return "null"
		_ => return null
	}
}

fn Maker.merge_source(line, column Int, value YamlValue) Map[String, YamlValue]! {
	var target = Map[String, YamlValue]()
	merge(line: line, column: column, target: target, value: value)?
	return ok(target)
}

fn Maker.size(value YamlValue) Int {
	return tree_size(value)
}

fn Maker.is_null(value YamlValue) Bool {
	return value == YamlValue.Null
}

// Number of containers and leaves in a value, excluding keys.
fn tree_size(value YamlValue) Int {
	var total = 1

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

fn merge(line, column Int, var target Map[String, YamlValue], value YamlValue) Void! {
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
			ObjectValue(_) => merge(
				line: line, column: column, target: target, value: item
			)?
			_ => return error(yaml_invalid(
				line: line, column: column, reason: "merge requires mappings"
			))
		}
	}
}

fn validate(var context Context, value YamlValue, depth Int) Void! {
	count(context, depth)?

	match value {
		ArrayValue(values) => {
			for item in values { validate(context, item, (depth + 1))? }
		}
		ObjectValue(values) => {
			for entry in values { validate(context, entry.value, (depth + 1))? }
		}
		_ => void
	}
}

// Reads one document, from its directives and `---` marker to its body and optional
// `...` marker. Anchors, tag handles and the value budget belong to a single document.
fn document(var p Parser[YamlValue, Maker], options YamlOptions) YamlValue! {
	p.anchors = Map[String, YamlValue]()

	marked := open_document(p.ctx)?
	body := has_body(p.ctx)
	var result = YamlValue.Null

	if body {
		first := indentation(p.ctx, p.ctx.lines[p.ctx.index])?
		result = block(p, first, 1, scalar_base: -1)?
	}

	close_document(p.ctx, marked, body)
	if options.max_depth == null and options.max_values == null { return ok(result) }

	// Without aliases, parsing already counted every container and leaf at its depth.
	if p.ctx.values > 0 and p.anchors.is_empty() { return ok(result) }

	p.ctx.values = 0
	validate(p.ctx, result, 1)?
	return ok(result)
}

fn open_stream(text String, options YamlOptions) Context! {
	check_limits(options.max_bytes, options.max_depth, options.max_values)?
	if not within(text.length(), options.max_bytes) {
		return error(Error("YAML limit exceeded", kind: "EOVERFLOW"))
	}

	return open_text(text, options.max_depth, options.max_values)
}

// Parses a single YAML document. A stream of several documents is an error; use
// `parse_all` for it. Invalid input returns `EBADMSG` and unsupported YAML syntax returns
// `ENOTSUP`; both errors include the source location.
export fn parse(text String, options YamlOptions = YamlOptions()) YamlValue! {
	var p = Parser[YamlValue, Maker](ctx: open_stream(text, options)?, build: Maker())
	result := document(p, options)?
	if p.ctx.index != p.ctx.lines.length() {
		return error(invalid(p.ctx, "unexpected indentation or additional document"))
	}

	return ok(result)
}

// Parses a stream of YAML documents separated by `---` or ended by `...`, returning one
// value per document in order. A document with no content is null; input with no
// document at all is an empty list. Anchors, tag handles and limits apply to each
// document on its own.
export fn parse_all(text String, options YamlOptions = YamlOptions()) List[YamlValue]! {
	var p = Parser[YamlValue, Maker](ctx: open_stream(text, options)?, build: Maker())
	var documents List[YamlValue] = []

	while p.ctx.index < p.ctx.lines.length() {
		value := document(p, options)?
		if not p.ctx.absent_document { documents.append(value) }
		if p.ctx.index >= p.ctx.lines.length() { break }
		if not next_starts(p.ctx) {
			return error(
				invalid(
					p.ctx, "unexpected indentation or additional document"
				)
			)
		}
	}

	return ok(documents)
}

fn is_word(code Int) Bool {
	return (code >= 97 and code <= 122) or (code >= 65 and code <= 90) or code == 95
}

fn is_digit(code Int) Bool {
	return code >= 48 and code <= 57
}

// Whether every scalar of `key` is a letter, digit, `_` or `-`, and the first is a
// letter or `_`.
fn bare_chars(key String) Bool {
	var at = 0

	while at < key.length() {
		code := key.scalar_at(at, default: 0)
		if not (is_word(code) or is_digit(code) or code == 45) { return false }
		if at == 0 and (is_digit(code) or code == 45) { return false }

		at += 1
	}

	return true
}

// Whether a lowercase word reads back as null or a boolean in some YAML schema.
fn reserved_word(lower String) Bool {
	return (
		lower == "null" or lower == "true" or lower == "false" or lower == "yes"
		or lower == "no" or lower == "on" or lower == "off" or lower == "y"
		or lower == "n"
	)
}

// Whether `key` can be written without quotes: it reads back as the same string.
export fn is_plain_key(key String) Bool {
	if key.is_empty() or not bare_chars(key) { return false }
	return key.length() > 5 or not reserved_word(key.lower())
}

// Whether `text` is a plain decimal integer, which resolves to itself with no parse. A
// lone sign is not.
export fn plain_integer(text String) Bool {
	count := text.length()
	if text.is_empty() { return false }

	var at = 0

	while at < count {
		code := text.scalar_at(at, default: 0)
		if not (is_digit(code) or (at == 0 and (code == 45 or code == 43))) {
			return false
		}

		at += 1
	}

	return count > 1 or text.scalar_at(0, default: 0) >= 48
}

fn emit_key(var out String, key String) Void {
	if is_plain_key(key) {
		out += key
		return
	}

	out += quote_text(key, escape_c1: true)
}

// A number keeps its original token, so it must resolve back to a number.
fn valid_number(text String) Bool {
	// Plain decimal integers resolve to themselves; anything else goes through the
	// parser.
	if plain_integer(text) { return true }
	if parsed := parse(text) { return parsed == YamlValue.NumberValue(text.clone()) }

	return false
}

// "[]" or "{}" for an empty collection, and no text for anything else.
fn empty_collection(value YamlValue) String {
	match value {
		ArrayValue(values) => return if values.is_empty() { "[]" } else { "" }
		ObjectValue(values) => return if values.is_empty() { "{}" } else { "" }
		_ => return ""
	}
}

fn emit_scalar(var out String, value YamlValue) Result[Void, Error] {
	match value {
		Null => out += "null"
		BoolValue(flag) => out += if flag { "true" } else { "false" }
		StringValue(text) => out += quote_text(text, escape_c1: true)
		NumberValue(text) => {
			if not valid_number(text) {
				return error(Error("invalid YAML input", kind: "EINVAL"))
			}

			out += text
		}
		_ => out += empty_collection(value)
	}
}

fn is_block(value YamlValue) Bool {
	match value {
		ArrayValue(values) => return not values.is_empty()
		ObjectValue(values) => return not values.is_empty()
		_ => return false
	}
}

// Writes the entries of a nonempty sequence, one `-` line each.
fn emit_array(var out String, value YamlValue, indent String) Result[Void, Error] {
	child_indent := indent + "  "

	match value {
		ArrayValue(values) => {
			for item in values {
				out += indent

				if is_block(item) {
					out += "-\n"
					emit_block(out, item, child_indent)?
				} else {
					out += "- "
					emit_scalar(out, item)?
					out += "\n"
				}
			}
		}
		_ => void
	}
}

// Writes the entries of a nonempty mapping, one `key:` line each.
fn emit_object(var out String, value YamlValue, indent String) Result[Void, Error] {
	child_indent := indent + "  "

	match value {
		ObjectValue(values) => {
			for entry in values {
				out += indent
				emit_key(out, entry.key)

				if is_block(entry.value) {
					out += ":\n"
					emit_block(out, entry.value, child_indent)?
				} else {
					out += ": "
					emit_scalar(out, entry.value)?
					out += "\n"
				}
			}
		}
		_ => void
	}
}

fn emit_block(var out String, value YamlValue, indent String) Result[Void, Error] {
	match value {
		ArrayValue(_) => return emit_array(out, value, indent)
		ObjectValue(_) => return emit_object(out, value, indent)
		_ => return ok()
	}
}

// Writes a YAML value in block style with double-quoted strings. Output longer than
// `max_bytes` returns `EOVERFLOW`, and a negative `max_bytes` returns `EINVAL`.
export fn stringify(value YamlValue, max_bytes Int? = null) String! {
	limit := max_bytes
	if limit != null {
		if limit < 0 { return error(Error("invalid YAML input", kind: "EINVAL")) }
	}

	var out = ""

	if is_block(value) {
		emit_block(out, value, "")?
	} else {
		emit_scalar(out, value)?
		out += "\n"
	}

	text := out
	if not within(text.length(), max_bytes) {
		return error(Error("YAML limit exceeded", kind: "EOVERFLOW"))
	}

	return ok(text)
}
