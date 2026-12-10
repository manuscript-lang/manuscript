// ms: allow_effect ffi

// Line splitting for `FileHandle.read_lines`.

import Bytes from "@std/bytes.ms"

// The number of lines in `raw`: one per `\n`, plus an unterminated last line.
export fn fs_line_total(raw &Bytes) UInt {
	var total UInt = 0
	var at UInt = 0

	while at < raw.length() {
		total += 1

		nl := raw.index_of_byte(10, at)
		if nl == null { break }

		at = nl + 1
	}

	return total
}

// Whether the last line of `raw` has its `\n` (an empty `raw` counts as terminated).
export fn fs_ends_with_newline(raw &Bytes) Bool {
	return raw.is_empty() or raw[raw.length() - 1] == 10
}

// The lines of `text` with `\n` or `\r\n` removed; an unterminated last line keeps a
// trailing `\r`.
export fn fs_split_lines(text &String, terminated Bool) List[String] {
	raw := text.view_bytes()
	var out = List[String]()
	var start UInt = 0

	while start < raw.length() {
		nl := raw.index_of_byte(10, start)
		i := nl or raw.length()
		var end = i
		if (nl != null or terminated) and end > start and raw[end - 1] == 13 {
			end -= 1
		}
		out.append(text.view(start, end).clone())
		start = i + 1
	}

	return out
}
