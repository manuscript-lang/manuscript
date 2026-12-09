// ms: allow_effect ffi
// ms: allow_effect std.clock.read
// ms: allow_effect std.fs.delete
// ms: allow_effect std.fs.read
// ms: allow_effect std.fs.write

// Replacing a file atomically and moving a tree across filesystems, built on the public
// file operations of `@std/os/fs.ms`.

import (
	Bytes from "@std/bytes.ms",
	CopyOptions,
	FileHandle,
	OpenMode,
	OpenOptions,
	canonicalize,
	copy,
	open,
	remove,
	rename,
	stat from "@std/os/fs.ms",
	now from "@std/time.ms",

	already_exists from "@std/internal/errors.ms",
)

// The file a write to `path` replaces: the target of a symbolic link, so the link
// stays, else `path`. A link that cannot be resolved (a dangling one) is replaced
// itself.
fn through_links(path String) String {
	link := stat(path, follow_links: false)
	if link.is_error() or not link.get().is_symlink() { return path.clone() }

	return canonicalize(path).get_or(path.clone())
}

// A sibling name for `path` that stays within the 255-byte file name limit: the file
// name is cut to 32 characters.
fn temporary_name(path, stamp String) String {
	var split UInt = 0
	slash := path.last_index_of("/")
	if slash != null { split = slash + 1 }

	slash := path.last_index_of("\\")
	if slash != null {
		if slash + 1 > split { split = slash + 1 }
	}

	directory := path.slice(0, split)
	name := path.view(split, path.length())
	return f"{directory}.{leading_scalars(name, 32)}.{stamp}.tmp"
}

// The first `count` scalars of `text`.
fn leading_scalars(text String, count UInt) String {
	var end UInt = 0
	var seen UInt = 0

	for c in text.chars() {
		if seen == count { break }

		end += c.length()
		seen += 1
	}

	return text.view(0, end).clone()
}

export fn fs_replace_atomically(link String, data Bytes) Void! {
	path := through_links(link)
	existing := stat(path)
	var mode = 420
	if info := existing { mode = info.permissions }

	stamp := now()
	var attempt UInt = 0

	while attempt < 16 {
		temporary := temporary_name(
			path, f"{stamp.unix_seconds()}.{stamp.nanoseconds()}.{attempt}"
		)
		attempt += 1

		opened := open(
			temporary, OpenMode.Write, OpenOptions(exclusive: true, permissions: mode)
		)
		if opened.is_ok() {
			return finish_atomic(
				opened.get(), temporary, path, data,
				if existing.is_ok() { mode } else { null }
			)
		}
		if opened.err().kind != "EEXIST" { return error(opened.err().clone()) }
	}

	return error(already_exists())
}

// Writes, syncs, closes and renames the temporary file, removing it when any step
// fails.
fn finish_atomic(
	move file FileHandle, temporary, path String, data Bytes, mode Int?
) Void! {
	var out = file
	var prepared = out.write(data)

	if prepared.is_ok() {
		permissions := mode
		if permissions != null {
			prepared = out.chmod(permissions)
		}
	}

	synced := if prepared.is_error() { prepared.clone() } else { out.sync() }
	closed := out.close()

	if synced.is_error() {
		_removed := remove(temporary)
		return synced
	}

	if closed.is_error() {
		_removed := remove(temporary)
		return closed
	}

	moved := rename(temporary, path)
	if moved.is_error() {
		_cleaned := remove(temporary)
	}
	return moved
}

export fn fs_move_by_copy(source, destination String, cause Error) Void! {
	info := stat(source, follow_links: false)
	if info.is_error() { return error(cause.clone()) }
	if stat(destination, follow_links: false).is_ok() {
		return error(already_exists())
	}

	copied := copy(
		source, destination, CopyOptions(recursive: info.get().is_directory())
	)

	if copied.is_error() {
		_partial := remove(destination, recursive: true)
		return copied
	}

	return remove(source, recursive: true)
}
