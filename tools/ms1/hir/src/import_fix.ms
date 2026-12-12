// The edit that removes one binding from an import statement. Port of
// src/compiler/check/import_fix.c: it works on the statement's tokens, so a comma, a
// comment or a line of its own is kept or taken as C does.
import (
	lex from "@syntax/lexer.ms",
	Span from "@syntax/span.ms",
	TK_COMMA,
	TK_IDENT,
	TK_IMPORT,
	TK_LPAREN,
	TK_NEWLINE,
	TK_RPAREN,
	TK_STRING,
	TokenList from "@syntax/token.ms",
)

// Where the binding is written. Offsets are bytes of the module's source.
export type ImportItem {
	file UInt32
	// The first name of the clause `names from "path"` that holds the binding.
	clause Int
	// The binding's name, and whether `as alias` follows it.
	name Int
	aliased Bool
	// How many bindings the clause has.
	siblings Int
}

// The range to delete and the comments to keep in its place.
export type ImportFix {
	span Span
	text String
	// False where the statement's tokens do not show where the binding is.
	found Bool = true
}

fn no_fix() ImportFix => ImportFix(Span(0, 0, 0), "", found: false)

type Statement {
	source String
	tokens TokenList
	item ImportItem
	// The `import` keyword of the statement.
	statement Int
	// The token of the binding's name, and its last token.
	at, last Int
}

fn all_space(source &String, from, to Int) Bool {
	if from > to { return false }

	bytes := source.view_bytes()
	var i = from

	while i < to {
		b := bytes.get(i.to_uint64_wrapping())
		if b != 32 and b != 9 and b != 10 and b != 13 { return false }

		i += 1
	}

	return true
}

fn has_comment(source &String, from, to Int) Bool {
	if from > to { return false }

	trivia := source.slice(from.to_uint64_wrapping(), to.to_uint64_wrapping())
	return trivia.contains("//") or trivia.contains("/*")
}

fn kept_comments(source &String, from, to Int) String {
	return if has_comment(source, from, to) {
		source.slice(from.to_uint64_wrapping(), to.to_uint64_wrapping()).clone()
	} else {
		""
	}
}

fn has_newline(source &String, from, to Int) Bool {
	if from > to { return false }
	return source.slice(
		from.to_uint64_wrapping(), to.to_uint64_wrapping()
	).contains("\n")
}

fn Statement.tok_start(i Int) Int => self.tokens.starts[i].to_int()

fn Statement.tok_end(i Int) Int => self.tokens.ends[i].to_int()

// `from` is a name the parser reads by its text.
fn Statement.is_from(i Int) Bool {
	return (
		self.tokens.kinds[i] == TK_IDENT
		and self.source.slice(
			self.tok_start(i).to_uint64_wrapping(), self.tok_end(i).to_uint64_wrapping()
		) == "from"
	)
}

fn Statement.count() Int => self.tokens.kinds.length().to_int_wrapping()

// The first token at or after the statement's `import` keyword.
fn Statement.first() Int {
	var first = 0
	while first < self.count() and self.tok_start(first) < self.statement { first += 1 }
	return first
}

// Whether the statement holds only this clause: a group has one `from` per clause.
fn Statement.only_clause() Bool {
	if not self.in_group() { return true }

	var froms = 0
	var i = self.first() + 2

	while i < self.count() and self.tokens.kinds[i] != TK_RPAREN {
		if self.is_from(i) { froms += 1 }
		i += 1
	}

	return froms == 1
}

// Whether the binding sits inside `import ( ... from ... )`.
fn Statement.in_group() Bool {
	first := self.first()
	if first + 1 >= self.count() or self.tokens.kinds[first + 1] != TK_LPAREN {
		return false
	}

	var i = first + 2

	while i < self.count() and self.tokens.kinds[i] != TK_RPAREN {
		if self.is_from(i) { return true }

		i += 1
	}

	return false
}

// The offset after the matching close parenthesis of the group the statement opens.
fn Statement.statement_end() Int? {
	var depth = 0
	var i = self.first() + 1

	while i < self.count() {
		kind := self.tokens.kinds[i]
		if kind == TK_LPAREN { depth += 1 }

		if kind == TK_RPAREN {
			if depth == 0 { return null }

			depth -= 1
			if depth == 0 { return self.tok_end(i) }
		}

		i += 1
	}

	return null
}

// The offset after this clause's path string and the comma that follows it.
fn Statement.clause_end() Int? {
	var i = self.first()
	while i < self.count() and self.tok_start(i) < self.item.clause { i += 1 }
	while i < self.count() and self.tokens.kinds[i] != TK_STRING { i += 1 }
	if i == self.count() { return null }

	bytes := self.source.view_bytes()
	var at = self.tok_end(i)
	while (
		at < bytes.length().to_int_wrapping()
		and (
			bytes.get(at.to_uint64_wrapping()) == 32
			or bytes.get(at.to_uint64_wrapping()) == 9
		)
	) {
		at += 1
	}
	return if at < bytes.length().to_int_wrapping() and bytes.get(
		at.to_uint64_wrapping()
	) == 44 {
		at + 1
	} else {
		at
	}
}

// The range that deletes the binding's clause from a grouped import, or the whole
// statement; a clause alone on its line takes the line.
fn Statement.group_removal(whole Bool) Span? {
	start := if whole { self.statement } else { self.item.clause }
	found := if whole { self.statement_end() } else { self.clause_end() }
	if found == null { return null }

	end := found
	n := self.source.length()
	var line_start = start
	while (
		line_start > 0
		and self.source.view_bytes().get((line_start - 1).to_uint64_wrapping()) != 10
	) {
		line_start -= 1
	}

	var line_end = end
	while (
		line_end < n.to_int_wrapping()
		and self.source.view_bytes().get(line_end.to_uint64_wrapping()) != 10
	) {
		line_end += 1
	}

	alone := (
		all_space(self.source, line_start, start)
		and all_space(self.source, end, line_end)
	)
	from := if alone { line_start } else { start }
	to := if alone {
		if line_end < n.to_int_wrapping() { line_end + 1 } else { line_end }
	} else {
		end
	}
	return Span(self.item.file, from.to_uint32() or 0, to.to_uint32() or 0)
}

// One binding among several of one clause: it goes with a neighbouring comma.
fn Statement.among() ImportFix? {
	kinds := self.tokens.kinds
	final := self.last + 2 >= self.count() or kinds[self.last + 2] == TK_RPAREN
	previous_comma := self.at > 0 and kinds[self.at - 1] == TK_COMMA
	next_comma := self.last + 1 < self.count() and kinds[self.last + 1] == TK_COMMA

	if next_comma and not (final and previous_comma) {
		comma := self.last + 1
		var end = self.tok_end(comma)
		if (
			self.last + 2 < self.count()
			and not has_newline(
				self.source, self.tok_end(comma), self.tok_start(self.last + 2)
			)
		) {
			end = self.tok_start(self.last + 2)
		}
		return ImportFix(
			Span(
				self.item.file, self.tok_start(self.at).to_uint32() or 0,
				end.to_uint32() or 0
			),
			kept_comments(
				self.source, self.tok_end(self.last), self.tok_start(comma)
			),
		)
	}

	if previous_comma {
		comma := self.at - 1
		end := if next_comma {
			self.tok_end(self.last + 1)
		} else {
			self.tok_end(self.last)
		}
		return ImportFix(
			Span(
				self.item.file, self.tok_start(comma).to_uint32() or 0,
				end.to_uint32() or 0
			),
			kept_comments(
				self.source, self.tok_end(comma), self.tok_start(self.at)
			),
		)
	}

	return null
}

// The only binding of its statement: the whole statement goes, with the comments
// inside it.
fn Statement.whole() ImportFix {
	var end = self.tok_end(self.at)
	var comments = ""
	var previous = self.statement
	var i = 0

	while i < self.count() {
		if self.tok_start(i) < self.statement {
			i += 1
			continue
		}

		if has_comment(self.source, previous, self.tok_start(i)) {
			comments += self.source.slice(
				previous.to_uint64_wrapping(), self.tok_start(i).to_uint64_wrapping()
			)
		}
		previous = self.tok_end(i)

		if self.tokens.kinds[i] == TK_STRING {
			end = self.tok_end(i)
			break
		}

		i += 1
	}

	if comments.is_empty() { end = self.take_line(end) }
	return ImportFix(
		Span(self.item.file, self.statement.to_uint32() or 0, end.to_uint32() or 0),
		comments
	)
}

// Extends a deletion to the rest of its line when nothing else is on it.
fn Statement.take_line(end Int) Int {
	n := self.source.length()
	bytes := self.source.view_bytes()
	var first = end
	while first < n.to_int_wrapping() and bytes.get(first.to_uint64_wrapping()) != 10 {
		first += 1
	}
	if first < n.to_int_wrapping() and all_space(self.source, end, first) {
		return first + 1
	}
	if all_space(self.source, end, n.to_int_wrapping()) { return n.to_int_wrapping() }

	return end
}

// The edit that removes `item` from the statement, or null when its tokens do not
// show where.
export fn import_fix(source &String, item &ImportItem) ImportFix {
	lexed := lex(item.file, source)
	var tokens = TokenList([], [], [])

	// Line breaks are tokens here, and not where the comma rules were written.
	for i in 0..lexed.tokens.kinds.length().to_int_wrapping() {
		if lexed.tokens.kinds[i] == TK_NEWLINE { continue }

		tokens.kinds.append(lexed.tokens.kinds[i])
		tokens.starts.append(lexed.tokens.starts[i])
		tokens.ends.append(lexed.tokens.ends[i])
	}

	var st = Statement(source.clone(), tokens, item.clone(), 0, 0, 0)
	while st.at < st.count() and st.tok_start(st.at) != item.name { st.at += 1 }
	if st.at == st.count() { return no_fix() }

	// The statement is the last `import` before the binding.
	var i = st.at
	while i > 0 and st.tokens.kinds[i] != TK_IMPORT { i -= 1 }
	st.statement = st.tok_start(i)
	st.last = if item.aliased { st.at + 2 } else { st.at }
	if st.last >= st.count() { return no_fix() }

	if item.siblings == 1 and st.in_group() {
		span := st.group_removal(st.only_clause())
		if span == null { return no_fix() }

		return ImportFix(span, "")
	}

	return if item.siblings > 1 { st.among() or no_fix() } else { st.whole() }
}
