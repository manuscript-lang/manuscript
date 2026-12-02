// Unused imports (MSL102), with the edit that removes the import
// (src/tooling/lint_imports.c). Uses are found in the token stream: a name is used when
// it is written anywhere outside an import statement, including inside the
// `{...}` of an f-string. `List`, `Map` and `Decimal` are never reported: literals use them without naming them.
import (
	Bytes from "@std/bytes.ms",

	LintFinding, lint_finding from "./lint_finding.ms",
	lex from "@syntax/lexer.ms",
	TK_COMMA,
	TK_EOF,
	TK_FSTRING,
	TK_IMPORT,
	TK_LPAREN,
	TK_NEWLINE,
	TK_RPAREN,
	TK_STRING,
	TokenList,
	is_contextual_name from "@syntax/token.ms",
)

// One imported name: where `orig` and its local name (`as alias`) are written.
type Binding {
	local String
	name_start, name_end, local_start, local_end UInt32
}

// `names from "path"`: the bindings and the byte range through the path (and its comma).
type Clause {
	bindings List[Binding]
	start, end UInt32
}

type Statement {
	clauses List[Clause]
	start, end, close UInt32
	grouped Bool
}

fn word(bs Bytes, tokens TokenList, i Int) String {
	return (
		bs.view(
			tokens.starts[i].to_int(),
			tokens.ends[i].to_int(),
		).decode_utf8()
		or ""
	)
}

fn is_name_char(b UInt8) Bool {
	return (
		(b >= 97 and b <= 122)
		or (b >= 65 and b <= 90)
		or (b >= 48 and b <= 57)
		or b == 95
	)
}

// The identifier words written inside the `{...}` interpolations of an f-string token.
fn interpolated_words(text String, var used Set[String]) Void {
	bs := text.to_bytes()
	var depth = 0
	var i = 0

	while i < bs.length() {
		b := bs[i]

		if b == 92 {
			i += 2
			continue
		}

		if b == 123 { depth += 1 }
		if b == 125 and depth > 0 { depth -= 1 }

		if depth > 0 and is_name_char(b) {
			var j = i
			while j < bs.length() and is_name_char(bs[j]) {
				j += 1
			}
			used.add(bs.view(i, j).decode_utf8() or "")
			i = j
			continue
		}

		i += 1
	}
}

// Parses one clause `a, b as c from "path"` starting at token `at`; returns the index
// after it.
fn parse_clause(bs Bytes, tokens TokenList, at Int, var clauses List[Clause]) Int {
	var i = at
	var bindings = List[Binding]()
	n := tokens.kinds.length()
	start := tokens.starts[i]

	while (
		i < n
		and tokens.kinds[i] != TK_EOF
		and tokens.kinds[i] != TK_RPAREN
		and word(bs, tokens, i) != "from"
	) {
		if is_contextual_name(tokens.kinds[i]) {
			first := i
			var local = i
			if (
				i + 2 < n
				and word(bs, tokens, i + 1) == "as"
				and is_contextual_name(tokens.kinds[i + 2])
			) {
				local = i + 2
			}
			bindings.append(
				Binding(
					word(bs, tokens, local),
					tokens.starts[first],
					tokens.ends[first],
					tokens.starts[local],
					tokens.ends[local],
				)
			)
			i = local + 1
		} else {
			i += 1
		}

		while i < n and tokens.kinds[i] == TK_NEWLINE {
			i += 1
		}

		if i < n and tokens.kinds[i] == TK_COMMA {
			i += 1
			while i < n and tokens.kinds[i] == TK_NEWLINE {
				i += 1
			}
		} else {
			break
		}
	}

	var end = start

	if i < n and word(bs, tokens, i) == "from" {
		i += 1

		if i < n and tokens.kinds[i] == TK_STRING {
			end = tokens.ends[i]
			i += 1
		}
	}

	if not bindings.is_empty() { clauses.append(Clause(bindings, start, end)) }
	return i
}

// Whether a word `from` is written between token `open` and `close`: the grouped form
// `import (a from "p", ...)`.
fn has_from(bs Bytes, tokens TokenList, open, close Int) Bool {
	for i in open..close {
		if word(bs, tokens, i) == "from" { return true }
	}
	return false
}

// The import statements of a file.
fn statements(bs Bytes, tokens TokenList) List[Statement] {
	var out = List[Statement]()
	n := tokens.kinds.length()
	var i = 0

	while i < n {
		if tokens.kinds[i] != TK_IMPORT or (i > 0 and tokens.kinds[i - 1] != TK_NEWLINE) {
			i += 1
			continue
		}

		start := tokens.starts[i]
		var clauses = List[Clause]()
		i += 1

		if i < n and tokens.kinds[i] == TK_LPAREN {
			open := i
			i += 1

			while i < n and tokens.kinds[i] != TK_RPAREN and tokens.kinds[i] != TK_EOF {
				before := i

				if tokens.kinds[i] == TK_NEWLINE or tokens.kinds[i] == TK_COMMA {
					i += 1
				} else {
					i = parse_clause(bs, tokens, i, clauses)
				}

				if i == before { i += 1 }
			}

			close := i
			grouped := has_from(bs, tokens, open, close)
			var end = if close < n { tokens.ends[close] } else { start }

			// `import (a, b) from "path"`: the trailing path belongs to every clause.
			if (
				close + 2 < n
				and word(bs, tokens, close + 1) == "from"
				and tokens.kinds[close + 2] == TK_STRING
			) {
				end = tokens.ends[close + 2]
				i = close + 2
			}

			out.append(
				Statement(
					clauses,
					start,
					end,
					if close < n {
						tokens.ends[close]
					} else {
						end
					},
					grouped,
				)
			)
			i += 1
		} else {
			i = parse_clause(bs, tokens, i, clauses)

			end := if i > 0 { tokens.ends[i - 1] } else { start }
			out.append(Statement(clauses, start, end, end, false))
		}
	}

	return out
}

// The words written outside import statements.
fn used_words(
	source String,
	bs Bytes,
	tokens TokenList,
	imports List[Statement],
) Set[String] {
	var used = Set[String]()
	var inside = Set[UInt32]()
	for statement in imports {
		for i in 0..tokens.kinds.length() {
			if tokens.starts[i] >= statement.start and tokens.ends[i] <= statement.end {
				inside.add(tokens.starts[i])
			}
		}
	}

	for i in 0..tokens.kinds.length() {
		if inside.contains(tokens.starts[i]) { continue }

		kind := tokens.kinds[i]

		if kind == TK_FSTRING {
			interpolated_words(word(bs, tokens, i), used)
		} else if is_contextual_name(kind) {
			used.add(word(bs, tokens, i))
		}
	}

	return used
}

fn is_blank(b UInt8) Bool => b == 32 or b == 9

fn is_space(
	b UInt8
) Bool => (b == 32 or b == 9 or b == 10 or b == 13 or b == 11 or b == 12)

fn skip_blank(bs Bytes, at Int) Int {
	var i = at
	while i < bs.length() and is_blank(bs[i]) {
		i += 1
	}
	return i
}

fn line_start_of(bs Bytes, at Int) Int {
	var i = at
	while i > 0 and bs[i - 1] != 10 {
		i -= 1
	}
	return i
}

fn line_end_of(bs Bytes, at Int) Int {
	var i = at
	while i < bs.length() and bs[i] != 10 {
		i += 1
	}
	return i
}

fn all_space(bs Bytes, from, to Int) Bool {
	for i in from..to {
		if not is_space(bs[i]) { return false }
	}
	return true
}

// A removal range [from, to) of `source`.
type Removal {
	from, to Int
}

// The whole lines of [start, end) when nothing else is on them, else the range itself.
fn line_removal(bs Bytes, start, end Int) Removal {
	line_start := line_start_of(bs, start)
	line_end := line_end_of(bs, end)
	if all_space(bs, line_start, start) and all_space(bs, end, line_end) {
		return Removal(
			line_start,
			line_end + if line_end < bs.length() { 1 } else { 0 },
		)
	}

	return Removal(start, end)
}

// Deletes one clause, or the whole parenthesized statement, of a grouped import.
fn group_removal(
	bs Bytes,
	statement Statement,
	clause Clause,
	whole_statement Bool,
) Removal {
	if whole_statement {
		return line_removal(bs, statement.start.to_int(), statement.close.to_int())
	}

	var end = skip_blank(bs, clause.end.to_int())
	if end < bs.length() and bs[end] == 44 { end += 1 }
	return line_removal(bs, clause.start.to_int(), end)
}

// Deletes the whole `import ... from "path"` statement, with its line break.
fn statement_removal(bs Bytes, tokens TokenList, statement Statement) Removal? {
	var path = 0
	while (
		path < tokens.kinds.length()
		and (
			tokens.starts[path] < statement.start
			or tokens.kinds[path] != TK_STRING
		)
	) {
		path += 1
	}
	if path == tokens.kinds.length() { return null }

	start := statement.start.to_int()
	line_end := line_end_of(bs, tokens.ends[path].to_int())
	to := line_end + if line_end < bs.length() { 1 } else { 0 }
	line_start := line_start_of(bs, start)
	return Removal(
		if all_space(bs, line_start, start) { line_start } else { start },
		to,
	)
}

// Deletes one name and its separator from an import list that keeps other names.
fn name_removal(bs Bytes, binding Binding) Removal? {
	start := binding.name_start.to_int()
	end := binding.local_end.to_int()
	after := skip_blank(bs, end)

	if after < bs.length() and bs[after] == 44 {
		next := skip_blank(bs, after + 1)
		line_start := line_start_of(bs, start)
		var newline = 0

		if next + 1 < bs.length() and bs[next] == 13 and bs[next + 1] == 10 {
			newline = 2
		} else if next < bs.length() and bs[next] == 10 {
			newline = 1
		}

		if newline > 0 and all_space(bs, line_start, start) {
			return Removal(line_start, next + newline)
		}

		return Removal(start, next)
	}

	var before = start
	while before > 0 and is_blank(bs[before - 1]) {
		before -= 1
	}
	if before == 0 or bs[before - 1] != 44 { return null }

	return Removal(before - 1, end)
}

fn with_fix(finding LintFinding, removal Removal?) LintFinding {
	if removal == null { return finding.clone() }
	return LintFinding(
		code: finding.code.clone(),
		message: finding.message.clone(),
		start: finding.start,
		end: finding.end,
		has_fix: true,
		fix_start: removal.from.to_uint32() or 0,
		fix_end: removal.to.to_uint32() or 0,
	)
}

fn is_literal_import(
	name String
) Bool => (name == "List" or name == "Map" or name == "Decimal")

// The unused imports (MSL102) of a file, each with the edit that removes it.
export fn lint_imports(source String) List[LintFinding] {
	var findings = List[LintFinding]()
	bs := source.to_bytes()
	tokens := lex(0, source).tokens
	imports := statements(bs, tokens)
	if imports.is_empty() { return findings }

	used := used_words(source, bs, tokens, imports)

	for statement in imports {
		var statement_unused = true
		for clause in statement.clauses {
			for binding in clause.bindings {
				statement_unused = (
					statement_unused
					and not (
						used.contains(binding.local)
						or is_literal_import(binding.local)
					)
				)
			}
		}

		for clause in statement.clauses {
			unused := clause.bindings.filter(
				b => not (
					used.contains(b.local)
					or is_literal_import(b.local)
				)
			)
			whole := unused.length() == clause.bindings.length()

			for binding in unused {
				finding := lint_finding(
					"MSL102",
					binding.local_start,
					f"Import {binding.local} is never used",
				)

				if whole and statement.grouped {
					findings.append(
						with_fix(
							finding,
							group_removal(
								bs,
								statement,
								clause,
								statement_unused,
							),
						)
					)
				} else if whole {
					findings.append(
						with_fix(
							finding,
							statement_removal(
								bs,
								tokens,
								statement,
							),
						)
					)
				} else {
					findings.append(with_fix(finding, name_removal(bs, binding)))
				}
			}
		}
	}

	return findings
}
