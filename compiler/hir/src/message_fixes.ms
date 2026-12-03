// Automatic fix-it attachment for single-name `; did you mean '...'?` suggestions
// (port of src/compiler/check/message_fixes.c).
import (
	ProjectGraph from "@syntax/graph.ms",
	Diagnostic, Span from "@syntax/span.ms",
)

fn is_word_byte(b UInt8) Bool {
	return (
		(b >= 97 and b <= 122)
		or (b >= 65 and b <= 90)
		or (b >= 48 and b <= 57)
		or b == 95
	)
}

// Extracts the single identifier named by a trailing `; did you mean 'name'?` hint.
// Returns empty string when there is no suggestion or multiple suggestions.
export fn single_suggestion(message String) String {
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

fn all_digits(text String) Bool {
	if text.is_empty() { return false }

	bytes := text.view_bytes()
	for i in 0..bytes.length() {
		if bytes.get(i) < 48 or bytes.get(i) > 57 { return false }
	}
	return true
}

// The edit of a diagnostic that appends to the text it blames: the source text of the
// span, wrapped in parentheses when asked, then the suffix. A `.0` suffix only follows
// a literal made of digits.
fn attach_suffix_fix(move diag Diagnostic, graph ProjectGraph) Diagnostic {
	mid := diag.fix_span.file.to_int()
	if mid < 0 or mid >= graph.modules.length() { return diag }

	raw := graph.modules[mid].source
	lo := diag.fix_span.start.to_int()
	hi := diag.fix_span.end.to_int()
	if lo < 0 or hi > raw.length() or lo >= hi { return diag }

	text := raw.slice(lo, hi)
	if diag.fix_suffix == ".0" and not all_digits(text) { return diag }

	shown := if diag.fix_parens { f"({text})" } else { text }
	var out = diag.clone()
	out.has_fix = true
	out.fix_replacement = f"{shown}{diag.fix_suffix}"
	return out
}

fn attach_fix_to_diag(move diag Diagnostic, graph ProjectGraph) Diagnostic {
	if diag.has_fix { return diag }
	if not diag.fix_suffix.is_empty() { return attach_suffix_fix(diag, graph) }
	if diag.phase == "parse" { return diag }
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
	if mid < 0 or mid >= graph.modules.length() { return diag }

	raw := graph.modules[mid].source.view_bytes()
	off := diag.span.start.to_int()
	if off < 0 or off >= raw.length() { return diag }

	var word_len = 0
	while off + word_len < raw.length() and is_word_byte(raw.get(off + word_len)) {
		word_len += 1
	}
	if word_len == 0 { return diag }

	var out = diag.clone()
	out.has_fix = true
	out.fix_span = Span(
		out.span.file,
		out.span.start,
		out.span.start + (word_len.to_uint32() or 0),
	)
	out.fix_replacement = name
	return out
}

// Attaches replacement edits for single-suggestion diagnostics where the span starts
// on an identifier word in the module source.
export fn attach_message_fixes(var diags List[Diagnostic], graph ProjectGraph) Void {
	var i = 0

	while i < diags.length() {
		diags[i] = attach_fix_to_diag(diags[i].clone(), graph)
		i += 1
	}
}
