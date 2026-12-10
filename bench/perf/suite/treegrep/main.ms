// ms: allow_effect std.fs.read

import (
	arguments from "@std/os/env.ms",
	list, read_file from "@std/os/fs.ms",
)

type Found {
	files, matches Int
}

// Counts the lines containing a pattern in every file under a directory.
fn scan(dir &String) Found {
	var found = Found(0, 0)

	for entry in list(dir).get() {
		path := f"{dir}/{entry.name}"

		if entry.directory {
			inner := scan(path)
			found = Found(found.files + inner.files, found.matches + inner.matches)
			continue
		}

		found = Found(found.files + 1, found.matches)

		text := read_file(path).wait().get().decode_utf8() or ""
		for line in text.split("\n") {
			if line.contains(" POST /api/v2/item/17") and line.contains(" 500 ") {
				found = Found(found.files, found.matches + 1)
			}
		}
	}

	return found
}

fn main() Void {
	found := scan(arguments()[0])
	print(f"files: {found.files}")
	print(f"matches: {found.matches}")
}
