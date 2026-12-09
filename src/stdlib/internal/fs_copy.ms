// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CloneMode, CopyOptions, FileInfo from "@std/os/fs.ms",

	NativeFile,
	msstd_fs_canonicalize,
	msstd_fs_file_clone_into,
	msstd_fs_read_link,
	msstd_fs_set_times,
	msstd_io_close,
	msstd_io_read,
	msstd_io_write_bytes from "@std/internal/fs.ms",
	fs_chmod,
	fs_create_directory,
	fs_create_link,
	fs_file_chmod,
	fs_file_stat,
	fs_open_raw,
	fs_remove,
	fs_scandir_names,
	fs_stat from "@std/internal/fs_ops.ms",
	FS_MAX_DEPTH,
	LIMIT_UNBOUNDED,
	bytes_basename,
	bytes_dirname,
	bytes_is_absolute,
	bytes_join,
	bytes_within_path,
	exists_fs,
	fs_absolute_bytes,
	invalid_fs,
	lossy_utf8,
	overflow_fs,
	same_file,
	valid_fs_bytes,
	wrap_fs_error from "@std/internal/fs_path.ms",
)

COPY_CHUNK_BYTES := 65536

fn remove_ignoring_missing(path Bytes) Void! {
	if not valid_fs_bytes(path) { return error(invalid_fs()) }

	res := fs_remove(path, false)

	if res.is_error() {
		cause := res.err()
		if cause.kind != "ENOENT" { return error(cause.clone()) }
	}
}

fn canonical_by_parent(path Bytes) Bytes! {
	if not valid_fs_bytes(path) { return error(invalid_fs()) }

	parent := bytes_dirname(path)
	if not valid_fs_bytes(parent) { return error(invalid_fs()) }

	real_parent := msstd_fs_canonicalize(parent)?
	return ok(bytes_join(real_parent, bytes_basename(path)))
}

fn source_canonical(source Bytes, dereference Bool) Bytes! {
	if not valid_fs_bytes(source) { return error(invalid_fs()) }

	if not dereference {
		st := fs_stat(source, false)
		if info := st {
			if info.is_symlink() { return canonical_by_parent(source) }
		}
	}

	return msstd_fs_canonicalize(source)
}

fn resolve_ancestor(ancestor Bytes) Bytes! {
	real := msstd_fs_canonicalize(ancestor)
	if real.is_ok() { return real }

	cause := real.err()
	parent := bytes_dirname(ancestor)
	if cause.kind == "ENOENT" and parent != ancestor {
		return canonical_by_parent(ancestor)
	}

	return error(cause.clone())
}

fn resolve_destination(destination Bytes) Bytes! {
	if not valid_fs_bytes(destination) { return error(invalid_fs()) }

	var ancestor = destination.clone()
	var suffix = Bytes([])

	while true {
		if not valid_fs_bytes(ancestor) { return error(invalid_fs()) }

		st := fs_stat(ancestor, false)
		if st.is_ok() { break }

		cause := st.err()
		if cause.kind != "ENOENT" { return error(cause.clone()) }

		parent := bytes_dirname(ancestor)
		if parent == ancestor { return error(invalid_fs()) }

		base := bytes_basename(ancestor)
		suffix = if suffix.is_empty() { base } else { bytes_join(base, suffix) }
		ancestor = parent
	}

	resolved := resolve_ancestor(ancestor)?
	if suffix.is_empty() { return ok(resolved) }

	return ok(bytes_join(resolved, suffix))
}

fn destination_state(destination Bytes) FileInfo?! {
	if not valid_fs_bytes(destination) { return error(invalid_fs()) }

	st := fs_stat(destination, false)
	if info := st { return ok(info.clone()) }

	cause := st.err()
	if cause.kind == "ENOENT" { return ok(null) }

	return error(cause.clone())
}

fn copy_link(source, destination Bytes, exists, verbatim Bool) Void! {
	target := msstd_fs_read_link(source)?
	var link = target

	if not verbatim and not bytes_is_absolute(link) {
		abs_parent := fs_absolute_bytes(bytes_dirname(source))
		link = bytes_join(abs_parent, link)
	}

	if exists { remove_ignoring_missing(destination)? }
	return fs_create_link(destination, link)
}

type CopyStat {
	info FileInfo
	previous FileInfo?
}

fn open_source(source Bytes, info FileInfo) NativeFile! {
	input := fs_open_raw(source, "r", 0)?
	acquired := fs_file_stat(input)?

	if not same_file(info, acquired) {
		void msstd_io_close(input)
		return error(invalid_fs())
	}

	return ok(input)
}

fn is_filtered_out(source, destination Bytes, options CopyOptions) Bool {
	filter := options.filter
	if filter == null { return false }

	return not filter(lossy_utf8(source), lossy_utf8(destination))
}

fn source_info(source Bytes, dereference Bool) FileInfo! {
	info := fs_stat(source, false)?
	if not dereference { return ok(info) }

	return fs_stat(source, true)
}

fn is_same_entry(info FileInfo, previous FileInfo?) Bool {
	return previous != null and same_file(info, previous)
}

type Copier {
	entries, bytes Int
	destination Bytes
	ancestors List[Bytes]
}

// Clones `input` into `output` when the file system supports it. Returns false
// after closing and removing `output` when the copy should fall back to reading.
fn var Copier.try_clone(
	output,
	input NativeFile,
	destination Bytes,
	info FileInfo,
	require Bool,
) Bool! {
	cl_res := msstd_fs_file_clone_into(output, input)

	if cl_res.is_ok() {
		made := fs_file_stat(output)?

		if made.size > self.bytes {
			void msstd_io_close(output)
			void msstd_io_close(input)
			return error(overflow_fs())
		}

		self.bytes -= made.size
		return ok(true)
	}

	void msstd_io_close(output)
	void fs_remove(destination, false)

	if require {
		void msstd_io_close(input)
		return error(cl_res.err().clone())
	}

	return ok(false)
}

fn var Copier.copy_stream(output, input NativeFile) Void! {
	while true {
		room := self.bytes
		want := if room < COPY_CHUNK_BYTES { room + 1 } else { COPY_CHUNK_BYTES }
		chunk := msstd_io_read(input, want)?
		if chunk == null { break }

		if chunk.length() > room {
			void msstd_io_close(output)
			void msstd_io_close(input)
			return error(overflow_fs())
		}

		msstd_io_write_bytes(output, chunk)?
		self.bytes -= chunk.length()
	}
}

fn var Copier.fill_output(
	move output NativeFile,
	input NativeFile,
	destination Bytes,
	info FileInfo,
	clone CloneMode,
) NativeFile! {
	if clone == CloneMode.Off {
		self.copy_stream(output, input)?
		fs_file_chmod(output, info.permissions)?
		return ok(output)
	}

	if self.try_clone(output, input, destination, info, clone == CloneMode.Require)? {
		return ok(output)
	}

	reopened := fs_open_raw(destination, "wx", info.permissions)?
	self.copy_stream(reopened, input)?
	fs_file_chmod(reopened, info.permissions)?
	return ok(reopened)
}

fn var Copier.copy_file_bytes(
	source,
	destination Bytes,
	info FileInfo,
	exists Bool,
	options CopyOptions,
) Void! {
	input := open_source(source, info)?
	if exists { remove_ignoring_missing(destination)? }

	output := fs_open_raw(destination, "wx", info.permissions)?
	finished := self.fill_output(output, input, destination, info, options.clone)?
	msstd_io_close(finished)?
	void msstd_io_close(input)
	fs_chmod(destination, info.permissions, true)?
	if options.preserve_timestamps {
		msstd_fs_set_times(destination, info.accessed, info.modified, true)?
	}
}

fn var Copier.copy_leaf(
	source,
	destination Bytes,
	info FileInfo,
	exists Bool,
	options CopyOptions,
) Void! {
	if exists and not options.replace { return error(exists_fs()) }
	if info.is_symlink() {
		return copy_link(source, destination, exists, options.verbatim_symlinks)
	}
	if not info.is_file() { return error(invalid_fs()) }
	if info.size > self.bytes { return error(overflow_fs()) }

	return self.copy_file_bytes(source, destination, info, exists, options)
}

fn var Copier.check_directory(
	source Bytes,
	previous FileInfo?,
	options CopyOptions,
) Bytes! {
	if not options.recursive { return error(invalid_fs()) }
	if previous != null and not previous.is_directory() { return error(invalid_fs()) }
	if previous != null and not options.replace { return error(exists_fs()) }
	if not valid_fs_bytes(source) { return error(invalid_fs()) }

	canon := msstd_fs_canonicalize(source)?
	if bytes_within_path(canon, self.destination) or self.ancestors.contains(canon) {
		return error(invalid_fs())
	}

	return ok(canon)
}

fn var Copier.finish_directory(
	destination Bytes,
	info FileInfo,
	exists,
	preserve_timestamps Bool,
) Void! {
	if not exists { fs_chmod(destination, info.permissions, true)? }
	if preserve_timestamps {
		msstd_fs_set_times(destination, info.accessed, info.modified, true)?
	}
}

fn var Copier.copy_directory(
	source,
	destination Bytes,
	stat CopyStat,
	depth Int,
	options CopyOptions,
) Void! {
	canon := self.check_directory(source, stat.previous, options)?
	exists := stat.previous != null

	if not exists {
		if not valid_fs_bytes(destination) { return error(invalid_fs()) }

		fs_create_directory(destination, false)?
	}

	self.ancestors.append(canon)

	children_res := self.copy_children(source, destination, depth, options)
	_popped := self.ancestors.pop()
	if children_res.is_error() { return children_res }

	return self.finish_directory(
		destination,
		stat.info,
		exists,
		options.preserve_timestamps,
	)
}

fn var Copier.copy_children(
	source,
	destination Bytes,
	depth Int,
	options CopyOptions,
) Void! {
	children := fs_scandir_names(source)?

	for child in children {
		from := bytes_join(source, child)
		to := bytes_join(destination, child)
		self.copy_entry(from, to, depth + 1, options)?
	}
}

fn var Copier.copy_entry(
	source,
	destination Bytes,
	depth Int,
	options CopyOptions,
) Void! {
	if depth > FS_MAX_DEPTH or self.entries <= 0 { return error(overflow_fs()) }

	self.entries -= 1
	if is_filtered_out(source, destination, options) { return ok() }
	if not valid_fs_bytes(source) { return error(invalid_fs()) }

	info := source_info(source, options.dereference)?
	previous := destination_state(destination)?
	if is_same_entry(info, previous) { return error(invalid_fs()) }

	if info.is_directory() {
		stat := CopyStat(info: info, previous: previous)
		return self.copy_directory(source, destination, stat, depth, options)
	}

	return self.copy_leaf(source, destination, info, previous != null, options)
}

fn run_copy(source, destination String, options CopyOptions) Void! {
	src_bytes := source.view_bytes().clone()
	dst_bytes := destination.view_bytes().clone()
	canon_src := source_canonical(src_bytes, options.dereference)?
	resolved_dst := resolve_destination(dst_bytes)?
	if bytes_within_path(canon_src, resolved_dst) { return error(invalid_fs()) }

	max_entries := options.max_entries or LIMIT_UNBOUNDED
	max_bytes := options.max_bytes or LIMIT_UNBOUNDED
	var copier = Copier(
		entries: max_entries,
		bytes: max_bytes,
		destination: resolved_dst,
		ancestors: [],
	)
	return copier.copy_entry(src_bytes, dst_bytes, 0, options)
}

// Copies a file or directory tree from `source` to `destination` under `options`.
export fn fs_copy(source, destination String, options CopyOptions) Void! {
	max_entries := options.max_entries
	if max_entries != null and max_entries < 0 {
		return error(invalid_fs())
	}

	max_bytes := options.max_bytes
	if max_bytes != null and max_bytes < 0 {
		return error(invalid_fs())
	}

	res := run_copy(source, destination, options)
	if res.is_ok() { return res }

	return error(wrap_fs_error(res.err(), f"{source} -> {destination}"))
}
