// The doc comments of a declaration: the `//` lines and block comments directly above
// it, or a trailing `//` on its line (src/tooling/doc_comment.c).
import (
	SourceLines, line_of_offset, source_lines from "./effect_directives.ms",
	fmt_slice, indent_columns from "./fmt_text.ms",
)

ANY_INDENT Int := -1

fn strip_cr(line &String) String {
	if line.ends_with("\r") {
		return fmt_slice(line, 0, (line.length() - 1).to_int_wrapping())
	}
	return line.clone()
}

fn drop_prefix(
	text &String, n Int
) String => fmt_slice(text, n, text.length().to_int_wrapping())

// The text of a block comment given as whole lines (top to bottom): markers removed,
// the common indentation of the interior lines removed, and the blank lines next to the
// markers dropped.
fn block_text(lines &List[String]) String {
	count := lines.length()
	first0 := lines[0].trim_start()
	first := if first0.starts_with("/*") { drop_prefix(first0, 2) } else { "" }
	last0 := strip_cr(lines[count - 1].trim_end())
	last := if last0.ends_with("*/") {
		fmt_slice(last0, 0, (last0.length() - 2).to_int_wrapping())
	} else {
		last0.clone()
	}

	if count == 1 {
		one := if first.ends_with("*/") {
			fmt_slice(first, 0, (first.length() - 2).to_int_wrapping())
		} else {
			first.clone()
		}
		return one.trim().clone()
	}

	var rows = List[String]()
	rows.append(first.trim_end().clone())
	for i in 1..count - 1 {
		rows.append(lines[i].trim_end().clone())
	}
	rows.append(last.trim_end().clone())

	var common = -1

	for i in 1..rows.length().to_int_wrapping() {
		if rows[i].trim().is_empty() { continue }

		lead := rows[i].to_bytes().length() - rows[i].trim_start().to_bytes().length()
		if common < 0 or lead.to_int_wrapping() < common {
			common = lead.to_int_wrapping()
		}
	}

	if common < 0 { common = 0 }

	var cut = List[String]()

	for i in 0..rows.length().to_int_wrapping() {
		if i == 0 {
			cut.append(rows[i].trim_start().clone())
		} else if common <= rows[i].to_bytes().length().to_int_wrapping() {
			cut.append(drop_prefix(rows[i], common))
		} else {
			cut.append("")
		}
	}

	var from = 0
	var to = cut.length()
	while from < to.to_int_wrapping() and cut[from].trim().is_empty() {
		from += 1
	}
	while to.to_int_wrapping() > from and cut[to - 1].trim().is_empty() {
		to -= 1
	}
	return (from..to.to_int_wrapping()).map(i => cut[i].clone()).join("\n")
}

// The comment block directly above line `line` (0-based) of `lines`; a nonnegative
// `indent` keeps only comments at that indentation.
fn comments_above(lines &List[String], line, indent Int) String {
	var blocks = List[String]()
	var j = line - 1

	while j >= 0 {
		text_line := strip_cr(lines[j])
		if indent != ANY_INDENT and indent_columns(text_line) != indent { break }

		text := text_line.trim()

		if text.starts_with("// ms:") {
			j -= 1
		} else if text.starts_with("//") {
			var comment = drop_prefix(text, 2)
			if comment.starts_with(" ") { comment = drop_prefix(comment, 1) }
			blocks.append(comment.trim_end().clone())
			j -= 1
		} else if text.ends_with("*/") {
			var open = j
			while open >= 0 and not lines[open].trim_start().starts_with("/*") {
				open -= 1
			}
			if (
				open < 0
				or (indent != ANY_INDENT and indent_columns(lines[open]) != indent)
			) {
				break
			}

			blocks.append(block_text((open..j + 1).map(i => lines[i].clone())))
			j = open - 1
		} else {
			break
		}
	}

	return blocks.reversed().join("\n")
}

// The end of the text literal that opens at `start` of `line` (a quote, or `f"`), or 0
// when it never closes.
fn quoted_end(line &String, start Int) Int {
	bs := line.view_bytes()
	var i = start
	if bs[i] == 102 { i += 1 }
	i += 1

	while i < bs.length().to_int_wrapping() {
		if bs[i] == 92 {
			i += 2
			continue
		}

		if bs[i] == 34 { return i + 1 }

		i += 1
	}

	return 0
}

fn is_word_byte(b UInt8) Bool => (
	(b >= 48 and b <= 57) or (b >= 97 and b <= 122) or (b >= 65 and b <= 90) or b == 95
)

// The `//` comment that follows code on `line`; text literals on the line are skipped.
fn trailing_comment(line_text &String) String {
	line := strip_cr(line_text)
	bs := line.view_bytes()
	var i = 0

	while i < bs.length().to_int_wrapping() {
		if bs[i] == 34 {
			formatted := (
				i > 0 and bs[i - 1] == 102 and (i == 1 or not is_word_byte(bs[i - 2]))
			)
			close := quoted_end(line, if formatted { i - 1 } else { i })
			if close == 0 { return "" }

			i = close
			continue
		}

		if bs[i] == 47 and i + 1 < bs.length().to_int_wrapping() and bs[i + 1] == 47 {
			if fmt_slice(line, 0, i).trim().is_empty() { return "" }

			var rest = drop_prefix(line, i + 2)
			if rest.starts_with(" ") { rest = drop_prefix(rest, 1) }
			return rest.trim_end().clone()
		}

		i += 1
	}

	return ""
}

fn words_among(prefix &String, words &List[String]) Bool {
	for word in prefix.split(" ") {
		w := word.trim()
		if not w.is_empty() and not words.contains(w) { return false }
	}

	return true
}

// The 0-based line of byte `offset`, and the offset where that line starts.
fn position_in(lines &SourceLines, offset Int) Int => line_of_offset(lines, offset) - 1

// The comment text above the declaration containing `offset`, or empty.
export fn leading_comment_in(lines &SourceLines, offset Int) String {
	if offset > lines.length { return "" }

	line := position_in(lines, offset)
	line_start := lines.starts[line]
	own_line := fmt_slice(lines.texts[line], 0, offset - line_start)
	prefix := own_line.trim()

	// Names of cases and operations follow their keyword; inline payload fields do not
	// begin a declaration line. A receiver method's name follows its receiver:
	// `fn Type.name`, `fn var Type[T].name`.
	receiver_method := prefix.starts_with("fn ") and prefix.ends_with(".")
	lead := (
		words_among(prefix, ["export", "opaque", "extern"]) or prefix == "fn"
		or prefix == "var fn" or prefix == "move fn" or prefix == "hold fn"
		or prefix == "case"
	)
	if not lead and not receiver_method { return "" }

	above := comments_above(lines.texts, line, indent_columns(own_line))
	if not above.is_empty() { return above }

	return trailing_comment(lines.texts[line])
}

// The names on `// ms: effect NAME` lines in the comment block directly above the
// declaration at `offset`.
export fn declared_effects_in(lines &SourceLines, offset Int) List[String] {
	if offset > lines.length { return [] }

	var found = List[String]()
	var j = position_in(lines, offset) - 1

	while j >= 0 {
		line := strip_cr(lines.texts[j]).trim_start()
		if not line.starts_with("//") { break }

		if line.starts_with("// ms: effect ") {
			found.append(drop_prefix(line, 14).trim().clone())
		}
		j -= 1
	}

	return found.reversed()
}

// The documentation of the declaration that starts at `offset` (on `line`, 1-based):
// the comment block directly above its line at any indentation, else its trailing
// comment; trimmed.
export fn declaration_comment_in(lines &SourceLines, offset, line Int) String {
	if line <= 1 or offset > lines.length { return "" }

	at_line := position_in(lines, offset)

	// A name inside a parameter or type-parameter list written on the declaration's own
	// line belongs to that list; the comment above the line documents the declaration,
	// not the parameter.
	var depth = 0
	before := fmt_slice(lines.texts[at_line], 0, offset - lines.starts[at_line])

	for ch in before.chars() {
		if ch == "(" or ch == "[" { depth += 1 }
		if ch == ")" or ch == "]" { depth -= 1 }
	}

	if depth > 0 { return "" }

	above := comments_above(lines.texts, at_line, ANY_INDENT)
	docs := if above.is_empty() { trailing_comment(lines.texts[at_line]) } else { above }
	return docs.trim().clone()
}

// The same, for code that reads one declaration of `source`; a loop over a file's
// declarations splits it once with `source_lines` and calls the `_in` forms.
export fn leading_comment(source &String, offset Int) String => leading_comment_in(
	source_lines(source), offset
)

export fn declared_effects(
	source &String, offset Int
) List[String] => declared_effects_in(source_lines(source), offset)

export fn declaration_comment(
	source &String, offset, line Int
) String => declaration_comment_in(source_lines(source), offset, line)
