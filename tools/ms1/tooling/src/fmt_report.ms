// Format-1 JSON report and CLI outcome helpers for `ms fmt`.
// Exact parity with src/cli/fmt_command.c.
import (
	TextFix, offset_to_pos, phase_entry, plain_entry from "./diag_fmt.ms",
	format_source from "./fmt.ms",
	JsonEntry from "./json_document.ms",
)

export type FmtFileOutcome {
	display, status String
	listed Bool
	console String
	diagnostic JsonEntry?
}

export fn format_file_outcome(
	display,
	src String,
	check Bool,
	dropped_src,
	drop_err String?,
) FmtFileOutcome {
	if drop_err != null {
		entry := plain_entry("MSF002", "format", drop_err, display)
		return FmtFileOutcome(display.clone(), "error", true, drop_err.clone(), entry)
	}

	var input = src.clone()
	if dropped_src != null {
		input = dropped_src.clone()
	}

	res := format_source(input)

	if not res.ok {
		diag := res.diag

		if diag != null {
			pos := offset_to_pos(input, diag.span.start)
			has_end := diag.span.end > diag.span.start
			end_pos := if has_end { offset_to_pos(input, diag.span.end) } else { pos.clone() }
			fix TextFix? := if diag.has_fix {
				TextFix(
					diag.fix_span.start,
					diag.fix_span.end,
					diag.fix_replacement.clone(),
				)
			} else {
				null
			}
			entry := phase_entry(
				display,
				"parse",
				diag.message,
				pos,
				has_end,
				end_pos,
				fix,
				input,
			)
			msg := f"{display}:{pos.line}:{pos.column}: parse: {diag.message}\nfmt only formats source that parses; fix the syntax error above, then re-run ms fmt {display}"
			return FmtFileOutcome(display.clone(), "error", true, msg, entry)
		}

		err_msg := f"ms fmt: failed to format {display}"
		entry := plain_entry("MSF002", "format", err_msg, display)
		return FmtFileOutcome(display.clone(), "error", true, err_msg, entry)
	}

	if res.text == src {
		return FmtFileOutcome(display.clone(), "clean", true, "")
	}

	if check {
		msg := f"Formatting needed: {display}; run ms fmt {display} to rewrite it"
		entry := plain_entry("MSF001", "format", msg, display)
		return FmtFileOutcome(display.clone(), "needs_formatting", true, msg, entry)
	}

	return FmtFileOutcome(display.clone(), "formatted", true, "")
}

// A file `ms fmt --json` lists.
export type FmtFile {
	path, status String
}

// The document of `ms fmt --json`: the listed files by path, and their diagnostics.
export type FmtDocument {
	format Int
	files List[FmtFile]
	diagnostics List[JsonEntry]
}

export fn fmt_document(outcomes List[FmtFileOutcome]) FmtDocument {
	sorted := outcomes.sorted((a, b) => a.display.compare(b.display))
	files := sorted.filter(
		o => o.listed
	).map(o => FmtFile(o.display.clone(), o.status.clone()))
	var entries = List[JsonEntry]()

	for outcome in sorted {
		entry := outcome.diagnostic
		if entry != null { entries.append(entry.clone()) }
	}

	return FmtDocument(1, files, entries)
}
