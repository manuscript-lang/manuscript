// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

// The permissions of a stored package: read-only once stored, writable again before it
// is replaced (src/cli/package_cache.c). A file out of git is 0644 or 0755, so the mode
// is chosen from whether it is executable.
import (
	chmod, list, stat from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
)

fn change_file(path &String, locked Bool) Void {
	info := stat(path.clone())
	if info.is_error() { return }

	executable := (
		info.get().permissions % 2 == 1 or info.get().permissions / 8 % 2 == 1
		or info.get().permissions / 64 % 2 == 1
	)
	mode := if executable {
		if locked { 0x16D } else { 0x1ED }
	} else {
		if locked { 0x124 } else { 0x1A4 }
	}
	void chmod(path.clone(), mode.to_uint64_wrapping())
}

fn change_tree(directory &String, locked Bool) Void {
	// Open first, so the directory can be read and emptied.
	if not locked { void chmod(directory.clone(), 0x1ED) }

	entries := list(directory.clone())

	if entries.is_ok() {
		for entry in entries.get() {
			child := lexical_path(directory.clone()).join([entry.name.clone()]).text

			if entry.directory {
				change_tree(child, locked)
			} else if not entry.symlink {
				change_file(child, locked)
			}
		}
	}

	if locked { void chmod(directory.clone(), 0x16D) }
}

// Makes the package in `directory` read-only.
export fn protect(directory &String) Void => change_tree(directory, true)

// Makes the package in `directory` writable so it can be replaced or removed.
export fn unprotect(directory &String) Void => change_tree(directory, false)
