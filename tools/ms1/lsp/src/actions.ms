// ms: allow_effect std.system.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// `textDocument/codeAction`: formatting, lint quick fixes, organize imports and adding an
// import for an unknown name. Port of src/lsp/lsp_actions.c (the checker's own machine
// fixes are not carried over yet).
import (
	path as lexical_path from "@std/os/path.ms",

	Finding, analyze from "./analysis.ms",
	is_exported from "./navigation.ms",
	ActionDiagnostic,
	CodeAction,
	DocumentEdit,
	TextEdit,
	WorkspaceEdit,
	encode,
	versioned from "./protocol.ms",
	Position, Range, line_starts, position_at from "./text.ms",
	Open, text_of_file, workspace_files from "./workspace.ms",
	NK_ENUM_DECL,
	NK_IMPORT_DECL,
	NK_INTERFACE_DECL,
	NK_TYPE_ALIAS,
	NK_TYPE_DECL from "@syntax/ast.ms",
	lex from "@syntax/lexer.ms",
	parse from "@syntax/parser.ms",
	TK_STRING from "@syntax/token.ms",
	format_source from "@tooling/fmt.ms",
	lint_source from "@tooling/lint.ms",
	find_name from "@tooling/occurrences.ms",
)

// The document an action edits, and the lines the editor asked about.
type Request {
	uri, path, source String
	version, first, last Int
	only List[String]
}

fn wanted(request &Request, kind &String) Bool {
	if request.only.is_empty() { return true }

	for want in request.only {
		if kind == want or kind.starts_with(want + ".") { return true }
	}
	return false
}

fn eligible(request &Request, line Int) Bool => (
	line >= request.first and line <= request.last
)

fn edit_json(from, to &Position, text &String) TextEdit => TextEdit(
	Range(from.clone(), to.clone()), text.clone()
)

fn diagnostic_json(
	from, to &Position, message, code, source &String
) ActionDiagnostic => ActionDiagnostic(
	Range(from.clone(), to.clone()), message.clone(), code.clone(), source.clone()
)

// One action, or nothing when its kind was not asked for.
fn action(
	request &Request, title, kind &String, edits List[TextEdit],
	diagnostic &ActionDiagnostic?, preferred Bool
) CodeAction? {
	if not wanted(request, kind) { return null }

	edit := WorkspaceEdit(
		[DocumentEdit(
			versioned(
				request.uri, if request.version < 0 { null } else { request.version }
			),
			edits,
		)]
	)
	if diagnostic == null { return CodeAction(title.clone(), kind.clone(), edit) }

	return CodeAction(
		title.clone(), kind.clone(), edit, [diagnostic.clone()], preferred
	)
}

fn push(var out &List[CodeAction], item &CodeAction?) Void {
	if item != null { out.append(item.clone()) }
}

fn format_action(request &Request, end &Position) CodeAction? {
	formatted := format_source(request.source)
	if not formatted.ok or formatted.text == request.source { return null }

	return action(
		request, "Format Manuscript document", "source.fixAll.manuscript",
		[edit_json(Position(0, 0), end, formatted.text)], null, true
	)
}

// Trailing whitespace and the missing final newline.
fn lexical_fixes(request &Request, starts &List[Int], var out &List[CodeAction]) Void {
	bytes := request.source.view_bytes()

	for item in lint_source(request.path, request.source) {
		if item.code != "MSL001" and item.code != "MSL002" { continue }

		offset := item.start.to_int()
		at := position_at(request.source, starts, offset)
		if not eligible(request, at.line) { continue }

		var end = at.clone()
		var title = "Insert final newline"
		var text = "\n"

		if item.code == "MSL001" {
			title = "Remove trailing whitespace"
			text = ""

			var n = offset
			while (
				n < bytes.length().to_int_wrapping()
				and bytes.get(n.to_uint64_wrapping()) != 10
			) {
				n += 1
			}
			if n > offset and bytes.get((n - 1).to_uint64_wrapping()) == 13 { n -= 1 }
			end = position_at(request.source, starts, n)
		}

		push(
			out,
			action(
				request, title, "quickfix", [edit_json(at, end, text)],
				diagnostic_json(at, at, item.message, item.code, "manuscript-lint"),
				true
			),
		)
	}
}

fn unused_imports(request &Request, starts &List[Int], var out &List[CodeAction]) Void {
	for item in lint_source(request.path, request.source) {
		if item.code != "MSL102" or not item.has_fix { continue }

		at := position_at(request.source, starts, item.start.to_int())
		if not eligible(request, at.line) { continue }

		from := position_at(request.source, starts, item.fix_start.to_int())
		to := position_at(request.source, starts, item.fix_end.to_int())
		push(
			out,
			action(
				request, "Remove unused import", "quickfix",
				[edit_json(from, to, item.replacement)],
				diagnostic_json(at, at, item.message, item.code, "manuscript-lint"),
				true
			),
		)
	}
}

// ---- import statements by line ----

// The source split into lines: every line start, then the end of the text.
fn rows_of(source &String) List[Int] {
	var rows = line_starts(source)
	size := source.view_bytes().length()
	if rows[rows.length() - 1] != size.to_int_wrapping() {
		rows.append(size.to_int_wrapping())
	}
	return rows
}

// The line holding byte `offset`.
fn line_of(rows &List[Int], offset Int) Int {
	var low = 0
	var high = rows.length().to_int_wrapping() - 1

	while high - low > 1 {
		mid := low + (high - low) / 2

		if rows[mid] <= offset { low = mid } else { high = mid }
	}

	return low
}

// For each import statement, the line its path text ends on, by its first line; -1
// elsewhere.
fn import_ends(source &String, rows &List[Int]) List[Int] {
	lines := rows.length().to_int_wrapping() - 1
	var ends = rows.map(r => 0 - 1)
	ast := parse(0, source)
	var bounds = ast.decls.map(d => ast.span(d).start.to_int())
	bounds.append(source.view_bytes().length().to_int_wrapping())
	bounds.sort((a, b) => a - b)

	tokens := lex(0, source).tokens

	for decl in ast.decls {
		if ast.tag(decl) != NK_IMPORT_DECL { continue }

		start := ast.span(decl).start.to_int()
		line := line_of(rows, start)
		if line >= lines or ends[line] != -1 { continue }

		var stop = source.view_bytes().length()

		for b in bounds {
			if b > start {
				stop = b.to_uint64_wrapping()
				break
			}
		}

		for i in 0..tokens.kinds.length().to_int_wrapping() {
			at := tokens.starts[i].to_int()
			if (
				at < start or at >= stop.to_int_wrapping()
				or tokens.kinds[i] != TK_STRING
			) {
				continue
			}

			ends[line.to_uint64_wrapping()] = line_of(rows, tokens.ends[i].to_int())
			break
		}
	}

	return ends
}

// The text after the last ` from ` of a statement, trimmed.
fn import_path(statement &String) String {
	var path = ""
	var rest = statement.clone()

	while true {
		at := (rest.index_of(" from ") or 18446744073709551615).to_int_wrapping()
		if at < 0 { break }

		rest = rest.slice((at + 6).to_uint64_wrapping(), rest.view_bytes().length())
		path = rest.clone()
	}

	return path.trim().clone()
}

type Statement {
	text, path String
}

fn is_crlf(source &String) Bool => source.contains("\r\n")

// Sorts every run of adjacent import statements by path, then text.
fn organize_imports(
	request &Request, rows, starts &List[Int], var out &List[CodeAction]
) Void {
	source := request.source
	lines := rows.length().to_int_wrapping() - 1
	ends := import_ends(source, rows)
	crlf := is_crlf(source)
	var edits = List[TextEdit]()
	var at = 0

	while at < lines {
		if ends[at] == -1 {
			at += 1
			continue
		}

		start := at
		var block = List[Statement]()

		while at < lines and ends[at] != -1 and ends[at] < lines {
			end := ends[at]
			block.append(Statement(
				text: source.slice(
					rows[at].to_uint64_wrapping(), rows[end + 1].to_uint64_wrapping()
				),
				path: "",
			))
			at = end + 1
		}

		from := rows[start]
		to := rows[at]
		before := source.slice(from.to_uint64_wrapping(), to.to_uint64_wrapping())
		missing := before != "" and not before.ends_with("\n")
		var sorted = block.map(
			s => Statement(text: s.text.clone(), path: import_path(s.text))
		)
		sorted.sort(
			(a, b) => if a.path != b.path {
				if a.path < b.path { -1 } else { 1 } } else if a.text != b.text {
				if a.text < b.text { -1 } else { 1 } } else {
				0
			}
		)

		var result = ""

		for item in sorted {
			result += item.text
			if missing and item.text != "" and not item.text.ends_with("\n") {
				result += if crlf { "\r\n" } else { "\n" }
			}
		}

		if missing and result != "" {
			trim := if result.ends_with("\r\n") { 2 } else { 1 }
			result = result.slice(
				0,
				(
					result.view_bytes().length().to_int_wrapping() - trim
				).to_uint64_wrapping(),
			)
		}

		if result != before {
			edits.append(edit_json(
				position_at(source, starts, from), position_at(source, starts, to),
				result
			))
		}
	}

	if edits.is_empty() { return }

	push(
		out,
		action(
			request, "Organize imports", "source.organizeImports", edits, null, true
		),
	)
}

// ---- add an import ----

// Where an import goes and what separates it from the text before.
type Site {
	at Position
	break_first Bool
	newline String
}

fn import_site(source &String, rows, starts &List[Int]) Site {
	lines := rows.length().to_int_wrapping() - 1
	ends := import_ends(source, rows)
	newline := if is_crlf(source) { "\r\n" } else { "\n" }
	var index = 0
	var last = -1

	while index < lines {
		row := source.slice(
			rows[index].to_uint64_wrapping(), rows[index + 1].to_uint64_wrapping()
		).trim()

		if ends[index] != -1 and ends[index] < lines {
			last = ends[index]
			index = last + 1
		} else if row == "" or row.starts_with("//") or row.starts_with("/*") {
			index += 1
		} else {
			break
		}
	}

	if last >= 0 {
		offset := rows[last + 1]
		return Site(
			at: position_at(source, starts, offset),
			break_first: offset > rows[last] and source.slice(
				(offset - 1).to_uint64_wrapping(), offset.to_uint64_wrapping()
			) != "\n",
			newline: newline.clone(),
		)
	}

	// A file header: comment lines followed by a blank line.
	var offset = 0
	var comments = 0
	var header = 0

	for i in 0..lines {
		row := source.slice(
			rows[i].to_uint64_wrapping(), rows[i + 1].to_uint64_wrapping()
		)

		if row.trim_start().starts_with("//") {
			offset += row.view_bytes().length().to_int_wrapping()
			comments += 1
		} else if comments > 0 and row.trim() == "" {
			header = offset + row.view_bytes().length().to_int_wrapping()
			break
		} else {
			break
		}
	}

	return Site(
		at: position_at(source, starts, header), break_first: false,
		newline: newline.clone()
	)
}

fn is_word(b UInt8) Bool {
	return (
		(b >= 48 and b <= 57) or (b >= 65 and b <= 90) or (b >= 97 and b <= 122)
		or b == 95
	)
}

// The name an `unknown binding NAME` or `unknown type NAME` message is about.
fn unresolved(message &String) String? {
	for prefix in ["unknown binding ", "unknown type "] {
		if not message.starts_with(prefix) { continue }

		var rest = message.slice(
			prefix.view_bytes().length(), message.view_bytes().length()
		)
		stop := (rest.index_of(";") or 18446744073709551615).to_int_wrapping()
		if stop >= 0 { rest = rest.slice(0, stop.to_uint64_wrapping()) }

		name := rest.trim()
		if name == "" { return null }

		bytes := name.view_bytes()
		for i in 0..bytes.length().to_int_wrapping() {
			if not is_word(bytes.get(i.to_uint64_wrapping())) { return null }
		}
		return name.clone()
	}

	return null
}

// How a file at `file` is written in an import of a file in directory `base`, or `null`
// when no path names it.
export fn import_spec(base, file &String) String? {
	rel := lexical_path(base).relative(lexical_path(file))
	if rel.is_error() { return null }

	spec := rel.get().text.clone()
	if spec.contains("\"") or spec.contains("\\") or spec == "" { return null }

	return if spec.starts_with("../") { spec.clone() } else { "./" + spec }
}

// The edit that adds the import statement `statement` to the document `source`.
export fn import_edit(source, statement &String) TextEdit {
	starts := line_starts(source)
	site := import_site(source, rows_of(source), starts)
	text := (
		(if site.break_first { site.newline } else { "" }) + statement + site.newline
	)
	return edit_json(site.at, site.at, text)
}

// The import statements of other project files that export `name`, sorted.
fn project_imports(
	docs &List[Open], roots &List[String], path, name &String, types_only Bool
) List[String] {
	var out = List[String]()
	base := dirname_of(path)

	for file in workspace_files(docs, roots) {
		if file == path { continue }

		text := text_of_file(docs, file)
		if text == null or not text.contains(name) { continue }

		ast := parse(0, text)
		var exported = false

		for decl in ast.decls {
			if ast.lhs(decl) == 0 or ast.strings.get(ast.lhs(decl)) != name { continue }

			at := find_name(text, ast.span(decl).start.to_int(), name)
			if at < 0 or not is_exported(text, at) { continue }

			tag := ast.tag(decl)
			if (
				not types_only or tag == NK_TYPE_DECL or tag == NK_ENUM_DECL
				or tag == NK_TYPE_ALIAS or tag == NK_INTERFACE_DECL
			) {
				exported = true
			}
		}

		if not exported { continue }

		shown := import_spec(base, file)
		if shown == null { continue }

		out.append(f"import {name} from \"{shown}\"")
	}

	out.sort((a, b) => if a < b { -1 } else if a == b { 0 } else { 1 })
	return out
}

fn dirname_of(path &String) String {
	at := (path.last_index_of("/") or 18446744073709551615).to_int_wrapping()
	if at <= 0 { return "/" }

	return path.slice(0, at.to_uint64_wrapping())
}

fn add_imports(
	request &Request, docs &List[Open], roots &List[String], findings &List[Finding],
	rows, starts &List[Int], var out &List[CodeAction]
) Void {
	site := import_site(request.source, rows, starts)

	for finding in findings {
		if finding.source != "manuscript" { continue }

		name := unresolved(finding.message)
		if name == null { continue }

		from := position_at(request.source, starts, finding.start)
		to := position_at(
			request.source, starts,
			finding.start + name.view_bytes().length().to_int_wrapping()
		)
		if not eligible(request, from.line) { continue }

		types_only := finding.message.starts_with("unknown type ")
		var statements = project_imports(docs, roots, request.path, name, types_only)

		// The checker's own fix names the standard module that exports it.
		hint := (finding.message.index_of("add: import ") or 18446744073709551615).to_int_wrapping()
		if hint >= 0 {
			statements.append(
				finding.message.slice(
					(hint + 5).to_uint64_wrapping(),
					finding.message.view_bytes().length()
				).trim().clone()
			)
		}

		for k in 0..statements.length().to_int_wrapping() {
			text := (
				(if site.break_first { site.newline } else { "" }) + statements[k]
				+ site.newline
			)
			push(
				out,
				action(
					request,
					f"Add `{statements[k]}`",
					"quickfix",
					[edit_json(site.at, site.at, text)],
					diagnostic_json(
						from, to, finding.message, finding.code, "manuscript"
					),
					k == 0,
				),
			)
		}
	}
}

// The `textDocument/codeAction` result for lines `first` to `last` of the document.
export fn code_actions(
	docs &List[Open], roots &List[String], uri &String, version Int, path,
	source &String, overlay &Map[String, String], first, last Int, only &List[String]
) String {
	request := Request(
		uri: uri.clone(), path: path.clone(), source: source.clone(), version: version,
		first: first, last: last, only: only.clone()
	)
	rows := rows_of(source)
	starts := line_starts(source)
	var out = List[CodeAction]()
	push(
		out,
		format_action(
			request,
			position_at(source, starts, source.view_bytes().length().to_int_wrapping())
		),
	)

	findings := analyze(path, overlay)
	add_imports(request, docs, roots, findings, rows, starts, out)
	lexical_fixes(request, starts, out)
	unused_imports(request, starts, out)
	organize_imports(request, rows, starts, out)
	return encode(out)
}
