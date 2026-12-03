// Maps a parsed diff onto a project and rebuilds each changed `.ms` file's base text,
// for
// `ms map --diff` (src/cli/review_command.c). The file system comes in as two functions
// so the mapping runs on plain text.
import (
	dirname, extension, join, relative from "@std/os/path.ms",

	DiffFile,
	diff_added,
	diff_path,
	diff_removed,
	diff_reverse_apply,
	diff_touched from "./diff.ms",
	DiffInput, RemovedLine, TouchedFile from "./review.ms",
)

// What a diff means for a project: the change's size, the base text of each changed
// source by its absolute path, or why the diff does not match the tree.
export type DiffSetup {
	input DiffInput = DiffInput()
	overlay Map[String, String] = Map[String, String]()
	error String = ""
}

// The diff's repository-relative path at or above the project root; the project may sit
// below the checkout root.
fn locate(root, path String, deleted Bool, present fn(String) Bool!) String! {
	var dir = root.clone()

	while true {
		candidate := join([dir.clone(), path.clone()])
		probe := if deleted { dirname(candidate) } else { candidate.clone() }
		if present(probe)? { return ok(candidate) }

		parent := dirname(dir)
		if parent == dir { return ok(join([root.clone(), path.clone()])) }

		dir = parent
	}
}

fn count_lines(file DiffFile, prefix String) Int {
	var count = 0
	for hunk in file.hunks {
		for line in hunk.lines {
			if line.starts_with(prefix) { count += 1 }
		}
	}
	return count
}

fn failed(message String) DiffSetup => DiffSetup(error: message.clone())

fn touched_of(file DiffFile, shown String) TouchedFile {
	return TouchedFile(
		shown.clone(),
		diff_touched(file),
		diff_added(file),
		diff_removed(file).map(r => RemovedLine(r.line, r.text.clone())),
	)
}

// The setup for `files` against the project at `root`: `present` says whether a path
// exists, and `read` gives a file's text.
export fn diff_setup(
	files List[DiffFile],
	root String,
	present fn(String) Bool!,
	read fn(String) String?
) DiffSetup {
	var setup = DiffSetup()
	setup.input.files = files.length()

	for file in files {
		name := diff_path(file)
		setup.input.insertions += count_lines(file, "+")
		setup.input.deletions += count_lines(file, "-")
		if extension(name) != ".ms" { continue }

		deleted := file.new.is_empty()
		located := locate(root, name, deleted, present)
		if located.is_error() { return failed(f"{name}: {located.err().message}") }

		absolute := located.get().clone()

		// a path with no form relative to the project is outside it, like `..` below
		shown := relative(root, absolute).get_or("")
		if shown.is_empty() or shown == ".." or shown.starts_with(
			"../"
		) { continue }

		setup.input.sources += 1

		var head = ""

		if deleted {
			still := present(absolute)
			if still.is_error() { return failed(f"{name}: {still.err().message}") }
			if still.get() {
				return failed(
					f"{name}: deleted source still exists in the working tree"
				)
			}
		} else {
			text := read(absolute)
			if text == null { return failed(f"{name}: cannot open {absolute}") }

			head = text.clone()
		}

		base := diff_reverse_apply(head, file.hunks)
		if not base.error.is_empty() { return failed(f"{name}: {base.error}") }

		if not deleted and file.old.is_empty() {
			if not base.text.is_empty() {
				return failed(
					f"{name}: added source diff does not cover the whole file"
				)
			}

			setup.input.added.append(shown.clone())
		} else {
			setup.overlay[absolute.clone()] = base.text.clone()
		}

		if not deleted {
			setup.input.touched.append(touched_of(file, shown))
		}
	}

	return setup
}
