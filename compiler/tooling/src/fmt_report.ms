// Format-1 JSON report and CLI outcome helpers for `ms fmt`.
// Exact parity with src/cli/fmt_command.c.
import (
	JsonValue, parse from "@std/data/json.ms",

	format_diag_json, offset_to_pos, render_json_plain_diag from "./diag_fmt.ms",
	format_source from "./fmt.ms",
	json_pretty from "./json_out.ms",
)

export type FmtFileOutcome {
	display, status String
	listed Bool
	diag_json, console String
}

export fn format_file_outcome(
	display,
	src String,
	check Bool,
	dropped_src,
	drop_err String?,
) FmtFileOutcome {
	if drop_err != null {
		djson := render_json_plain_diag("MSF002", "format", drop_err, display)
		return FmtFileOutcome(display.clone(), "error", true, djson, drop_err.clone())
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
			djson := format_diag_json(
				display,
				"parse",
				diag.message,
				pos,
				has_end,
				end_pos,
				null,
				input,
			)
			msg := f"{display}:{pos.line}:{pos.column}: parse: {diag.message}\nfmt only formats source that parses; fix the syntax error above, then re-run ms fmt {display}"
			return FmtFileOutcome(display.clone(), "error", true, djson, msg)
		}

		err_msg := f"ms fmt: failed to format {display}"
		djson := render_json_plain_diag("MSF002", "format", err_msg, display)
		return FmtFileOutcome(display.clone(), "error", true, djson, err_msg)
	}

	if res.text == src {
		return FmtFileOutcome(display.clone(), "clean", true, "", "")
	}

	if check {
		msg := f"Formatting needed: {display}; run ms fmt {display} to rewrite it"
		djson := render_json_plain_diag("MSF001", "format", msg, display)
		return FmtFileOutcome(display.clone(), "needs_formatting", true, djson, msg)
	}

	return FmtFileOutcome(display.clone(), "formatted", true, "", "")
}

type FmtFileJson {
	path, status String
}

type FmtDocument {
	format Int
	files List[FmtFileJson]
	diagnostics List[JsonValue]
}

export fn render_fmt_json(outcomes List[FmtFileOutcome]) String {
	// Sort outcomes by display path (byte order)
	var sorted = outcomes.map(o => o.clone())
	sorted.sort((a, b) => a.display.compare(b.display))

	files := sorted.filter(
		o => o.listed
	).map(o => FmtFileJson(o.display.clone(), o.status.clone()))
	diags := sorted
		.filter(o => not o.diag_json.is_empty())
		.map(o => parse[JsonValue](o.diag_json).get_or(JsonValue.Null))
	return json_pretty(FmtDocument(1, files, diags)).get_or("") + "\n"
}
