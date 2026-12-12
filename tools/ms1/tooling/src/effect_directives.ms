// `// ms:` directives in comment lines (src/compiler/check/effects_directives.c):
// `// ms: effect NAME` declares an effect a function performs, `// ms: allow_effect
// PATTERN` permits effects a function (or, in a file's header comment,
// every function of the file) may reach, and `// ms: words NUMBER TEXT` words a runtime
// status. A pattern is
// `*`, a prefix `a.b.*`, a last segment `*.write`, or an exact name.

// A malformed or unknown `// ms:` line: the offset its line starts at and its text.
export type BadDirective {
	offset UInt32
	text String
}

export type Directives {
	declared, allow, words List[String] = []
	bad List[BadDirective] = []
	// An absent scope is distinct from an empty one.
	has_allow Bool = false
}

// The source lines without their line ends, and the offset each starts at.
export type SourceLines {
	texts List[String]
	starts List[Int]
	// The bytes of the whole source.
	length Int
}

export fn source_lines(source &String) SourceLines {
	var texts = List[String]()
	var starts = List[Int]()
	var at = 0

	for line in source.split("\n") {
		starts.append(at)
		at += (line.length() + 1).to_int_wrapping()
		texts.append(
			if line.ends_with("\r") {
				line.slice(0, line.length() - 1).clone()
			} else {
				line.clone()
			}
		)
	}

	return SourceLines(texts, starts, source.length().to_int_wrapping())
}

// The 1-based line of `offset`.
export fn line_of_offset(lines &SourceLines, offset Int) Int {
	var low = 0
	var high = lines.starts.length()

	while low < high.to_int_wrapping() {
		middle := low + (high.to_int_wrapping() - low) / 2

		if lines.starts[middle] <= offset {
			low = middle + 1
		} else {
			high = middle.to_uint64_wrapping()
		}
	}

	return low
}

fn known_internal(rest &String) Bool {
	return (
		rest == "data" or rest == "clonable" or rest.starts_with("status ")
		or rest.starts_with("words ")
	)
}

fn after(text, prefix &String) String {
	return text.slice(prefix.length(), text.length()).clone().trim().clone()
}

// Records the directive on one comment line, if it is one.
fn read_line(var found &Directives, line &String, offset Int) Void {
	text := line.trim().clone()
	if not text.starts_with("// ms:") { return }

	rest := after(text, "// ms:")

	if rest.starts_with("allow_effect ") {
		arg := after(rest, "allow_effect ")

		if arg.is_empty() {
			found.bad.append(BadDirective(offset.to_uint32() or 0, rest))
		} else {
			found.allow.append(arg)
			found.has_allow = true
		}
	} else if rest.starts_with("words ") {
		found.words.append(after(rest, "words "))
	} else if rest.starts_with("effect ") {
		arg := after(rest, "effect ")

		if arg.is_empty() {
			found.bad.append(BadDirective(offset.to_uint32() or 0, rest))
		} else {
			found.declared.append(arg)
		}
	} else if not known_internal(rest) {
		found.bad.append(BadDirective(offset.to_uint32() or 0, rest))
	}
}

fn is_comment(line &String) Bool => line.trim().starts_with("//")

// The directives of the file header: `//` lines at the top of the file ended by a blank
// line. A comment block that runs straight into code belongs to that declaration, not
// to the file.
export fn directives_header(lines &SourceLines) Directives {
	var found = Directives()
	var end = 0
	while end < lines.texts.length().to_int_wrapping() and is_comment(lines.texts[end]) {
		end += 1
	}
	if end == 0 or end >= lines.texts.length().to_int_wrapping() { return found }
	if not lines.texts[end].trim().is_empty() { return found }

	for i in 0..end {
		read_line(found, lines.texts[i], lines.starts[i])
	}
	return found
}

// The directives in the `//` lines directly above the 1-based `line`, up to a blank or
// code line, nearest first.
export fn directives_above(lines &SourceLines, line Int) Directives {
	var found = Directives()
	var i = line - 2

	while (
		i >= 0 and i < lines.texts.length().to_int_wrapping()
		and is_comment(lines.texts[i])
	) {
		read_line(found, lines.texts[i], lines.starts[i])
		i -= 1
	}

	return found
}

// Whether `effect` matches `pattern`.
export fn effect_matches(pattern, effect &String) Bool {
	if pattern == "*" { return true }

	if pattern.ends_with(".*") {
		prefix := pattern.slice(0, pattern.length() - 2).clone()
		return (
			effect.starts_with(prefix) and effect.length() > prefix.length()
			and effect.slice(prefix.length(), prefix.length() + 1) == "."
		)
	}

	if pattern.starts_with("*.") {
		dot := effect.last_index_of(".")
		suffix := pattern.slice(2, pattern.length()).clone()
		return dot != null and effect.slice(dot + 1, effect.length()) == suffix
	}

	return pattern == effect
}
