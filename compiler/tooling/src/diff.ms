// Unified diff parsing and reverse application, for `ms map --view review --diff`
// (src/tooling/diff.c). Never runs git.

import BytesBuilder from "@std/bytes.ms"

// One `@@` hunk. Lines keep their one-character prefix: ' ' context, '+' added, '-'
// removed.
export type DiffHunk {
	old_start, old_len, new_start, new_len Int = 0
	lines List[String] = []
	old_no_newline, new_no_newline Bool = false
}

// The hunks of one file. An empty `old` marks an added file and an empty `new` a
// deleted one.
export type DiffFile {
	old, new String = ""
	hunks List[DiffHunk] = []
}

// The files of a diff, or why it cannot be read.
export type ParsedDiff {
	files List[DiffFile] = []
	error String = ""
}

// The path a file is known by: its new path, or the old one when deleted.
export fn diff_path(file DiffFile) String {
	return if file.new.is_empty() { file.old.clone() } else { file.new.clone() }
}

// Head-side line numbers the hunks changed; a removal belongs to the head line that
// follows it.
export fn diff_touched(file DiffFile) List[Int] {
	var out = List[Int]()

	for hunk in file.hunks {
		var line = hunk.new_start + (if hunk.new_len == 0 { 1 } else { 0 })

		for text in hunk.lines {
			first := text.slice(0, 1).clone()
			if first == "+" or first == "-" {
				out.append(line)
			}
			if first != "-" { line += 1 }
		}
	}

	return out
}

// The head lines a file adds.
export fn diff_added(file DiffFile) List[Int] {
	var out = List[Int]()

	for hunk in file.hunks {
		var line = hunk.new_start + (if hunk.new_len == 0 { 1 } else { 0 })

		for text in hunk.lines {
			first := text.slice(0, 1).clone()
			if first == "+" {
				out.append(line)
			}
			if first != "-" { line += 1 }
		}
	}

	return out
}

// A removed line's text and the head line it sat before.
export type DiffRemoval {
	line Int
	text String
}

export fn diff_removed(file DiffFile) List[DiffRemoval] {
	var out = List[DiffRemoval]()

	for hunk in file.hunks {
		var line = hunk.new_start + (if hunk.new_len == 0 { 1 } else { 0 })

		for text in hunk.lines {
			first := text.slice(0, 1).clone()
			if first == "-" {
				out.append(DiffRemoval(line, text.slice(1, text.length()).clone()))
			}
			if first != "-" { line += 1 }
		}
	}

	return out
}

// The lines of `text` split at `\n`, a final terminator ending the last line.
fn split_terminator(text String) List[String] {
	var lines = text.split("\n").clone()
	if not lines.is_empty() and lines[lines.length() - 1].is_empty() {
		lines.pop()
	}
	return lines
}

fn rest(line String, from Int) String => line.slice(from, line.length()).clone()

// A path with no text: a parsed path, or the reason it is malformed.
type PathParse {
	path, error String = ""
}

fn quoted_path(path String) PathParse {
	malformed := PathParse("", "malformed Git quoted path")
	bytes := path.view_bytes()
	if bytes.length() < 2 or bytes[0] != 34 or bytes[bytes.length() - 1] != 34 { return malformed }

	var out = BytesBuilder()
	var nul = false
	var i = 1

	while i < bytes.length() - 1 {
		b := bytes[i]
		if b == 34 { return malformed }

		if b != 92 {
			out.append(b)
			i += 1
			continue
		}

		i += 1
		if i >= bytes.length() - 1 { return malformed }

		e := bytes[i]
		var value = 0

		if e == 34 or e == 92 {
			value = e.to_int()
		} else if e == 97 {
			value = 7
		} else if e == 98 {
			value = 8
		} else if e == 116 {
			value = 9
		} else if e == 110 {
			value = 10
		} else if e == 118 {
			value = 11
		} else if e == 102 {
			value = 12
		} else if e == 114 {
			value = 13
		} else if e >= 48 and e <= 51 {
			if i + 2 >= bytes.length() - 1 { return malformed }

			d1 := bytes[i + 1]
			d2 := bytes[i + 2]
			if d1 < 48 or d1 > 55 or d2 < 48 or d2 > 55 { return malformed }

			value = (e - 48).to_int() * 64 + (d1 - 48).to_int() * 8 + (d2 - 48).to_int()
			i += 2
		} else {
			return malformed
		}

		// the first digit is 0 to 3, so `value` is at most \377 and fits a byte

		if value == 0 { nul = true }

		byte := value.to_uint8()
		if byte == null { return malformed }

		out.append(byte)
		i += 1
	}

	if nul { return PathParse("", "Git path contains a NUL byte") }

	path := out.build().decode_utf8()
	if path == null { return PathParse("", "Git path is not valid UTF-8") }

	return PathParse(path, "")
}

// The path of a `---` or `+++` header field.
fn header_path(field, prefix String, git Bool) PathParse {
	var path = field.clone()
	tab := field.index_of("\t")
	if tab != null {
		path = field.slice(0, tab).clone()
	}
	if not git { path = path.trim().clone() }
	if path == "/dev/null" { return PathParse() }
	if not git { return PathParse(path, "") }

	if path.starts_with("\"") {
		quoted := quoted_path(path)
		if not quoted.error.is_empty() { return quoted }

		path = quoted.path.clone()
	}

	other := if prefix.starts_with(
		"a"
	) { "b/" } else { "a/" }
	if path.starts_with(prefix) or path.starts_with(other) {
		return PathParse(rest(path, 2), "")
	}

	return PathParse(path, "")
}

// A non-renamed Git section repeats the same path with a/ and b/ prefixes: the shared
// path, or "".
fn git_section_path(fields String) String {
	half := fields.length() / 2
	old := fields.slice(0, half).clone()
	tail := rest(fields, half)
	if not tail.starts_with(" ") { return "" }

	a := header_path(old, "a/", true)
	b := header_path(rest(tail, 1), "b/", true)
	if a.path != b.path { return "" }

	return a.path.clone()
}

fn parse_number(text String) Int? {
	if text.is_empty() or text.length() > 17 { return null }

	for b in text.to_bytes().values() {
		if b < 48 or b > 57 { return null }
	}
	return text.parse_int()
}

// A hunk range `start` or `start,length`: its two numbers, or the reason it is
// malformed.
type Range {
	start, length Int = 0
	error String = ""
}

fn parse_range(range String) Range {
	comma := range.index_of(",")
	var first = range.clone()
	if comma != null {
		first = range.slice(0, comma).clone()
	}

	malformed := Range(0, 0, f"malformed hunk range \"{range}\"")
	start := parse_number(first)
	if start == null { return malformed }

	var length = 1

	if comma != null {
		second := parse_number(rest(range, comma + 1))
		if second == null { return malformed }

		length = second
	}

	if start == 0 and length != 0 { return malformed }

	return Range(start, length, "")
}

fn record_no_newline(var hunk DiffHunk, old_left, new_left Int) Bool {
	if hunk.lines.is_empty() { return false }

	last := hunk.lines[hunk.lines.length() - 1].slice(0, 1).clone()
	old := last != "+"
	new := last != "-"
	if (old and old_left != 0) or (new and new_left != 0) { return false }

	hunk.old_no_newline = hunk.old_no_newline or old
	hunk.new_no_newline = hunk.new_no_newline or new
	return true
}

// One hunk read from `lines` at `start`, and the index after it.
type HunkParse {
	hunk DiffHunk = DiffHunk()
	next Int = 0
	error String = ""
}

fn hunk_error(message String, line Int) HunkParse {
	return HunkParse(DiffHunk(), 0, f"diff line {line}: {message}")
}

fn parse_hunk(lines List[String], start Int) HunkParse {
	header := lines[start]
	body := rest(header, 3)
	end := body.index_of(" @@")
	if end == null { return hunk_error("malformed hunk header", start + 1) }

	ranges := body.slice(0, end).clone()
	space := ranges.index_of(" ")
	if (
		space == null
		or not ranges.starts_with("-")
		or ranges.slice(space + 1, space + 2) != "+"
	) {
		return hunk_error("malformed hunk header", start + 1)
	}

	old := parse_range(ranges.slice(1, space).clone())
	new := parse_range(rest(ranges, space + 2))
	if not old.error.is_empty() { return hunk_error(old.error, start + 1) }
	if not new.error.is_empty() { return hunk_error(new.error, start + 1) }

	var hunk = DiffHunk(old.start, old.length, new.start, new.length)
	var old_left = hunk.old_len
	var new_left = hunk.new_len
	var i = start + 1

	while i < lines.length() and (old_left > 0 or new_left > 0) {
		var line = lines[i].clone()

		if line.starts_with("\\") {
			if not record_no_newline(hunk, old_left, new_left) {
				return hunk_error(
					"no-newline marker is not after the final line of its side",
					i + 1,
				)
			}

			i += 1
			continue
		}

		if line.is_empty() { line = " " }

		first := line.slice(0, 1).clone()

		if first == " " {
			old_left -= 1
			new_left -= 1
		} else if first == "-" {
			old_left -= 1
		} else if first == "+" {
			new_left -= 1
		} else {
			return hunk_error("hunk ends before its declared length", i + 1)
		}

		hunk.lines.append(line)
		i += 1
	}

	if old_left != 0 or new_left != 0 {
		return hunk_error("hunk is shorter than its header declares", start + 1)
	}

	while i < lines.length() and lines[i].starts_with("\\") {
		if not record_no_newline(hunk, 0, 0) {
			return hunk_error(
				"no-newline marker is not after the final line of its side",
				i + 1,
			)
		}

		i += 1
	}

	while i < lines.length() and lines[i].is_empty() {
		i += 1
	}

	if i < lines.length() {
		line := lines[i]
		first := line.slice(0, 1).clone()
		marker := first == " " or first == "+" or first == "-"
		text_header := (
			line.starts_with("--- ")
			and i + 1 < lines.length()
			and lines[i + 1].starts_with("+++ ")
		)
		if line != "-- " and marker and not text_header {
			return hunk_error("hunk is longer than its header declares", i + 1)
		}
	}

	return HunkParse(hunk, i, "")
}

fn failed(message String) ParsedDiff => ParsedDiff([], message.clone())

// Reads a unified diff (git or plain `diff -u`).
export fn diff_parse(input String) ParsedDiff {
	source := input.replace("\r\n", "\n")
	lines := split_terminator(source)
	var files = List[DiffFile]()
	var have_current = false
	var git = false
	var git_header = ""
	var has_header = false
	var i = 0

	while i < lines.length() {
		line := lines[i]

		if line.starts_with("diff --git ") {
			git_header = rest(line, 11)
			has_header = true
			files.append(DiffFile())
			have_current = true
			git = true
		} else if line.starts_with("rename from ") or line.starts_with("rename to ") {
			return failed(
				"renamed files are not supported; produce the diff with git diff --no-renames"
			)
		} else if (
			line.starts_with("--- ")
			and i + 1 < lines.length()
			and lines[i + 1].starts_with("+++ ")
		) {
			if not have_current or not git {
				files.append(DiffFile())
				have_current = true
			}

			at := files.length() - 1
			if git and not files[at].hunks.is_empty() {
				return failed(
					f"diff line {i + 1}: multiple text headers in one Git file section"
				)
			}

			old := header_path(rest(line, 4), "a/", git)
			if not old.error.is_empty() {
				return failed(f"diff line {i + 1}: {old.error}")
			}

			new := header_path(rest(lines[i + 1], 4), "b/", git)
			if not new.error.is_empty() {
				return failed(f"diff line {i + 2}: {new.error}")
			}

			files[at].old = old.path.clone()
			files[at].new = new.path.clone()

			if (
				not git
				and files[at].old.starts_with("a/")
				and files[at].new.starts_with("b/")
				and rest(files[at].old, 2) == rest(files[at].new, 2)
			) {
				files[at].old = rest(files[at].old, 2)
				files[at].new = rest(files[at].new, 2)
			}

			i += 1
		} else if line.starts_with("@@ ") {
			if not have_current {
				return failed(f"diff line {i + 1}: hunk before any file header")
			}

			parsed := parse_hunk(lines, i)
			if not parsed.error.is_empty() { return failed(parsed.error) }

			files[files.length() - 1].hunks.append(parsed.hunk.clone())
			i = parsed.next
			continue
		} else if (
			git
			and have_current
			and (
				line.starts_with("old mode ")
				or line.starts_with("new mode ")
				or line.starts_with("new file mode ")
				or line.starts_with("deleted file mode ")
				or line.starts_with("Binary files ")
				or line == "GIT binary patch"
			)
		) {
			if line.starts_with("Binary files ") or line == "GIT binary patch" {
				return failed(
					"binary diff cannot reconstruct the base; produce a text diff with git diff --text --no-renames"
				)
			}

			at := files.length() - 1

			if files[at].old.is_empty() and files[at].new.is_empty() and has_header {
				path := git_section_path(git_header)

				if not path.is_empty() {
					has_header = false
					files[at].old = path.clone()
					files[at].new = path.clone()
				}
			}

			if line.starts_with("new file mode ") {
				files[at].old = ""
			} else if line.starts_with("deleted file mode ") {
				files[at].new = ""
			}
		}

		i += 1
	}

	if files.is_empty() and not source.trim().is_empty() {
		return failed("input is not a unified diff; pipe in git diff --no-renames")
	}

	for file in files {
		if file.old.is_empty() and file.new.is_empty() {
			return failed("diff has a file header with no paths")
		}
		if not file.old.is_empty() and not file.new.is_empty() and file.old != file.new {
			return failed(
				f"renamed files are not supported ({file.old} -> {file.new}); produce the diff with git diff --no-renames"
			)
		}
	}

	return ParsedDiff(files, "")
}

// The base file, or why the diff does not describe the head.
export type BaseFile {
	text, error String = ""
}

fn same(a, b String) Bool => a.trim_end() == b.trim_end()

fn base_error(message String) BaseFile => BaseFile("", message.clone())

// The base file from the head file and the hunks.
export fn diff_reverse_apply(head String, hunks List[DiffHunk]) BaseFile {
	source := split_terminator(head)
	head_newline := head.ends_with("\n")
	var trailing_newline = head_newline
	var has_old_eof = false
	var old_eof = 0
	var out = List[String]()
	var position = 0

	for hunk in hunks {
		index := if hunk.new_len == 0 { hunk.new_start } else { hunk.new_start - 1 }
		if index < position or index > source.length() {
			return base_error(
				f"hunks overlap or fall outside the file at line {hunk.new_start}"
			)
		}

		var at = index
		for k in position..at {
			out.append(source[k].clone())
		}
		if hunk.old_start - (if hunk.old_len > 0 { 1 } else { 0 }) != out.length() {
			return base_error(
				f"old hunk position {hunk.old_start} does not match the reconstructed base"
			)
		}

		for line in hunk.lines {
			body := rest(line, 1)
			first := line.slice(0, 1).clone()

			if first == "-" {
				out.append(body)
				continue
			}

			if at >= source.length() or not same(source[at], body) {
				return base_error(f"line {at + 1} does not match the diff")
			}

			if first == " " { out.append(source[at].clone()) }
			at += 1
		}

		if has_old_eof and old_eof != out.length() {
			return base_error(
				"no-newline marker appears before the end of the base file"
			)
		}

		if hunk.old_no_newline {
			has_old_eof = true
			old_eof = out.length()
		}

		if hunk.new_no_newline and at != source.length() {
			return base_error("no-newline marker appears before the end of the file")
		}

		if at == source.length() {
			if hunk.new_len > 0 and hunk.new_no_newline == head_newline {
				return base_error("final newline does not match the diff")
			}

			trailing_newline = not has_old_eof
		}

		position = at
	}

	for k in position..source.length() {
		out.append(source[k].clone())
	}
	if has_old_eof and old_eof != out.length() {
		return base_error("no-newline marker appears before the end of the base file")
	}

	joined := out.join("\n")
	return BaseFile(
		if not out.is_empty() and trailing_newline { f"{joined}\n" } else { joined },
		"",
	)
}
