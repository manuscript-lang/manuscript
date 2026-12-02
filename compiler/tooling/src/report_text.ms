// The review report as people read it, plain or Markdown (src/tooling/report_text.c).
// JSON keeps the fixed section layout; text leads with what to do and says each change
// in a sentence.
import DiffInput, Finding, effect_words, review_cause from "./review.ms"

// One block of the report: a table, lines, or both.
export type Section {
	title String
	headers, cells, lines List[String] = []
	// Rows left out by the row cap.
	more Int = 0
	// 1 + the wide column that text tables print last, so it does not push the others
	// right; 0 for none.
	wide Int = 0
	// The text report folds the section into the result line.
	json_only Bool = false
}

export type ReviewOptions {
	all Bool = false
	effect String = ""
}

export type Report {
	mode, input, result String = ""
	sections List[Section] = []
	digest String = ""
	findings List[Finding] = []
	// Diff mode: `base_checked` is present.
	has_base, base_checked Bool = false
	options ReviewOptions = ReviewOptions()
	diff DiffInput = DiffInput()
}

SHOWN Int := 5

// A column header as text prints it.
fn header(s Section, c Int) String {
	return if s.headers[c] == "ENTITY" { "NAME" } else { s.headers[c].clone() }
}

// The source column of text column `c`: the wide column moves to the end.
fn text_column(s Section, c Int) Int {
	if s.wide == 0 { return c }

	wide := s.wide - 1
	if c + 1 == s.headers.length() { return wide }

	return if c < wide { c } else { c + 1 }
}

fn byte_length(text String) Int => text.to_bytes().length()

fn escape_cell(cell String) String => cell.replace("|", "\\|")

fn markdown_table(s Section) String {
	columns := s.headers.length()
	rows := s.cells.length() / columns
	var out = "| "

	for c in 0..columns {
		out += if c == 0 { "" } else { " | " }
		out += header(s, text_column(s, c))
	}

	out += " |\n|"
	for c in 0..columns {
		out += " --- |"
	}
	out += "\n"

	for r in 0..rows {
		out += "| "

		for c in 0..columns {
			out += if c == 0 { "" } else { " | " }
			out += escape_cell(s.cells[r * columns + text_column(s, c)])
		}

		out += " |\n"
	}

	return out
}

fn plain_table(s Section) String {
	columns := s.headers.length()
	rows := s.cells.length() / columns

	// Go pads by byte length, so widths count bytes.
	var widths = List[Int]()

	for c in 0..columns {
		var width = byte_length(header(s, c))
		for r in 0..rows {
			width = width.max(byte_length(s.cells[r * columns + c]))
		}
		widths.append(width)
	}

	var out = ""

	for r in 0..rows + 1 {
		out += "   "

		for c in 0..columns {
			from := text_column(s, c)
			cell := if r == 0 {
				header(s, from)
			} else {
				s.cells[(r - 1) * columns + from].clone()
			}
			out += cell
			if c + 1 < columns {
				out += " ".repeat((widths[from] + 2 - byte_length(cell)).max(0))
			}
		}

		out += "\n"
	}

	return out
}

fn write_section(s Section, markdown Bool) String {
	indent := if markdown { "- " } else { "   " }
	var out = ""
	if not s.cells.is_empty() {
		out += if markdown { markdown_table(s) } else { plain_table(s) }
	}
	for line in s.lines {
		out += f"{indent}{line}\n"
	}

	if s.more > 0 {
		more := f"+{s.more} more (use --all)"
		out += if markdown { f"\n_{more}_\n" } else { f"   {more}\n" }
	}

	return out
}

fn is_empty(s Section) Bool => s.cells.is_empty() and s.lines.is_empty()

// `PUBLIC SURFACE` as `Public surface`, or as `public surface` without `capital`.
fn lowered(title String, capital Bool) String {
	if not capital or title.is_empty() { return title.lower() }
	return title.slice(0, 1).clone() + title.slice(1, title.length()).lower()
}

fn heading(markdown Bool, title String) String {
	return if markdown { f"\n## {title}\n" } else { f"\n{title}\n" }
}

fn project_text(report Report, markdown Bool) String {
	var out = if markdown {
		f"# Project map\n\n{report.result}.\n"
	} else {
		f"PROJECT MAP\n{report.result}.\n"
	}
	var empty = List[String]()

	for s in report.sections {
		if s.json_only or s.title == "READING THIS REPORT" { continue }

		if is_empty(s) {
			empty.append(lowered(s.title, false))
			continue
		}

		out += heading(markdown, lowered(s.title, true))
		out += if markdown { "\n" } else { "" }
		out += write_section(s, markdown)
	}

	if not empty.is_empty() {
		out += f"\nNone found: {empty.join(", ")}.\n"
	}
	out += "\nStatic analysis of checked source; tests were not run. To review a change, pipe a diff in:\n"
	out += if markdown {
		"`git diff --no-renames | ms map <project> --view review --diff -`\n"
	} else {
		"  git diff --no-renames | ms map <project> --view review --diff -\n"
	}
	return out
}

// ---- a change ----

fn tier_words(tier String) String {
	if tier == "CONTRACT" { return "contract change" }
	if tier == "EFFECT+" { return "new effect" }
	if tier == "CHECK" { return "weaker check" }
	if tier == "ERROR" { return "error handling" }

	return if tier == "RESOURCE" { "resources" } else { "internal" }
}

export fn is_internal(f Finding) Bool => f.tier == "INTERNAL"

fn counted(n Int, one, many String) String => f"{n} {if n == 1 { one } else { many }}"

fn any_change(
	f Finding,
	prefix String,
) Bool => f.changes.any(c => c.starts_with(prefix))

// The change in one line, "In short: 1 change to what other modules see; 6 functions
// can now print.", or empty.
export fn review_gist(findings List[Finding]) String {
	var contract = 0
	var weaker = 0
	var fail = 0
	var effects = List[String]()
	var counts = List[Int]()

	for f in findings {
		if f.tier == "CONTRACT" { contract += 1 }
		if f.tier == "CHECK" { weaker += 1 }
		if any_change(f, "error type: none") { fail += 1 }

		for change in f.changes {
			if not change.starts_with(
				"reaches: + "
			) { continue }

			for effect in change.slice(11, change.length()).split(", ") {
				at := effects.index_of(effect)

				if at == null {
					effects.append(effect.clone())
					counts.append(1)
				} else {
					counts[at] += 1
				}
			}
		}
	}

	var parts = List[String]()
	if contract > 0 {
		parts.append(
			counted(
				contract,
				"change to what other modules see",
				"changes to what other modules see",
			)
		)
	}
	if weaker > 0 {
		parts.append(counted(weaker, "test checks less", "tests check less"))
	}
	if fail > 0 {
		parts.append(f"{counted(fail, "function can", "functions can")} now fail")
	}
	for i in 0..effects.length() {
		parts.append(
			f"{counted(counts[i], "function can", "functions can")} now {effect_words(effects[i])}"
		)
	}
	return if parts.is_empty() { "" } else { f"In short: {parts.join("; ")}." }
}

// One sentence of a finding; a was/now sentence continues on indented lines.
fn said_line(markdown Bool, said String) String {
	var out = ""
	var first = true

	for line in said.split("\n") {
		if first {
			out += if markdown { f"- {line}\n" } else { f"     {line}\n" }
		} else if markdown and line.length() > 5 {
			out += f"  - {line.slice(0, 3)} `{line.slice(5, line.length())}`\n"
		} else {
			out += f"       {line}\n"
		}

		first = false
	}

	return out
}

fn finding_block(markdown Bool, f Finding, number Int, followers String) String {
	var out = ""

	if markdown {
		out += if number > 0 {
			f"\n### {number}. `{f.entity}` ({tier_words(f.tier)})\n\n{f.location}\n\n"
		} else {
			f"\n### `{f.entity}`\n\n{f.location}\n\n"
		}
	} else {
		out += if number > 0 {
			f"\n  {number}. {f.entity}  ({tier_words(f.tier)})  {f.location}\n"
		} else {
			f"\n  - {f.entity}  {f.location}\n"
		}
	}

	for said in f.said {
		out += said_line(markdown, said)
	}
	if f.reach > 0 {
		out += said_line(
			markdown,
			f"{counted(f.reach, "function calls", "functions call")} it, directly or through other calls.",
		)
	}
	if not followers.is_empty() {
		out += said_line(markdown, f"Its callers gain it too: {followers}.")
	}
	return out
}

// The finding's LOOK HERE FIRST number: its place among the changes that need
// attention, 0 for an internal one.
export fn finding_number(findings List[Finding], i Int) Int {
	if is_internal(findings[i]) { return 0 }

	var number = 0
	for j in 0..i + 1 {
		if not is_internal(findings[j]) { number += 1 }
	}
	return number
}

// One finding as the text report prints it: name, kind of change, location, a sentence
// per change, and its callers' count.
export fn report_finding_text(f Finding, number Int) String {
	return finding_block(false, f, number, "")
}

fn more_line(markdown Bool, more Int) String {
	if more <= 0 { return "" }
	return if markdown {
		f"\n_{more} more; add --all to see every change._\n"
	} else {
		f"\n  {more} more; add --all to see every change.\n"
	}
}

fn diff_text(report Report, markdown Bool) String {
	d := report.diff
	var attention = 0
	var internal = 0

	for f in report.findings {
		if is_internal(f) { internal += 1 } else { attention += 1 }
	}

	var out = if markdown { "# Review of a change\n\n" } else { "REVIEW OF A CHANGE\n" }
	out += f"{counted(d.files, "file", "files")} changed (+{d.insertions} -{d.deletions} lines). "

	if not report.base_checked {
		out += "The code before the change does not check, so only the changed declarations are listed.\n"
	} else if report.findings.is_empty() {
		out += "No change to any contract, effect, error flow or resource.\n"
	} else if internal == 0 {
		out += f"{counted(attention, "change needs", "changes need")} a look.\n"
	} else {
		out += f"{counted(attention, "change needs", "changes need")} a look; {counted(internal, "is", "are")} lower risk.\n"
	}

	gist := review_gist(report.findings)
	if not gist.is_empty() { out += f"{gist}\n" }
	if not report.options.effect.is_empty() {
		out += f"Showing only changes that reach or permit {report.options.effect}.\n"
	}

	if attention > 0 {
		out += heading(markdown, "Look here first")

		// numbers count every change, so --explain <n> still finds a change listed
		// under its cause
		numbers := (0..report.findings.length()).map(
			i => finding_number(report.findings, i)
		)
		var blocks = 0
		var hidden = 0

		for i in 0..report.findings.length() {
			f := report.findings[i]
			if is_internal(f) or review_cause(report.findings, i) != null { continue }

			followers := (0..report.findings.length())
				.filter(j => review_cause(report.findings, j) == i)
				.map(j => f"{report.findings[j].entity} ({numbers[j]})")
			blocks += 1

			if blocks <= SHOWN or report.options.all {
				out += finding_block(markdown, f, numbers[i], followers.join(", "))
			} else {
				hidden += 1 + followers.length()
			}
		}

		out += more_line(markdown, hidden)
	}

	if internal > 0 {
		out += heading(
			markdown,
			"Lower risk: nothing new for callers or the outside world",
		)

		var shown = 0

		for f in report.findings {
			if not is_internal(f) { continue }

			shown += 1
			if shown <= SHOWN or report.options.all {
				out += finding_block(markdown, f, 0, "")
			}
		}

		out += more_line(
			markdown,
			if report.options.all or internal <= SHOWN { 0 } else { internal - SHOWN },
		)
	}

	imports := report.sections.find(s => s.title == "DEPENDENCIES")

	if imports != null and not imports.lines.is_empty() {
		out += heading(markdown, "Imports")
		out += if markdown { "\n" } else { "" }
		out += write_section(imports, markdown)
	}

	out += "\nStatic analysis of checked source; tests were not run."
	if attention > 0 {
		out += if markdown {
			" Add `--explain <n>` for the evidence and callers behind change n."
		} else {
			" Add --explain <n> for the evidence and callers behind change n."
		}
	}
	return out + "\n"
}

// The text report people read, as plain text or Markdown.
export fn report_text(report Report, markdown Bool) String {
	body := if report.mode == "diff" {
		diff_text(report, markdown)
	} else {
		project_text(report, markdown)
	}
	return f"{body.trim_end_chars("\n")}\n"
}
