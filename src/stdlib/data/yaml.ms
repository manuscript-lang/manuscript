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

	within from "@std/internal/runtime/errors.ms",
	ascii_alnum, ascii_digit, ascii_letter from "@std/internal/text/ascii.ms",
	Context, count, exceeded, invalid from "@std/internal/yaml/base.ms",
	block from "@std/internal/yaml/flow.ms",
	close_document, has_body, next_starts, open_document,
	open_text from "@std/internal/yaml/heads.ms",
	Parser from "@std/internal/yaml/scalar.ms",
	indentation from "@std/internal/yaml/scan.ms",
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
	max_bytes UInt?
	// Maximum value depth, including scalar leaves, with the root at one.
	max_depth UInt? = 10000
	// Maximum containers and leaves, excluding keys; aliases count at each checked
	// occurrence.
	max_values UInt? = 1000000
}

fn validate(var context &Context, value &YamlValue, depth UInt) Void! {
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

// Checks a parsed document against the depth and value limits.
fn check_limits(var p &Parser, options &YamlOptions, result &YamlValue) Void! {
	if options.max_depth == null and options.max_values == null { return ok() }

	// Without aliases, parsing already counted every container and leaf at its depth.
	if p.ctx.values > 0 and p.anchors.is_empty() { return ok() }

	p.ctx.values = 0
	return validate(p.ctx, result, 1)
}

// Reads one document, from its directives and `---` marker to its body and optional
// `...` marker; null when the stream held no document there. Anchors, tag handles and
// the value budget belong to a single document.
fn document(var p &Parser, options &YamlOptions) YamlValue?! {
	p.anchors = Map[String, YamlValue]()

	marked := open_document(p.ctx)?
	body := has_body(p.ctx)
	var result = YamlValue.Null

	if body {
		first := indentation(p.ctx, p.ctx.lines[p.ctx.index])?
		result = block(p, first, 1, scalar_base: -1)?
	}

	present := close_document(p.ctx, marked, body)
	check_limits(p, options, result)?
	if not present { return ok(null) }

	return ok(result)
}

fn open_stream(text &String, options &YamlOptions) Context! {
	if not within(text.length(), options.max_bytes) { return error(exceeded()) }
	return open_text(text, options.max_depth, options.max_values)
}

// Parses a single YAML document. A stream of several documents is an error; use
// `parse_all` for it. Invalid input returns `EBADMSG` and unsupported YAML syntax returns
// `ENOTSUP`; both errors include the source location.
export fn parse(text &String, options &YamlOptions = YamlOptions()) YamlValue! {
	var p = Parser(ctx: open_stream(text, options)?)
	result := document(p, options)? or YamlValue.Null
	if p.ctx.index != p.ctx.lines.length() {
		return error(invalid(p.ctx, "unexpected indentation or additional document"))
	}

	return ok(result)
}

// Parses a stream of YAML documents separated by `---` or ended by `...`, returning one
// value per document in order. A document with no content is null; input with no
// document at all is an empty list. Anchors, tag handles and limits apply to each
// document on its own.
export fn parse_all(
	text &String, options &YamlOptions = YamlOptions()
) List[YamlValue]! {
	var p = Parser(ctx: open_stream(text, options)?)
	var documents List[YamlValue] = []

	while p.ctx.index < p.ctx.lines.length() {
		value := document(p, options)?
		if value != null { documents.append(value) }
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

RESERVED_WORDS List[String] := [
	"null", "true", "false", "yes", "no", "on", "off", "y", "n"
]

// Whether `key` can be written without quotes: it reads back as the same string.
fn is_plain_key(key &String) Bool {
	first := key.scalar_at(0, default: 0)
	if not (ascii_letter(first) or first == 95) { return false }
	if not key.scalar_values().all(c => ascii_alnum(c) or c == 95 or c == 45) {
		return false
	}

	return key.length() > 5 or not RESERVED_WORDS.contains(key.lower())
}

// Whether `text` is a plain decimal integer, which resolves to itself with no parse. A
// lone sign is not.
fn plain_integer(text &String) Bool {
	start UInt := if text.starts_with("-") or text.starts_with("+") { 1 } else { 0 }
	return (
		start < text.length()
		and text.view(start, text.length()).scalar_values().all(c => ascii_digit(c))
	)
}

// A number keeps its original token, so it must resolve back to a number.
fn valid_number(text &String) Bool {
	// Plain decimal integers resolve to themselves; anything else goes through the
	// parser.
	if plain_integer(text) { return true }
	if parsed := parse(text) { return parsed == YamlValue.NumberValue(text.clone()) }

	return false
}

fn emit_scalar(var out &String, value &YamlValue) Void! {
	match value {
		Null => out += "null"
		BoolValue(flag) => out += flag.to_string()
		StringValue(text) => out += quote_text(text, escape_c1: true)
		NumberValue(text) => {
			if not valid_number(text) {
				return error(Error("invalid YAML input", kind: "EINVAL"))
			}

			out += text
		}
		ArrayValue(_) => out += "[]"
		ObjectValue(_) => out += "{}"
	}
}

fn is_block(value &YamlValue) Bool {
	return match value {
		ArrayValue(values) => not values.is_empty()
		ObjectValue(values) => not values.is_empty()
		_ => false
	}
}

fn emit_entry(
	var out &String, marker &String, value &YamlValue, child_indent &String
) Void! {
	if is_block(value) {
		out += f"{marker}\n"
		return emit_block(out, value, child_indent)
	}

	out += f"{marker} "
	emit_scalar(out, value)?
	out += "\n"
}

// Writes the entries of a nonempty sequence, one `-` line each.
fn emit_array(var out &String, values &List[YamlValue], indent &String) Void! {
	child_indent := indent + "  "

	for item in values {
		out += indent
		emit_entry(out, "-", item, child_indent)?
	}
}

// Writes the entries of a nonempty mapping, one `key:` line each.
fn emit_object(var out &String, values &Map[String, YamlValue], indent &String) Void! {
	child_indent := indent + "  "

	for entry in values {
		out += indent
		out += if is_plain_key(entry.key) {
			entry.key.clone()
		} else {
			quote_text(entry.key, escape_c1: true)
		}
		emit_entry(out, ":", entry.value, child_indent)?
	}
}

fn emit_block(var out &String, value &YamlValue, indent &String) Void! {
	return match value {
		ArrayValue(values) => emit_array(out, values, indent)
		ObjectValue(values) => emit_object(out, values, indent)
		_ => ok()
	}
}

// Writes a YAML value in block style with double-quoted strings. Output longer than
// `max_bytes` returns `EOVERFLOW`.
export fn stringify(value &YamlValue, max_bytes UInt?) String! {
	var out = ""

	if is_block(value) {
		emit_block(out, value, "")?
	} else {
		emit_scalar(out, value)?
		out += "\n"
	}

	if not within(out.length(), max_bytes) { return error(exceeded()) }

	return ok(out)
}
