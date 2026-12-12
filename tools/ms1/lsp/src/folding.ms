// Folding ranges: every block from its opening line to its last code line, and the
// leading imports as one
// `imports` range. Port of `lsp_folding_ranges` in src/lsp/lsp_symbols.c.
import (
	TK_EOF, TK_IMPORT, TK_LPAREN, TK_NEWLINE, TK_RPAREN from "@syntax/token.ms",
	FTK_BLOCK_CLOSE, FTK_BLOCK_OPEN, build_fmt_tokens from "@tooling/fmt_text.ms",
)

// A range of lines (zero-based, both included).
export type Fold {
	start, end Int
	imports Bool = false
}

// Whether the last code on `line` is `{`: the line opens a block, whatever a trailing
// comment says.
fn line_opens_suite(line &String) Bool {
	bytes := line.view_bytes()
	var in_text = false
	var last = 0
	var i = 0

	while i < bytes.length().to_int_wrapping() {
		b := bytes.get(i.to_uint64_wrapping())

		if in_text {
			if b == 92 {
				i += 1
			} else if b == 34 {
				in_text = false
			}
		} else if b == 34 {
			in_text = true
			last = 34
		} else if (
			b == 47 and i + 1 < bytes.length().to_int_wrapping()
			and bytes.get((i + 1).to_uint64_wrapping()) == 47
		) {
			break
		} else if b != 32 and b != 9 and b != 13 {
			last = b.to_int()
		}

		i += 1
	}

	return last == 123
}

fn indent_columns(line &String) Int {
	bytes := line.view_bytes()
	var columns = 0

	for i in 0..bytes.length().to_int_wrapping() {
		b := bytes.get(i.to_uint64_wrapping())

		if b == 32 {
			columns += 1
		} else if b == 9 {
			columns += 4
		} else {
			break
		}
	}

	return columns
}

fn is_blank(line &String) Bool => line.trim().is_empty()

// Source that does not lex keeps forgiving folding by indentation.
fn fold_by_indentation(source &String) List[Fold] {
	lines := source.split("\n")
	var folds = List[Fold]()

	for start in 0..lines.length().to_int_wrapping() {
		if not line_opens_suite(lines[start]) { continue }

		level := indent_columns(lines[start])
		var end = start
		var next = start + 1

		while next < lines.length().to_int_wrapping() {
			if not is_blank(lines[next]) {
				if indent_columns(lines[next]) <= level { break }

				end = next
			}

			next += 1
		}

		if end > start { folds.append(Fold(start: start, end: end)) }
	}

	return folds
}

// The folding ranges of `source`, ordered by start and then end.
export fn folding_ranges(source &String) List[Fold] {
	lexed := build_fmt_tokens(source)
	var folds = List[Fold]()

	if not lexed.ok {
		folds = fold_by_indentation(source)
	} else {
		var starts = List[Int]()
		var last = 0
		var import_depth = 0
		var import_start = 0
		var import_end = 0
		var in_import = false
		var has_imports = false
		var imports_done = false

		for token in lexed.tokens {
			kind := token.kind
			line := token.line.to_int() - 1
			end_line := token.end_line.to_int() - 1
			if (
				not in_import and has_imports and kind != TK_IMPORT
				and kind != TK_NEWLINE
			) {
				imports_done = true
			}

			if kind == TK_IMPORT and starts.is_empty() and not imports_done {
				if not has_imports { import_start = line }
				has_imports = true
				in_import = true
			}

			if in_import {
				if kind == TK_LPAREN { import_depth += 1 }
				if kind == TK_RPAREN and import_depth > 0 { import_depth -= 1 }

				if kind == TK_NEWLINE and import_depth == 0 {
					in_import = false
				} else if kind != TK_NEWLINE {
					import_end = end_line
				}
			}

			if kind == FTK_BLOCK_OPEN {
				starts.append(line)
			} else if kind == FTK_BLOCK_CLOSE {
				if not starts.is_empty() {
					start := starts.pop() or 0
					if last > start {
						folds.append(Fold(start: start, end: last))
					}
				}
			} else if kind != TK_NEWLINE and kind != TK_EOF {
				last = end_line
			}
		}

		if has_imports and import_end > import_start {
			folds.append(Fold(start: import_start, end: import_end, imports: true))
		}
	}

	folds.sort(
		(
			a, b
		) => if a.start != b.start { a.start - b.start } else { a.end - b.end }
	)
	return folds
}
