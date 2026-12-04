// Editor recovery parser: splits a failing file at top-level declaration roots and
// retries each broken declaration with offending statements blanked or trimmed.
// Direct port of src/compiler/syntax/partial.c, partial_lines.c, and partial_recover.c.
import (
	Bytes from "@std/bytes.ms",

	Ast, ast_new from "./ast.ms",
	lex_continuations, lex_ends_open from "./lexer.ms",
	Diagnostic from "./span.ms",
)

MAX_ATTEMPTS Int := 8
MAX_TRIMS Int := 3

type LineSlice {
	start, end Int
}

type Probe {
	start, end Int
	failed Bool
	error Diagnostic?
}

type Split {
	source String
	lines List[LineSlice]
	continuations List[Bool]
	starts List[Int]
	probes List[Probe]
	attempted_start, continuation_end, last_start_index Int
}

type RecoveryOutcome {
	ok Bool
	text String
	issues List[Diagnostic]
}

fn is_ascii_space(b UInt8) Bool {
	return b == 32 or b == 9 or b == 10 or b == 13
}

fn is_ascii_digit(b UInt8) Bool => b >= 48 and b <= 57

fn is_ascii_ident_start(b UInt8) Bool {
	return (b >= 65 and b <= 90) or (b >= 97 and b <= 122) or b == 95
}

fn is_ascii_ident(b UInt8) Bool {
	return is_ascii_ident_start(b) or is_ascii_digit(b)
}

fn split_lines(source String) List[LineSlice] {
	bytes := source.view_bytes()
	n := bytes.length()
	var out = List[LineSlice]()
	var start = 0

	for i in 0..n {
		if bytes.get(i) == 10 {
			out.append(LineSlice(start, i + 1))
			start = i + 1
		}
	}

	if start < n { out.append(LineSlice(start, n)) }
	return out
}

fn trim_start_off(bytes Bytes, start, end Int) Int {
	var at = start
	while at < end and is_ascii_space(bytes.get(at)) { at += 1 }
	return at
}

fn trim_end_off(bytes Bytes, start, end Int) Int {
	var hi = end
	while hi > start and is_ascii_space(bytes.get(hi - 1)) { hi -= 1 }
	return hi
}

fn leading_space(line String) Int {
	bytes := line.view_bytes()
	var at = 0
	while at < bytes.length() and (bytes.get(at) == 32 or bytes.get(at) == 9) {
		at += 1
	}
	return at
}

fn is_blank_line_text(line String) Bool {
	bytes := line.view_bytes()
	lo := trim_start_off(bytes, 0, bytes.length())
	return lo >= bytes.length()
}

fn starts_with_bytes(bytes Bytes, start, end Int, word String) Bool {
	wb := word.view_bytes()
	if end - start < wb.length() { return false }

	for i in 0..wb.length() {
		if bytes.get(start + i) != wb.get(i) { return false }
	}
	return true
}

// Returns the offset after `keyword` when it ends at a word boundary, or -1.
fn after_keyword(bytes Bytes, start, end Int, keyword String) Int {
	if not starts_with_bytes(bytes, start, end, keyword) { return -1 }

	next := start + keyword.length()
	if next < end and is_ascii_ident(bytes.get(next)) { return -1 }

	return next
}

fn ident_length(bytes Bytes, start, end Int) Int {
	var at = start
	while at < end and is_ascii_ident(bytes.get(at)) { at += 1 }
	return at - start
}

fn is_candidate_line(bytes Bytes, start, end Int) Bool {
	if start >= end { return false }

	b0 := bytes.get(start)
	if b0 == 32 or b0 == 9 { return false }

	lo := trim_start_off(bytes, start, end)
	hi := trim_end_off(bytes, lo, end)
	if lo >= hi { return false }

	return not starts_with_bytes(bytes, lo, hi, "//")
}

fn constant_start(bytes Bytes, start, end Int) Bool {
	name_len := ident_length(bytes, start, end)
	if name_len == 0 or is_ascii_digit(bytes.get(start)) { return false }

	rest := trim_start_off(bytes, start + name_len, end)
	return starts_with_bytes(bytes, rest, end, ":=")
}

fn function_start(bytes Bytes, start, end Int) Bool {
	after_fn := after_keyword(bytes, start, end, "fn")
	if after_fn < 0 { return false }

	rest := trim_start_off(bytes, after_fn, end)
	if rest >= end or not is_ascii_ident_start(bytes.get(rest)) { return false }

	name_len := ident_length(bytes, rest, end)
	after := trim_start_off(bytes, rest + name_len, end)
	if after >= end { return false }

	c := bytes.get(after)
	return c == 40 or c == 91
}

fn opaque_start(bytes Bytes, start, end Int) Bool {
	after_op := after_keyword(bytes, start, end, "opaque")
	if after_op < 0 { return false }

	rest := trim_start_off(bytes, after_op, end)
	return (
		after_keyword(bytes, rest, end, "type") >= 0
		or after_keyword(bytes, rest, end, "enum") >= 0
	)
}

fn root_start(bytes Bytes, start, end Int) Bool {
	if after_keyword(bytes, start, end, "import") >= 0 { return true }
	if after_keyword(bytes, start, end, "export") >= 0 { return true }
	if after_keyword(bytes, start, end, "extern") >= 0 { return true }
	if after_keyword(bytes, start, end, "type") >= 0 { return true }
	if after_keyword(bytes, start, end, "enum") >= 0 { return true }
	if after_keyword(bytes, start, end, "interface") >= 0 { return true }
	if after_keyword(bytes, start, end, "test") >= 0 { return true }
	if constant_start(bytes, start, end) { return true }
	if function_start(bytes, start, end) { return true }
	if opaque_start(bytes, start, end) { return true }

	after_bench := after_keyword(bytes, start, end, "bench")

	if after_bench >= 0 {
		rest := trim_start_off(bytes, after_bench, end)
		return rest < end and bytes.get(rest) == 34
	}

	return false
}

fn is_declaration_line(bytes Bytes, start, end Int) Bool {
	if not is_candidate_line(bytes, start, end) { return false }

	lo := trim_start_off(bytes, start, end)
	hi := trim_end_off(bytes, lo, end)
	return root_start(bytes, lo, hi)
}

fn contains_closer(bytes Bytes, start, end Int) Bool {
	for i in start..end {
		c := bytes.get(i)
		if c == 41 or c == 93 or c == 125 { return true }
	}

	return false
}

fn single_root(ast Ast) Bool {
	if ast.decls.is_empty() { return false }

	first_start := ast.spans[ast.decls[0].to_int()].start
	for d in ast.decls {
		if ast.spans[d.to_int()].start != first_start { return false }
	}
	return true
}

fn find_probe_index(probes List[Probe], start Int) Int {
	for i in 0..probes.length() {
		if probes[i].start == start { return i }
	}
	return -1
}

fn var Split.record_probe(move probe Probe) Void {
	idx := find_probe_index(self.probes, probe.start)

	if idx >= 0 {
		self.probes[idx] = probe
	} else {
		self.probes.append(probe)
	}
}

fn var Split.probe_root(
	file UInt32,
	index,
	offset Int,
	parse_chunk fn(UInt32, String, Int, Int) Ast
) Void {
	bytes := self.source.view_bytes()
	var start = self.starts[self.starts.length() - 1]
	if not root_start(bytes, start, bytes.length()) { return }

	var end = offset

	for next in index..self.lines.length() {
		ln := self.lines[next]
		if not self.continuations[next] and root_start(bytes, ln.start, ln.end) {
			break
		}

		end += ln.end - ln.start
	}

	var start_line = self.last_start_index

	if self.starts.length() == 1 {
		start = 0
		start_line = 0
	}

	if not contains_closer(bytes, offset, end) { return }

	chunk := self.source.slice(start, end)
	parsed := parse_chunk(file, chunk, start, start_line + 1)
	ok := parsed.diags.is_empty()
	single := ok and single_root(parsed)
	err Diagnostic? := if ok { null } else { parsed.diags[0].clone() }
	if not ok or single {
		self.record_probe(Probe(start, end, not ok, err))
	}
	if single {
		self.continuation_end = end
	}
}

fn var Split.find_starts(
	file UInt32,
	parse_chunk fn(UInt32, String, Int, Int) Ast
) Void {
	bytes := self.source.view_bytes().clone()
	var offset = 0

	for index in 0..self.lines.length() {
		ln := self.lines[index]
		line_len := ln.end - ln.start

		if (
			offset < self.continuation_end
			or self.continuations[index]
			or not is_candidate_line(bytes, ln.start, ln.end)
		) {
			offset += line_len
			continue
		}

		if (
			not is_declaration_line(bytes, ln.start, ln.end)
			and not self.starts.is_empty()
		) {
			last := self.starts[self.starts.length() - 1]

			if lex_ends_open(self.source.slice(last, offset)) {
				if self.attempted_start != last {
					self.attempted_start = last
					self.probe_root(file, index, offset, parse_chunk)
				}

				offset += line_len
				continue
			}
		}

		self.starts.append(offset)
		self.last_start_index = index
		offset += line_len
	}
}

fn count_newlines(bytes Bytes, start, end Int) Int {
	var count = 0
	for i in start..end {
		if bytes.get(i) == 10 { count += 1 }
	}
	return count
}

fn blank_line_text(line String) String {
	bytes := line.view_bytes()
	var spaces = 0
	var tail_start = bytes.length()

	for i in 0..bytes.length() {
		b := bytes.get(i)

		if b == 13 or b == 10 {
			tail_start = i
			break
		}

		spaces += 1
	}

	var parts = (0..spaces).map(_i => " ")
	if tail_start < bytes.length() {
		parts.append(line.slice(tail_start, bytes.length()))
	}
	return parts.join("")
}

fn blank_chunk_text(chunk String) String {
	lines := split_lines(chunk)
	out := lines.map(ln => blank_line_text(chunk.slice(ln.start, ln.end)))
	return out.join("")
}

fn is_dangling(c UInt8) Bool {
	return (
		c == 46
		or c == 63
		or c == 43
		or c == 45
		or c == 42
		or c == 47
		or c == 37
		or c == 60
		or c == 62
		or c == 61
		or c == 33
		or c == 44
		or c == 124
		or c == 32
	)
}

fn without_trailing_word(bytes Bytes, length Int) Int {
	if (
		length > 3
		and bytes.get(length - 4) == 32
		and starts_with_bytes(bytes, length - 3, length, "and")
	) {
		return length - 3
	}
	if (
		length > 2
		and bytes.get(length - 3) == 32
		and starts_with_bytes(bytes, length - 2, length, "or")
	) {
		return length - 2
	}
	if (
		length > 3
		and bytes.get(length - 4) == 32
		and starts_with_bytes(bytes, length - 3, length, "not")
	) {
		return length - 3
	}

	return length
}

fn padded_line(line String, code_len, width Int) String {
	var parts = [line.slice(0, code_len)]
	for _i in code_len..width { parts.append(" ") }
	if width < line.length() {
		parts.append(line.slice(width, line.length()))
	}
	return parts.join("")
}

fn trim_dangling(
	file UInt32,
	lines List[String],
	at Int,
	parse_chunk fn(UInt32, String, Int, Int) Ast
) String? {
	line := lines[at]
	bytes := line.view_bytes()
	var width = bytes.length()
	while width > 0 and (bytes.get(width - 1) == 10 or bytes.get(width - 1) == 13) {
		width -= 1
	}

	var length = trim_end_off(bytes, 0, width)

	for i in 0..length {
		c := bytes.get(i)
		if c == 34 or (c == 47 and i + 1 < length and bytes.get(i + 1) == 47) {
			return null
		}
	}

	for _attempt in 0..MAX_TRIMS {
		var kept = length
		while kept > 0 and is_dangling(bytes.get(kept - 1)) { kept -= 1 }
		kept = without_trailing_word(bytes, kept)
		if kept == length { return null }

		lo := trim_start_off(bytes, 0, kept)
		hi := trim_end_off(bytes, lo, kept)
		if lo >= hi { return null }

		length = trim_end_off(bytes, 0, kept)

		var trial = lines.clone()
		trial[at] = padded_line(line, length, width)

		text := trial.join("")
		parsed := parse_chunk(file, text, 0, 1)
		if parsed.diags.is_empty() { return text }
	}

	return null
}

fn opener_line_in_message(msg String) Int {
	opened := msg.index_of("opened at line ")
	if opened == null { return 0 }

	digits := msg.slice(opened + 15, msg.length())
	stop := digits.index_of(":") or digits.length()
	return digits.slice(0, stop).parse_int() or 0
}

fn diag_line_in_chunk(chunk_line_starts List[Int], base_offset Int, d Diagnostic) Int {
	rel := d.span.start.to_int() - base_offset
	var n = 0
	while n < chunk_line_starts.length() and chunk_line_starts[n] <= rel {
		n += 1
	}
	return if n == 0 { 1 } else { n }
}

fn offending_line(
	lines List[String],
	chunk_line_starts List[Int],
	issue Diagnostic,
	base_offset,
	base_line,
	attempt Int,
) Int {
	var line = diag_line_in_chunk(chunk_line_starts, base_offset, issue)
	opened_abs := opener_line_in_message(issue.message)
	opened := if opened_abs > base_line { opened_abs - base_line } else { 0 }
	if opened > 0 and attempt == 0 {
		line = opened
	}

	if attempt == 0 and issue.message.starts_with("text line is indented less") {
		while line > 1 and line <= lines.length() {
			ln := lines[line - 1]
			bytes := ln.view_bytes()
			hi := trim_end_off(bytes, 0, bytes.length())
			if hi >= 3 and starts_with_bytes(bytes, hi - 3, hi, "\"\"\"") {
				break
			}

			line -= 1
		}
	}

	return line
}

fn is_single_statement(lines List[String], at, indent Int) Bool {
	for i in (at + 1)..lines.length() {
		if not is_blank_line_text(lines[i]) {
			return leading_space(lines[i]) <= indent
		}
	}
	return true
}

fn blank_statement(var lines List[String], at, indent Int) Void {
	for i in at..lines.length() {
		if (
			i > at
			and not is_blank_line_text(lines[i])
			and leading_space(lines[i]) <= indent
		) {
			return
		}

		lines[i] = blank_line_text(lines[i])
	}
}

fn stand_in_line(line String, indent Int) String? {
	bytes := line.view_bytes()
	var room = bytes.length()
	while room > 0 and (bytes.get(room - 1) == 10 or bytes.get(room - 1) == 13) {
		room -= 1
	}
	if room < indent + 3 { return null }

	return line.slice(0, indent) + "..." + line.slice(indent + 3, bytes.length())
}

fn recover_statements(
	file UInt32,
	chunk String,
	base_offset,
	base_line Int,
	first Diagnostic,
	parse_chunk fn(UInt32, String, Int, Int) Ast
) RecoveryOutcome {
	slices := split_lines(chunk)
	var lines = List[String]()
	var line_starts = List[Int]()

	for sl in slices {
		line_starts.append(sl.start)
		lines.append(chunk.slice(sl.start, sl.end))
	}

	var issues = List[Diagnostic]()
	var issue = first.clone()

	for attempt in 0..MAX_ATTEMPTS {
		line := offending_line(
			lines,
			line_starts,
			issue,
			base_offset,
			base_line,
			attempt,
		)
		if line < 2 or line > lines.length() {
			return RecoveryOutcome(false, "", issues)
		}

		issues.append(issue.clone())

		at := line - 1
		indent := leading_space(lines[at])
		if is_blank_line_text(lines[at]) or indent == 0 {
			return RecoveryOutcome(false, "", issues)
		}

		if is_single_statement(lines, at, indent) {
			trimmed := trim_dangling(file, lines, at, parse_chunk)
			if trimmed != null {
				return RecoveryOutcome(true, trimmed, issues)
			}
		}

		blank_statement(lines, at, indent)

		joined := lines.join("")
		parsed := parse_chunk(file, joined, base_offset, base_line + 1)
		if parsed.diags.is_empty() {
			return RecoveryOutcome(true, joined, issues)
		}

		err := parsed.diags[0].clone()

		if err.message.starts_with("a block cannot be empty") {
			stood := stand_in_line(lines[at], indent)

			if stood != null {
				lines[at] = stood

				again_text := lines.join("")
				again := parse_chunk(file, again_text, base_offset, base_line + 1)
				if again.diags.is_empty() {
					return RecoveryOutcome(true, again_text, issues)
				}
			}
		}

		issue = err
	}

	return RecoveryOutcome(false, "", issues)
}

fn sort_diags_by_start(var diags List[Diagnostic]) Void {
	n := diags.length()
	var i = 1

	while i < n {
		cur := diags[i].clone()
		var j = i

		while j > 0 and diags[j - 1].span.start > cur.span.start {
			diags[j] = diags[j - 1].clone()
			j -= 1
		}

		diags[j] = cur
		i += 1
	}
}

export fn parse_partial(
	file UInt32,
	source String,
	first Diagnostic,
	parse_chunk fn(UInt32, String, Int, Int) Ast
) Ast {
	bytes := source.view_bytes()
	lines := split_lines(source)
	roots := lines.map(ln => is_declaration_line(bytes, ln.start, ln.end))
	continuations := lex_continuations(source, roots)
	var split = Split(
		source: source.clone(),
		lines: lines,
		continuations: continuations,
		starts: [],
		probes: [],
		attempted_start: -1,
		continuation_end: 0,
		last_start_index: 0,
	)
	split.find_starts(file, parse_chunk)

	if split.starts.is_empty() {
		var ast = ast_new()
		ast.diags.append(first.clone())
		return ast
	}

	split.starts[0] = 0
	split.starts.append(source.length())

	var diags = List[Diagnostic]()
	var recovered_parts = List[String]()
	var previous = 0
	var line_offset = 0
	var i = 0

	while i + 1 < split.starts.length() {
		start := split.starts[i]
		end := split.starts[i + 1]
		line_offset += count_newlines(bytes, previous, start)
		previous = start

		chunk := source.slice(start, end)
		var failed = false
		var err = first.clone()
		probe_idx := find_probe_index(split.probes, start)

		if probe_idx >= 0 and split.probes[probe_idx].end == end {
			failed = split.probes[probe_idx].failed

			perr := split.probes[probe_idx].error
			if perr != null { err = perr.clone() }
			split.probes[probe_idx].start = -1
		} else {
			parsed := parse_chunk(file, chunk, start, line_offset + 1)

			if not parsed.diags.is_empty() {
				failed = true
				err = parsed.diags[0].clone()
			}
		}

		if not failed {
			recovered_parts.append(chunk)
		} else {
			rec := recover_statements(file, chunk, start, line_offset, err, parse_chunk)

			if not rec.ok {
				diags.append(err)
				recovered_parts.append(blank_chunk_text(chunk))
			} else {
				var issues = rec.issues
				sort_diags_by_start(issues)
				diags.extend(issues)
				recovered_parts.append(rec.text)
			}
		}

		i += 1
	}

	recovered_source := recovered_parts.join("")
	var ast = parse_chunk(file, recovered_source, 0, 1)
	ast.diags = diags
	return ast
}
