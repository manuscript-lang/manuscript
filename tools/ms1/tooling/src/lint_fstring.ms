// An integer literal interpolated into text (MSL117) (src/tooling/lint_calls.c):
// `f"\d{4}"` reads as a regex quantifier but interpolates the number 4.
import (
	LintFinding, lint_finding from "./lint_finding.ms",
	scan_of from "./lint_scan.ms",
	NK_FSTR_LIT from "@syntax/ast.ms",
)

fn is_digit(b UInt8) Bool => b >= 48 and b <= 57

fn message(digits &String) String {
	return f"`\{{digits}\}` interpolates the number {digits}, not a literal brace; write `\\\{{digits}\\\}` for braces (a regex quantifier), or use `r\"...\"` raw text"
}

// The `{digits}` interpolations of the f-string text `raw` that starts at `start`.
fn quantifiers(raw &String, start UInt32, var findings &List[LintFinding]) Void {
	bytes := raw.view_bytes()
	var i = 0

	while i < bytes.length().to_int_wrapping() {
		if bytes[i] == 92 {
			// `\u{2026}` is a code point escape, not an interpolation.
			if (
				i + 2 < bytes.length().to_int_wrapping() and bytes[i + 1] == 117
				and bytes[i + 2] == 123
			) {
				i += 3
				while i < bytes.length().to_int_wrapping() and bytes[i] != 125 {
					i += 1
				}
				i += 1
				continue
			}

			i += 2
			continue
		}

		if bytes[i] != 123 {
			i += 1
			continue
		}

		var j = i + 1
		while j < bytes.length().to_int_wrapping() and is_digit(bytes[j]) {
			j += 1
		}

		if j > i + 1 and j < bytes.length().to_int_wrapping() and bytes[j] == 125 {
			digits := (
				bytes.view(
					(i + 1).to_uint64_wrapping(), j.to_uint64_wrapping()
				).decode_utf8()
				or ""
			)
			findings.append(lint_finding(
				"MSL117", start + ((i + 1).to_uint32() or 0), message(digits)
			))
		}

		i = j
	}
}

// Every such interpolation in `source`.
export fn lint_fstrings(source &String) List[LintFinding] {
	var findings = List[LintFinding]()
	loaded := scan_of(source)
	if loaded == null { return findings }

	ast := loaded.ast

	for i in 1..ast.tags.length().to_int_wrapping() {
		if ast.tags[i] == NK_FSTR_LIT {
			raw := ast.strings.get(ast.a[i]).clone()
			quantifiers(raw, ast.spans[i].start, findings)
		}
	}

	return findings
}
