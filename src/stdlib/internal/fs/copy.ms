// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	ReadStream from "@std/io/io.ms",
	CloneMode, CopyOptions, FileEvent, FileEventKind, FileInfo, OpenMode,
	WatchOverflow from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	Duration from "@std/time.ms",

	msstd_fs_file_clone_into, msstd_fs_scandir_typed, msstd_fs_set_times,
	msstd_fs_stat_raw, msstd_fs_wait_tick, msstd_fs_watch_native, msstd_io_close,
	msstd_io_write_bytes from "@std/internal/abi/fs.ms",
	MsFsStatRaw from "@std/internal/abi/types.ms",
	NativeFile, RawWatcher, fs_canonicalize, fs_read_link,
	io_read from "@std/internal/fs/fs.ms",
	FS_OPS_MAX_DEPTH, fs_chmod, fs_create_directory, fs_create_link, fs_file_chmod,
	fs_file_stat, fs_open_raw, fs_remove, fs_scandir_names,
	fs_stat from "@std/internal/fs/ops.ms",
	FS_MAX_DEPTH, compare_bytes, fs_absolute_bytes, lossy_utf8, same_file,
	valid_fs_bytes, wrap_fs_error from "@std/internal/fs/path.ms",
	bytes_basename, bytes_dirname, bytes_is_absolute, bytes_join,
	bytes_within_path from "@std/internal/path/core.ms",
	path_host_windows from "@std/internal/path/host.ms",
	NO_POS, already_exists, invalid_input, limit_exceeded, resource_closed,
	unsupported from "@std/internal/runtime/errors.ms",
)

WATCH_MAX_EVENTS UInt := 1048576

type SnapEntry {
	path Bytes
	mode UInt
	seconds, nanos Int
	size UInt
}

// Stats `path`; a path that vanished below the root yields null.
fn snapshot_stat(path &Bytes, depth UInt) MsFsStatRaw?! {
	res := msstd_fs_stat_raw(path, false)
	if res.is_ok() { return ok(res.get()) }

	kind := res.err().kind.clone() or ""
	if depth > 0 and kind == "ENOENT" { return ok(null) }

	return error(res.into_err())
}

fn snapshot_entry(path &Bytes, raw &MsFsStatRaw) SnapEntry {
	return SnapEntry(
		path: path.clone(), mode: raw.mode, size: raw.size, seconds: raw.m_sec,
		nanos: raw.m_ns
	)
}

fn snapshot_children(
	path &Bytes, depth UInt, recursive Bool, max UInt, var snap &List[SnapEntry]
) Void! {
	entries := msstd_fs_scandir_typed(path)?
	for entry in entries {
		snapshot_visit(
			bytes_join(path_host_windows(), path, entry.name), depth + 1, recursive,
			max, snap
		)?
	}
}

fn snapshot_visit(
	path &Bytes, depth UInt, recursive Bool, max UInt, var snap &List[SnapEntry]
) Void! {
	if snap.length() >= max or depth > FS_OPS_MAX_DEPTH {
		return error(limit_exceeded())
	}
	if path.decode_utf8() == null {
		return error(unsupported())
	}

	raw := snapshot_stat(path, depth)?
	if raw == null { return ok() }

	snap.append(snapshot_entry(path, raw))
	if raw.mode / 4096 != 4 or (depth > 0 and not recursive) { return ok() }

	return snapshot_children(path, depth, recursive, max, snap)
}

fn snapshot_take(root &String, recursive Bool, max UInt) List[SnapEntry]! {
	var snap = List[SnapEntry]()
	snapshot_visit(root.view_bytes(), 0, recursive, max, snap)?
	if snap.length() > 1 {
		snap.sort((a, b) => compare_bytes(a.path, b.path))
	}
	return ok(snap)
}

fn same_snap(a, b &SnapEntry) Bool {
	return (
		a.mode == b.mode and a.size == b.size and a.seconds == b.seconds
		and a.nanos == b.nanos
	)
}

fn push_event(var out &List[FileEvent], path &Bytes, kind FileEventKind) Void {
	out.append(FileEvent(lexical_path(lossy_utf8(path)).normalize().text.clone(), kind))
}

fn snapshot_diff(before, now &List[SnapEntry]) List[FileEvent] {
	var out = List[FileEvent]()
	var i UInt = 0
	var j UInt = 0
	nb := before.length()
	nn := now.length()

	while i < nb and j < nn {
		old := before[i]
		fresh := now[j]
		ord := compare_bytes(old.path, fresh.path)

		if ord < 0 {
			push_event(out, old.path, FileEventKind.Rename)
			i += 1
		} else if ord > 0 {
			push_event(out, fresh.path, FileEventKind.Rename)
			j += 1
		} else {
			if not same_snap(old, fresh) {
				push_event(out, fresh.path, FileEventKind.Change)
			}
			i += 1
			j += 1
		}
	}

	while i < nb {
		push_event(out, before[i].path, FileEventKind.Rename)
		i += 1
	}

	while j < nn {
		push_event(out, now[j].path, FileEventKind.Rename)
		j += 1
	}

	return out
}

type PollWatchSource {
	root String
	recursive Bool
	interval_ns Int
	max_entries UInt
	before List[SnapEntry]
	pending List[FileEvent]
	gone, closed Bool
}

// Takes a new snapshot; a vanished root ends the watch with an empty snapshot.
fn var PollWatchSource.rescan() List[SnapEntry]! {
	taken := snapshot_take(self.root, self.recursive, self.max_entries)
	if taken.is_ok() { return ok(taken.get()) }

	cause := taken.err()
	kind := cause.kind.clone() or ""
	if kind != "ENOENT" { return error(cause.clone()) }

	self.gone = true
	return ok([])
}

fn var PollWatchSource.next() FileEvent?! {
	while true {
		queued := self.pending.pop()
		if queued != null { return ok(queued) }
		if self.closed {
			return error(resource_closed())
		}
		if self.gone { return ok(null) }

		msstd_fs_wait_tick(self.interval_ns)?

		fresh := self.rescan()?
		var events = snapshot_diff(self.before, fresh)
		self.before = fresh

		if not events.is_empty() {
			events.reverse()
			self.pending = events
		} else if self.gone {
			return ok(null)
		}
	}
}

fn move PollWatchSource.close() Void! {
	self.closed = true
	self.pending = []
	self.before = []
}

export fn fs_watch_poll(
	path &String, recursive Bool, interval &Duration, max_entries UInt?
) ReadStream[FileEvent]! {
	ns := interval.nanos
	if ns <= 0 or path.is_empty() or path.view_bytes().index_of_byte(0) != null {
		return error(invalid_input())
	}

	limit := max_entries or NO_POS
	snap_res := snapshot_take(path, recursive, limit)
	if snap_res.is_error() {
		return error(wrap_fs_error(snap_res.err(), path))
	}

	return ok(
		ReadStream[FileEvent](PollWatchSource(
			root: path.clone(), recursive: recursive, interval_ns: ns,
			max_entries: limit, before: snap_res.get(), pending: [], gone: false,
			closed: false
		))
	)
}

fn watch_limits_valid(max_entries, max_events UInt?) Bool {
	if max_entries != null and max_entries == 0 { return false }
	return max_events == null or (max_events > 0 and max_events <= WATCH_MAX_EVENTS)
}

fn watch_target_valid(path &String) Bool {
	return not path.is_empty() and path.view_bytes().index_of_byte(0) == null
}

export fn fs_watch_native_checked(
	path &String, recursive Bool, max_entries, max_events UInt?, overflow WatchOverflow
) RawWatcher! {
	if not watch_limits_valid(max_entries, max_events) { return error(invalid_input()) }
	if not watch_target_valid(path) { return error(invalid_input()) }

	limit := max_entries or NO_POS
	snap_res := snapshot_take(path, recursive, limit)
	if snap_res.is_error() {
		return error(wrap_fs_error(snap_res.err(), path))
	}

	overflow_name := match overflow {
		WatchOverflow.Rescan => "rescan"
		WatchOverflow.Error => "error"
		WatchOverflow.Ignore => "ignore"
	}

	return ok(RawWatcher(
		raw: msstd_fs_watch_native(path, recursive, max_events, overflow_name)?
	))
}

COPY_CHUNK_BYTES UInt := 65536

fn remove_ignoring_missing(path &Bytes) Void! {
	if not valid_fs_bytes(path) { return error(invalid_input()) }

	res := fs_remove(path, false)

	if res.is_error() {
		cause := res.err()
		if cause.kind != "ENOENT" { return error(cause.clone()) }
	}
}

fn canonical_by_parent(path &Bytes) Bytes! {
	if not valid_fs_bytes(path) { return error(invalid_input()) }

	parent := bytes_dirname(path_host_windows(), path)
	if not valid_fs_bytes(parent) { return error(invalid_input()) }

	real_parent := fs_canonicalize(parent)?
	return ok(bytes_join(
		path_host_windows(), real_parent, bytes_basename(path_host_windows(), path)
	))
}

fn source_canonical(source &Bytes, dereference Bool) Bytes! {
	if not valid_fs_bytes(source) { return error(invalid_input()) }

	if not dereference {
		st := fs_stat(source, false)
		if info := st {
			if info.is_symlink() { return canonical_by_parent(source) }
		}
	}

	return fs_canonicalize(source)
}

fn resolve_ancestor(ancestor &Bytes) Bytes! {
	real := fs_canonicalize(ancestor)
	if real.is_ok() { return real }

	cause := real.err()
	parent := bytes_dirname(path_host_windows(), ancestor)
	if cause.kind == "ENOENT" and parent != ancestor {
		return canonical_by_parent(ancestor)
	}

	return error(cause.clone())
}

fn resolve_destination(destination &Bytes) Bytes! {
	if not valid_fs_bytes(destination) { return error(invalid_input()) }

	var ancestor = destination.clone()
	var suffix = Bytes([])

	while true {
		if not valid_fs_bytes(ancestor) { return error(invalid_input()) }

		st := fs_stat(ancestor, false)
		if st.is_ok() { break }

		cause := st.err()
		if cause.kind != "ENOENT" { return error(cause.clone()) }

		parent := bytes_dirname(path_host_windows(), ancestor)
		if parent == ancestor { return error(invalid_input()) }

		base := bytes_basename(path_host_windows(), ancestor)
		suffix = if suffix.is_empty() {
			base
		} else {
			bytes_join(path_host_windows(), base, suffix)
		}
		ancestor = parent
	}

	resolved := resolve_ancestor(ancestor)?
	if suffix.is_empty() { return ok(resolved) }

	return ok(bytes_join(path_host_windows(), resolved, suffix))
}

fn destination_state(destination &Bytes) FileInfo?! {
	if not valid_fs_bytes(destination) { return error(invalid_input()) }

	st := fs_stat(destination, false)
	if info := st { return ok(info.clone()) }

	cause := st.err()
	if cause.kind == "ENOENT" { return ok(null) }

	return error(cause.clone())
}

fn copy_link(source, destination &Bytes, exists, verbatim Bool) Void! {
	target := fs_read_link(source)?
	var link = target

	if not verbatim and not bytes_is_absolute(path_host_windows(), link) {
		abs_parent := fs_absolute_bytes(bytes_dirname(path_host_windows(), source))
		link = bytes_join(path_host_windows(), abs_parent, link)
	}

	if exists { remove_ignoring_missing(destination)? }
	return fs_create_link(destination, link)
}

type CopyStat {
	info FileInfo
	previous FileInfo?
}

fn open_source(source &Bytes, info &FileInfo) NativeFile! {
	input := fs_open_raw(source, OpenMode.Read, false, 0)?
	acquired := fs_file_stat(input)?

	if not same_file(info, acquired) {
		void msstd_io_close(input.raw)
		return error(invalid_input())
	}

	return ok(input)
}

fn is_filtered_out(source, destination &Bytes, options &CopyOptions) Bool {
	filter := options.filter
	if filter == null { return false }

	return not filter(lossy_utf8(source), lossy_utf8(destination))
}

fn source_info(source &Bytes, dereference Bool) FileInfo! {
	info := fs_stat(source, false)?
	if not dereference { return ok(info) }

	return fs_stat(source, true)
}

fn is_same_entry(info &FileInfo, previous &FileInfo?) Bool {
	return previous != null and same_file(info, previous)
}

type Copier {
	entries, bytes UInt
	destination Bytes
	ancestors List[Bytes]
}

// Clones `input` into `output` when the file system supports it. Returns false
// after closing and removing `output` when the copy should fall back to reading.
fn var Copier.try_clone(
	output, input &NativeFile, destination &Bytes, info &FileInfo, require Bool
) Bool! {
	cl_res := msstd_fs_file_clone_into(output.raw, input.raw)

	if cl_res.is_ok() {
		made := fs_file_stat(output)?

		if made.size > self.bytes {
			void msstd_io_close(output.raw)
			void msstd_io_close(input.raw)
			return error(limit_exceeded())
		}

		self.bytes -= made.size
		return ok(true)
	}

	void msstd_io_close(output.raw)
	void fs_remove(destination, false)

	if require {
		void msstd_io_close(input.raw)
		return error(cl_res.into_err())
	}

	return ok(false)
}

fn var Copier.copy_stream(output, input &NativeFile) Void! {
	while true {
		room := self.bytes
		want := if room < COPY_CHUNK_BYTES { room + 1 } else { COPY_CHUNK_BYTES }
		chunk := io_read(input, want)?
		if chunk == null { break }

		if chunk.length() > room {
			void msstd_io_close(output.raw)
			void msstd_io_close(input.raw)
			return error(limit_exceeded())
		}

		msstd_io_write_bytes(output.raw, chunk)?
		self.bytes -= chunk.length()
	}
}

fn var Copier.fill_output(
	output NativeFile, input &NativeFile, destination &Bytes, info &FileInfo,
	clone CloneMode
) NativeFile! {
	if clone == CloneMode.Off {
		self.copy_stream(output, input)?
		fs_file_chmod(output, info.permissions)?
		return ok(output)
	}

	if self.try_clone(output, input, destination, info, clone == CloneMode.Require)? {
		return ok(output)
	}

	reopened := fs_open_raw(destination, OpenMode.Write, true, info.permissions)?
	self.copy_stream(reopened, input)?
	fs_file_chmod(reopened, info.permissions)?
	return ok(reopened)
}

fn var Copier.copy_file_bytes(
	source, destination &Bytes, info &FileInfo, exists Bool, options &CopyOptions
) Void! {
	input := open_source(source, info)?
	if exists { remove_ignoring_missing(destination)? }

	output := fs_open_raw(destination, OpenMode.Write, true, info.permissions)?
	finished := self.fill_output(output, input, destination, info, options.clone)?
	msstd_io_close(finished.raw)?
	void msstd_io_close(input.raw)
	fs_chmod(destination, info.permissions, true)?
	if options.preserve_timestamps {
		msstd_fs_set_times(destination, info.accessed, info.modified, true)?
	}
}

fn var Copier.copy_leaf(
	source, destination &Bytes, info &FileInfo, exists Bool, options &CopyOptions
) Void! {
	if exists and not options.replace { return error(already_exists()) }
	if info.is_symlink() {
		return copy_link(source, destination, exists, options.verbatim_symlinks)
	}
	if not info.is_file() { return error(invalid_input()) }
	if info.size > self.bytes { return error(limit_exceeded()) }

	return self.copy_file_bytes(source, destination, info, exists, options)
}

fn var Copier.check_directory(
	source &Bytes, previous &FileInfo?, options &CopyOptions
) Bytes! {
	if not options.recursive { return error(invalid_input()) }
	if previous != null and not previous.is_directory() {
		return error(invalid_input())
	}
	if previous != null and not options.replace { return error(already_exists()) }
	if not valid_fs_bytes(source) { return error(invalid_input()) }

	canon := fs_canonicalize(source)?
	if (
		bytes_within_path(path_host_windows(), canon, self.destination)
		or self.ancestors.contains(canon)
	) {
		return error(invalid_input())
	}

	return ok(canon)
}

fn var Copier.finish_directory(
	destination &Bytes, info &FileInfo, exists, preserve_timestamps Bool
) Void! {
	if not exists { fs_chmod(destination, info.permissions, true)? }
	if preserve_timestamps {
		msstd_fs_set_times(destination, info.accessed, info.modified, true)?
	}
}

fn var Copier.copy_directory(
	source, destination &Bytes, stat &CopyStat, depth UInt, options &CopyOptions
) Void! {
	canon := self.check_directory(source, stat.previous, options)?
	exists := stat.previous != null

	if not exists {
		if not valid_fs_bytes(destination) { return error(invalid_input()) }

		fs_create_directory(destination, false)?
	}

	self.ancestors.append(canon)

	children_res := self.copy_children(source, destination, depth, options)
	void self.ancestors.pop()
	if children_res.is_error() { return children_res }

	return self.finish_directory(
		destination, stat.info, exists, options.preserve_timestamps
	)
}

fn var Copier.copy_children(
	source, destination &Bytes, depth UInt, options &CopyOptions
) Void! {
	children := fs_scandir_names(source)?

	for child in children {
		from := bytes_join(path_host_windows(), source, child)
		to := bytes_join(path_host_windows(), destination, child)
		self.copy_entry(from, to, depth + 1, options)?
	}
}

fn var Copier.copy_entry(
	source, destination &Bytes, depth UInt, options &CopyOptions
) Void! {
	if depth > FS_MAX_DEPTH or self.entries == 0 { return error(limit_exceeded()) }

	self.entries -= 1
	if is_filtered_out(source, destination, options) { return ok() }
	if not valid_fs_bytes(source) { return error(invalid_input()) }

	info := source_info(source, options.dereference)?
	previous := destination_state(destination)?
	if is_same_entry(info, previous) { return error(invalid_input()) }

	if info.is_directory() {
		stat := CopyStat(info: info, previous: previous)
		return self.copy_directory(source, destination, stat, depth, options)
	}

	return self.copy_leaf(source, destination, info, previous != null, options)
}

fn run_copy(source, destination &String, options &CopyOptions) Void! {
	src_bytes := source.view_bytes().clone()
	dst_bytes := destination.view_bytes().clone()
	canon_src := source_canonical(src_bytes, options.dereference)?
	resolved_dst := resolve_destination(dst_bytes)?
	if bytes_within_path(path_host_windows(), canon_src, resolved_dst) {
		return error(invalid_input())
	}

	max_entries := options.max_entries or NO_POS
	max_bytes := options.max_bytes or NO_POS
	var copier = Copier(
		entries: max_entries, bytes: max_bytes, destination: resolved_dst, ancestors: []
	)
	return copier.copy_entry(src_bytes, dst_bytes, 0, options)
}

// Copies a file or directory tree from `source` to `destination` under `options`.
export fn fs_copy(source, destination &String, options &CopyOptions) Void! {
	return run_copy(source, destination, options).map_error(
		e => wrap_fs_error(e, f"{source} -> {destination}")
	)
}
