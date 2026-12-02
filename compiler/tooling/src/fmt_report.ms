// Format-1 JSON report and CLI outcome helpers for `ms fmt`.
// Exact parity with src/cli/fmt_command.c.
import (
	format_diag_json,
	json_escape_string,
	offset_to_pos,
	render_json_plain_diag from "./diag_fmt.ms",
	format_source from "./fmt.ms",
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

export fn render_fmt_json(outcomes List[FmtFileOutcome]) String {
	// Sort outcomes by display path (byte order)
	var sorted = List[FmtFileOutcome]()
	var i = 0

	while i < outcomes.length() {
		sorted.append(outcomes[i].clone())
		i += 1
	}

	var k = 1

	while k < sorted.length() {
		cur := sorted[k].clone()
		var j = k

		while j > 0 and sorted[j - 1].display > cur.display {
			sorted[j] = sorted[j - 1].clone()
			j -= 1
		}

		sorted[j] = cur
		k += 1
	}

	var files = List[String]()
	var diags = List[String]()
	var idx = 0

	while idx < sorted.length() {
		o := sorted[idx]

		if o.listed {
			qpath := json_escape_string(o.display)
			qstat := json_escape_string(o.status)
			files.append(
				f"    \{\n      \"path\": {qpath},\n      \"status\": {qstat}\n    \}"
			)
		}

		if not o.diag_json.is_empty() {
			diags.append(o.diag_json.clone())
		}
		idx += 1
	}

	var out = List[String]()
	out.append("{\n  \"format\": 1,\n  \"files\": ")

	if files.is_empty() {
		out.append("[]")
	} else {
		out.append("[\n")
		out.append(files.join(",\n"))
		out.append("\n  ]")
	}

	out.append(",\n  \"diagnostics\": ")

	if diags.is_empty() {
		out.append("[]")
	} else {
		out.append("[\n")
		out.append(diags.join(",\n"))
		out.append("\n  ]")
	}

	out.append("\n}\n")
	return out.join("")
}
