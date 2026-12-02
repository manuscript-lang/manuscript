// Lint driver: the findings of `ms check --only lint` for one source file, and their
// rendering (src/tooling/lint.c). Findings are advisory and never change behavior.
import (
	PrintableDiag, TextFix from "./diag_fmt.ms",
	lint_effect_directives from "./lint_effects.ms",
	LintFinding from "./lint_finding.ms",
	lint_fstrings from "./lint_fstring.ms",
	lint_imports from "./lint_imports.ms",
	lint_matches from "./lint_match.ms",
	lint_is_error from "./lint_rules.ms",
	lint_terse from "./lint_terse.ms",
	lint_text from "./lint_text.ms",
	Span from "@syntax/span.ms",
)

// Every finding of `source` (the contents of `file`) that needs no type checking: the
// lexical rules, then nested matches, ordered by position (the sort is stable, so ties
// keep the order the rules ran in).
export fn lint_source(file, source String) List[LintFinding] {
	// A Markdown file is only its code fences.
	if file.ends_with(".md") { return lint_matches(file, source) }

	var findings = lint_text(source)
	findings.extend(lint_imports(source))
	findings.extend(lint_matches(file, source))
	findings.extend(lint_terse(source))
	findings.extend(lint_fstrings(source))
	findings.extend(lint_effect_directives(source))
	findings.sort((a, b) => a.start.to_int() - b.start.to_int())
	return findings
}

// The finding as the printable diagnostic `render_findings_terminal` and
// `render_findings_json` take.
export fn lint_printable(file String, finding LintFinding) PrintableDiag {
	fix TextFix? := if finding.has_fix {
		TextFix(finding.fix_start, finding.fix_end, finding.replacement.clone())
	} else {
		null
	}
	return PrintableDiag(
		file: file.clone(),
		phase: "",
		code: finding.code.clone(),
		warning: not lint_is_error(finding.code),
		span: Span(0, finding.start, finding.end),
		has_end: finding.end > finding.start,
		message: finding.message.clone(),
		notes: [],
		fix: fix,
	)
}
