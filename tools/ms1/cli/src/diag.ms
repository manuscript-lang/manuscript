// Source spans, diagnostics, and source-line rendering.
import TextWriter from "@std/text/writer.ms"

export type Span {
	file String = ""
	offset, end UInt = 0
	line, col UInt = 1
}

fn Span.with_end(other &Span) Span {
	return Span(
		file: self.file.clone(), offset: self.offset, end: other.end, line: self.line,
		col: self.col
	)
}

export type Diag {
	phase, code String
	span Span
	message String
}

export type DiagBag {
	items List[Diag] = []
}

fn var DiagBag.add(phase, code &String, span Span, message String) Void {
	self.items.append(
		Diag(
			phase: phase.clone(), code: code.clone(), span: span, message: message
		)
	)
}

fn var DiagBag.parse_err(span Span, message String) Void {
	self.add("parse", "MS1000", span, message)
}

fn var DiagBag.resolve_err(span Span, message String) Void {
	self.add("resolution", "MS2001", span, message)
}

fn var DiagBag.type_err(span Span, message String) Void {
	self.add("type", "MS3000", span, message)
}

fn var DiagBag.own_err(span Span, message String) Void {
	self.add("ownership", "MS4000", span, message)
}

fn var DiagBag.lint_err(code &String, span Span, message String) Void {
	self.add("lint", code, span, message)
}

fn DiagBag.has_errors() Bool => return not self.items.is_empty()

fn DiagBag.count() UInt => return self.items.length()

export fn format_diags(diags &List[Diag], sources &Map[String, String]) String {
	var w = TextWriter()

	for d in diags {
		w.line(f"{d.span.file}:{d.span.line}:{d.span.col}: {d.phase}: {d.message}")

		src := sources.get(d.span.file)

		if src != null {
			line_text := source_line(src, d.span.line)
			if not line_text.is_empty() {
				w.line(f"  {d.span.line} | {line_text}")
			}
		}
	}

	return w.finish()
}

fn source_line(src &String, target_line UInt) String {
	if target_line == 0 { return "" }

	var cur UInt = 1

	for line in src.lines() {
		if cur == target_line { return line.clone() }

		cur += 1
	}

	return ""
}
