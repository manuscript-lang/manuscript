// Automatic fix-it attachment for single-name `; did you mean '...'?` suggestions
// (port of src/compiler/check/message_fixes.c).
import (
	ProjectGraph from "@syntax/graph.ms",
	Diagnostic,
	FIX_CALL,
	FIX_FLOAT_OPERAND,
	FIX_FLOAT_VALUE,
	FIX_TEXT,
	Span from "@syntax/span.ms",
)

fn is_word_byte(b UInt8) Bool {
	return (
		(b >= 97 and b <= 122) or (b >= 65 and b <= 90) or (b >= 48 and b <= 57)
		or b == 95
	)
}

// Extracts the single identifier named by a trailing `; did you mean 'name'?` hint.
// Returns empty string when there is no suggestion or multiple suggestions.
export fn single_suggestion(message &String) String {
	mark := "; did you mean '"
	at := message.index_of(mark)
	if at == null { return "" }

	name_start := at + mark.length()
	if name_start >= message.length() { return "" }

	rest := message.slice(name_start, message.length())
	close_q := rest.index_of("'")
	if close_q == null or close_q == 0 { return "" }
	if close_q + 2 != rest.length() { return "" }
	if not rest.ends_with("'?") { return "" }

	return rest.slice(0, close_q)
}

fn all_digits(text &String) Bool {
	if text.is_empty() { return false }

	bytes := text.view_bytes()
	for i in 0..bytes.length().to_int_wrapping() {
		if (
			bytes.get(i.to_uint64_wrapping()) < 48
			or bytes.get(i.to_uint64_wrapping()) > 57
		) {
			return false
		}
	}
	return true
}

fn is_plain_text(text &String) Bool {
	bytes := text.view_bytes()

	for i in 0..bytes.length().to_int_wrapping() {
		b := bytes.get(i.to_uint64_wrapping())
		if b == 34 or b == 123 or b == 125 or b == 10 { return false }
	}

	return true
}

// The replacement a rewrite rule gives the source text of a diagnostic's span, or null
// when the rule does not apply to that text.
fn rewrite_text(diag &Diagnostic, text &String) String? {
	method := if diag.fix_atomic { text.clone() } else { f"({text})" }
	digits := diag.fix_literal and all_digits(text)
	if diag.fix_kind == FIX_CALL { return f"{text}()" }

	if diag.fix_kind == FIX_FLOAT_OPERAND {
		if diag.fix_literal { return if digits { f"{text}.0" } else { null } }
		return f"{method}.to_float()"
	}

	if diag.fix_kind == FIX_FLOAT_VALUE {
		return if digits { f"{text}.0" } else { f"{method}.to_float()" }
	}
	if diag.fix_kind != FIX_TEXT { return null }
	if digits { return f"\"{text}\"" }

	return if is_plain_text(text) { f"f\"\{{text}\}\"" } else { null }
}

// The edit of a diagnostic that rewrites the text it blames by a rule: the source text
// of the span is read from the module.
fn attach_rewrite_fix(diag Diagnostic, graph &ProjectGraph) Diagnostic {
	mid := diag.fix_span.file.to_int()
	if mid < 0 or mid >= graph.modules.length().to_int_wrapping() { return diag }

	raw := graph.modules[mid].source
	lo := diag.fix_span.start.to_int()
	hi := diag.fix_span.end.to_int()
	if lo < 0 or hi > raw.length().to_int_wrapping() or lo >= hi { return diag }

	replacement := rewrite_text(
		diag, raw.slice(lo.to_uint64_wrapping(), hi.to_uint64_wrapping())
	)
	if replacement == null { return diag }

	var out = diag.clone()
	out.has_fix = true
	out.fix_replacement = replacement
	return out
}

fn attach_fix_to_diag(diag Diagnostic, graph &ProjectGraph) Diagnostic {
	if diag.has_fix { return diag }
	if diag.fix_kind != 0 { return attach_rewrite_fix(diag, graph) }
	if diag.phase == "parse" { return diag }

	if diag.message.contains("String does not convert to Error implicitly") {
		mid := diag.span.file.to_int()

		if mid >= 0 and mid < graph.modules.length().to_int_wrapping() {
			raw := graph.modules[mid].source
			lo := diag.span.start.to_int()
			hi := diag.span.end.to_int()

			if lo >= 0 and hi <= raw.length().to_int_wrapping() and lo < hi {
				var out = diag.clone()
				out.has_fix = true
				out.fix_span = out.span.clone()
				out.fix_replacement = f"Error({raw.slice(lo.to_uint64_wrapping(), hi.to_uint64_wrapping())})"
				return out
			}
		}
	}

	if (
		diag
		.message
		.contains(
			"does not convert to String implicitly; interpolate it into text"
		)
	) {
		mid := diag.span.file.to_int()

		if mid >= 0 and mid < graph.modules.length().to_int_wrapping() {
			raw := graph.modules[mid].source
			lo := diag.span.start.to_int()
			hi := diag.span.end.to_int()

			if lo >= 0 and hi <= raw.length().to_int_wrapping() and lo < hi {
				text := raw.slice(lo.to_uint64_wrapping(), hi.to_uint64_wrapping())

				if is_plain_text(text) {
					var out = diag.clone()
					out.has_fix = true
					out.fix_span = out.span.clone()
					out.fix_replacement = f"f\"\{{text}\}\""
					return out
				}
			}
		}
	}

	if (
		diag.message.starts_with("unknown case ")
		or diag.message.starts_with("module does not export ")
		or diag.message.starts_with("unknown standard module ")
	) {
		return diag
	}

	name := single_suggestion(diag.message)
	if name.is_empty() { return diag }

	mid := diag.span.file.to_int()
	if mid < 0 or mid >= graph.modules.length().to_int_wrapping() { return diag }

	raw := graph.modules[mid].source.view_bytes()
	off := diag.span.start.to_int()
	if off < 0 or off >= raw.length().to_int_wrapping() { return diag }

	var word_len = 0
	while (
		off + word_len < raw.length().to_int_wrapping()
		and is_word_byte(raw.get((off + word_len).to_uint64_wrapping()))
	) {
		word_len += 1
	}
	if word_len == 0 { return diag }

	var out = diag.clone()
	out.has_fix = true
	out.fix_span = Span(
		out.span.file, out.span.start, out.span.start + (word_len.to_uint32() or 0)
	)
	out.fix_replacement = name
	return out
}

// Attaches replacement edits for single-suggestion diagnostics where the span starts
// on an identifier word in the module source.
export fn attach_message_fixes(var diags &List[Diagnostic], graph &ProjectGraph) Void {
	var i = 0

	while i < diags.length().to_int_wrapping() {
		diags[i.to_uint64_wrapping()] = attach_fix_to_diag(diags[i].clone(), graph)
		i += 1
	}
}
