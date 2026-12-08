// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CInt, CSize, Ptr, c_memory, pointer_to from "@std/c.ms",
	ReadStream from "@std/io/io.ms",
	BigInt, big_int_of_int from "@std/math/math.ms",
	DirectoryEntry, FileEvent, FileInfo, FileKind, RawWatcher from "@std/os/fs.ms",
	normalize from "@std/os/path.ms",
	Duration, Timestamp from "@std/time.ms",

	msstd_process_working_directory from "@std/internal/env.ms",
	NativeDirEntry,
	NativeFile,
	NativeStat,
	msstd_fs_canonicalize,
	msstd_fs_file_name,
	msstd_fs_file_op,
	msstd_fs_file_pread,
	msstd_fs_file_pwrite,
	msstd_fs_file_stat_raw,
	msstd_fs_open,
	msstd_fs_path_op,
	msstd_fs_scandir_typed,
	msstd_fs_stat_raw,
	msstd_fs_wait_tick,
	msstd_fs_watch_native from "@std/internal/fs.ms",
	LIMIT_UNBOUNDED,
	bytes_basename,
	bytes_clean,
	bytes_dirname,
	bytes_is_absolute,
	bytes_join,
	compare_bytes,
	invalid_fs,
	lossy_utf8,
	overflow_fs,
	valid_fs_bytes,
	wrap_fs_error from "@std/internal/fs_tree.ms",
	path_host_windows from "@std/internal/path_host.ms",
	msstd_uv_is_err from "@std/internal/system.ms",
)

extern fn uv_os_tmpdir(buf Ptr[UInt8], size Ptr[CSize]) CInt

extern fn ms_path_from_os(text Ptr[UInt8], size CSize) Void

extern fn RAND_bytes(buf Ptr[UInt8], num CInt) CInt

extern fn uv_hrtime() UInt64

FS_OPS_MAX_DEPTH := 4096
FS_READ_CHUNK := 65536
WATCH_MAX_EVENTS := 1048576

// NOTE: Keep this module free of `// ms: effect` annotations so
// `TemporaryDirectory.close()` preserves its caller's `std.fs.write` effect.

fn bigint_from_u64(value Int) BigInt {
	if value >= 0 { return big_int_of_int(value) }
	return big_int_of_int(value >>> 1) * big_int_of_int(2) + big_int_of_int(value & 1)
}

fn bigint_from_seconds_nanos(seconds, nanoseconds Int) BigInt {
	if seconds == 0 { return big_int_of_int(nanoseconds) }

	scaled := big_int_of_int(seconds) * big_int_of_int(1000000000)
	if nanoseconds == 0 { return scaled }

	return scaled + big_int_of_int(nanoseconds)
}

export fn fs_open_mode_code(flags String) Int {
	if flags == "r" { return 0 }
	if flags == "r+" { return 1 }
	if flags == "w" { return 2 }
	if flags == "wx" { return 3 }
	if flags == "w+" { return 4 }
	if flags == "wx+" { return 5 }
	if flags == "a" { return 6 }
	if flags == "ax" { return 7 }
	if flags == "a+" { return 8 }
	if flags == "ax+" { return 9 }

	return -1
}

export fn fs_open_raw(path Bytes, flags String, mode Int) NativeFile! {
	return msstd_fs_open(path, fs_open_mode_code(flags), mode)
}

fn split_time(sec, ns Int) Timestamp {
	var whole = sec + ns / 1000000000
	var rest = ns % 1000000000

	if rest < 0 {
		rest += 1000000000
		whole -= 1
	}

	return Timestamp(seconds: whole, nanos: rest)
}

fn kind_of_mode(mode Int) FileKind {
	fmt := mode / 4096
	if fmt == 4 { return FileKind.Directory }
	if fmt == 10 { return FileKind.Symlink }
	if fmt == 1 { return FileKind.Fifo }
	if fmt == 12 { return FileKind.Socket }
	if fmt == 6 { return FileKind.BlockDevice }
	if fmt == 2 { return FileKind.CharDevice }

	return FileKind.File
}

export fn fs_build_file_info(name String, raw NativeStat) FileInfo {
	modified := split_time(raw.m_sec, raw.m_ns)
	accessed := split_time(raw.a_sec, raw.a_ns)
	changed := split_time(raw.c_sec, raw.c_ns)
	has_created := raw.created_present != 0
	created_ts := if has_created {
		split_time(raw.b_sec, raw.b_ns)
	} else {
		Timestamp(0, 0)
	}
	exact := {
		"size": big_int_of_int(raw.size),
		"mode": big_int_of_int(raw.mode),
		"device": bigint_from_u64(raw.device),
		"inode": bigint_from_u64(raw.inode),
		"links": bigint_from_u64(raw.links),
		"uid": bigint_from_u64(raw.uid),
		"gid": bigint_from_u64(raw.gid),
		"block_size": big_int_of_int(raw.block_size),
		"blocks": big_int_of_int(raw.blocks),
		"rdev": bigint_from_u64(raw.rdev),
		"accessed_ns": bigint_from_seconds_nanos(
			accessed.seconds,
			accessed.nanos,
		),
		"modified_ns": bigint_from_seconds_nanos(
			modified.seconds,
			modified.nanos,
		),
		"changed_ns": bigint_from_seconds_nanos(changed.seconds, changed.nanos),
		"created_ns": bigint_from_seconds_nanos(
			created_ts.seconds,
			created_ts.nanos,
		)
	}
	return FileInfo(
		name: name.clone(),
		size: raw.size,
		kind: kind_of_mode(raw.mode),
		modified: modified,
		accessed: accessed,
		changed: changed,
		mode: raw.mode,
		permissions: raw.mode % 4096,
		block_size: raw.block_size,
		blocks: raw.blocks,
		rdev: raw.rdev,
		exact: exact,
		device: raw.device,
		inode: raw.inode,
		links: raw.links,
		uid: raw.uid,
		gid: raw.gid,
		created: if has_created { created_ts } else { null },
	)
}

export fn fs_stat(path Bytes, follow Bool) FileInfo! {
	raw := msstd_fs_stat_raw(path, follow)?
	return ok(fs_build_file_info(lossy_utf8(bytes_basename(path)), raw))
}

export fn fs_file_stat(file NativeFile) FileInfo! {
	raw := msstd_fs_file_stat_raw(file)?
	base := bytes_basename(msstd_fs_file_name(file).view_bytes())
	text := base.decode_utf8()
	if text == null { return error(Error("operation not supported", kind: "ENOTSUP")) }

	return ok(fs_build_file_info(text, raw))
}

export fn fs_scandir_names(path Bytes) List[Bytes]! {
	entries := msstd_fs_scandir_typed(path)?
	return ok(entries.map(entry => entry.name.clone()))
}

fn resolve_entry(dir Bytes, raw NativeDirEntry) DirectoryEntry {
	var is_dir = raw.kind == 2
	var is_link = raw.kind == 3

	if raw.kind == 0 {
		st := msstd_fs_stat_raw(bytes_join(dir, raw.name), false)

		if info := st {
			fmt := info.mode / 4096
			is_dir = fmt == 4
			is_link = fmt == 10
		}
	}

	return DirectoryEntry(
		name: lossy_utf8(raw.name),
		directory: is_dir,
		symlink: is_link,
	)
}

fn scan_directory_entries(
	path String,
	max_entries Int?,
	sorted Bool,
) List[DirectoryEntry]! {
	if max_entries != null and max_entries < 0 { return error(invalid_fs()) }

	raw_path := path.view_bytes()
	if not valid_fs_bytes(raw_path) { return error(invalid_fs()) }

	st := msstd_fs_stat_raw(raw_path, true)
	if st.is_error() {
		return error(wrap_fs_error(st.err(), path))
	}
	if st.get().mode / 4096 != 4 {
		return error(wrap_fs_error(invalid_fs(), path))
	}

	raw_entries := msstd_fs_scandir_typed(raw_path)?
	if max_entries != null and raw_entries.length() > max_entries {
		return error(wrap_fs_error(overflow_fs(), path))
	}

	var out = raw_entries.map(item => resolve_entry(raw_path, item))
	if sorted {
		out.sort((a, b) => a.name.compare(b.name))
	}
	return ok(out)
}

export fn fs_list(path String, max_entries Int?) List[DirectoryEntry]! {
	return scan_directory_entries(path, max_entries, true)
}

export fn fs_open_directory_entries(path String) List[DirectoryEntry]! {
	return scan_directory_entries(path, null, false)
}

fn empty_bytes() Bytes {
	return Bytes([])
}

fn is_dir_at(path Bytes) Bool {
	st := msstd_fs_stat_raw(path, true)
	if info := st { return info.mode / 4096 == 4 }

	return false
}

fn mkdir_recursive(path Bytes, depth Int) Void! {
	res := msstd_fs_path_op(0, path, empty_bytes(), 448, 0, false)
	if res.is_ok() { return res }

	kind := res.err().kind.clone() or ""

	if kind == "ENOENT" and depth < FS_OPS_MAX_DEPTH {
		up := bytes_dirname(path)

		if up.length() > 0 and up != path {
			mkdir_recursive(up, depth + 1)?

			retry := msstd_fs_path_op(0, path, empty_bytes(), 448, 0, false)
			if retry.is_ok() { return retry }

			rkind := retry.err().kind.clone() or ""
			if rkind != "ENOENT" and is_dir_at(path) { return ok() }

			return retry
		}
	}

	if kind != "ENOENT" and is_dir_at(path) { return ok() }

	return res
}

export fn fs_create_directory(path Bytes, recursive Bool) Void! {
	if not valid_fs_bytes(path) { return error(invalid_fs()) }

	res := if recursive {
		mkdir_recursive(path, 0)
	} else {
		msstd_fs_path_op(0, path, empty_bytes(), 448, 0, false)
	}
	if res.is_ok() { return res }

	return error(wrap_fs_error(res.err(), lossy_utf8(path)))
}

fn trim_trailing_seps(path Bytes) Bytes {
	windows := path_host_windows()
	var n = path.length()

	while n > 1 {
		b := path[n - 1]
		if b != 47 and not (windows and b == 92) { break }

		n -= 1
	}

	return path.view(0, n).clone()
}

fn refuse_ancestors(target NativeStat, start Bytes) Void! {
	var ancestor = start.clone()

	while true {
		up_raw := msstd_fs_stat_raw(ancestor, true)?
		if target.device == up_raw.device and target.inode == up_raw.inode {
			return error(invalid_fs())
		}

		next := bytes_dirname(ancestor)
		if next == ancestor { break }

		ancestor = next
	}
}

fn removal_target(given Bytes) Bytes! {
	base := bytes_basename(given)
	base_str := lossy_utf8(base)
	if not valid_fs_bytes(given) or base_str == "." or base_str == ".." {
		return error(invalid_fs())
	}

	cwd_res := msstd_process_working_directory()
	if cwd_res.is_error() { return error(invalid_fs()) }

	cwd := cwd_res.get().view_bytes()
	joined := trim_trailing_seps(
		if bytes_is_absolute(given) {
			given.clone()
		} else {
			bytes_join(cwd, given)
		}
	)
	cleaned := bytes_clean(joined)
	if bytes_dirname(cleaned) == cleaned { return error(invalid_fs()) }

	canon_cwd := msstd_fs_canonicalize(cwd)?
	target_res := msstd_fs_stat_raw(joined, false)

	if target_res.is_ok() {
		raw := target_res.get()
		if raw.mode / 4096 == 4 {
			refuse_ancestors(raw, canon_cwd)?
		}
	} else {
		kind := target_res.err().kind.clone() or ""
		if kind != "ENOENT" { return error(target_res.err().clone()) }
	}

	return ok(joined)
}

fn remove_tree_at(path Bytes, depth Int) Void! {
	if depth > FS_OPS_MAX_DEPTH {
		return error(Error("remove: limit exceeded", kind: "EIO"))
	}

	entries := msstd_fs_scandir_typed(path)?

	for entry in entries {
		child := bytes_join(path, entry.name)
		st := msstd_fs_stat_raw(child, false)

		if st.is_ok() {
			if st.get().mode / 4096 == 4 {
				remove_tree_at(child, depth + 1)?
			} else {
				msstd_fs_path_op(1, child, empty_bytes(), 0, 0, false)?
			}
		} else {
			kind := st.err().kind.clone() or ""
			if kind != "ENOENT" {
				msstd_fs_path_op(1, child, empty_bytes(), 0, 0, false)?
			}
		}
	}

	return msstd_fs_path_op(1, path, empty_bytes(), 0, 0, false)
}

fn remove_tree(path Bytes) Void! {
	st := msstd_fs_stat_raw(path, false)

	if st.is_error() {
		kind := st.err().kind.clone() or ""
		if kind == "ENOENT" { return ok() }

		return error(st.err().clone())
	}

	if st.get().mode / 4096 == 4 { return remove_tree_at(path, 0) }

	return msstd_fs_path_op(1, path, empty_bytes(), 0, 0, false)
}

export fn fs_remove(path Bytes, recursive Bool) Void! {
	res := fs_remove_inner(path, recursive)
	if res.is_ok() { return res }

	return error(wrap_fs_error(res.err(), lossy_utf8(path)))
}

fn fs_remove_inner(path Bytes, recursive Bool) Void! {
	target := removal_target(path)?
	if recursive { return remove_tree(target) }

	return msstd_fs_path_op(1, target, empty_bytes(), 0, 0, false)
}

export fn fs_temporary_remove(path String) Void! {
	return remove_tree(path.view_bytes())
}

export fn fs_rename(source, destination String) Void! {
	res := msstd_fs_path_op(
		2,
		source.view_bytes(),
		destination.view_bytes(),
		0,
		0,
		false,
	)
	if res.is_ok() { return res }

	return error(wrap_fs_error(res.err(), f"{source} -> {destination}"))
}

export fn fs_hard_link(source, destination String) Void! {
	return msstd_fs_path_op(
		3,
		source.view_bytes(),
		destination.view_bytes(),
		0,
		0,
		false,
	)
}

export fn fs_create_link(path, target Bytes) Void! {
	res := msstd_fs_path_op(4, path, target, 0, 0, false)
	if res.is_ok() { return res }

	return error(wrap_fs_error(res.err(), lossy_utf8(path)))
}

export fn fs_chmod(path Bytes, mode Int, follow Bool) Void! {
	res := msstd_fs_path_op(5, path, empty_bytes(), mode, 0, follow)
	if res.is_ok() { return res }

	return error(wrap_fs_error(res.err(), lossy_utf8(path)))
}

export fn fs_access(path String, mode Int) Void! {
	res := msstd_fs_path_op(6, path.view_bytes(), empty_bytes(), mode, 0, false)
	if res.is_ok() { return res }

	return error(wrap_fs_error(res.err(), path))
}

export fn fs_chown(path String, uid, gid Int, follow Bool) Void! {
	res := msstd_fs_path_op(7, path.view_bytes(), empty_bytes(), uid, gid, follow)
	if res.is_ok() { return res }

	return error(wrap_fs_error(res.err(), path))
}

export fn fs_truncate(path String, size Int) Void! {
	res := msstd_fs_path_op(8, path.view_bytes(), empty_bytes(), size, 0, false)
	if res.is_ok() { return res }

	return error(wrap_fs_error(res.err(), path))
}

fn raw_tmpdir() String! {
	var sz CSize = 1024
	var buf = c_memory[UInt8](1024)?
	var rc = uv_os_tmpdir(buf.pointer(), pointer_to(sz))

	if rc < 0 and msstd_uv_is_err(rc, "ENOBUFS") {
		need := sz.to_int() or 0
		if need <= 0 { return ok("") }

		buf = c_memory[UInt8](need)?
		sz = need.to_uint64() or 0
		rc = uv_os_tmpdir(buf.pointer(), pointer_to(sz))
	}

	if rc != 0 { return ok("") }

	ms_path_from_os(buf.pointer(), sz)

	n := sz.to_int() or 0
	return ok(lossy_utf8(buf.to_bytes().slice(0, n)?))
}

fn random_u32() Int {
	if buf := c_memory[UInt8](4) {
		if RAND_bytes(buf.pointer(), 4) == 1 {
			if v := buf.to_bytes().uint32_le(
				0
			) { return v.to_int() }
		}
	}

	mask UInt64 := 4294967295
	return (uv_hrtime() & mask).to_int() or 0
}

export fn fs_temporary_root() String {
	raw := raw_tmpdir().get_or("")
	if raw.is_empty() { return "" }
	if bytes_is_absolute(raw.view_bytes()) { return raw }

	cwd := msstd_process_working_directory()
	if cwd_path := cwd {
		return lossy_utf8(bytes_join(cwd_path.view_bytes(), raw.view_bytes()))
	}

	return raw
}

fn valid_temp_prefix(prefix String) Bool {
	raw := prefix.view_bytes()
	if raw.is_empty() { return false }

	return (
		raw.index_of_byte(47) == null
		and raw.index_of_byte(92) == null
		and raw.index_of_byte(0) == null
	)
}

export fn fs_temporary_directory(pattern String) String! {
	if not valid_temp_prefix(pattern) { return error(invalid_fs()) }

	root := fs_temporary_root()
	if root.is_empty() { return error(Error("service unavailable", kind: "EAGAIN")) }

	var prefix = pattern.clone()
	var suffix = ""
	star := pattern.last_index_of("*")

	if star != null {
		prefix = pattern.slice(0, star)
		suffix = pattern.slice(star + 1, pattern.length())
	}

	sep := if root.ends_with(
		"/"
	) or root.ends_with("\\") { "" } else { "/" }
	var tries = 0

	while tries < 10000 {
		tries += 1

		digits := random_u32()
		candidate := f"{root}{sep}{prefix}{digits}{suffix}"
		made := msstd_fs_path_op(
			0,
			candidate.view_bytes(),
			empty_bytes(),
			448,
			0,
			false,
		)
		if made.is_ok() { return ok(candidate) }

		kind := made.err().kind.clone() or ""
		if kind != "EEXIST" { return error(wrap_fs_error(made.err(), candidate)) }
	}

	return error(Error(f"already exists: {pattern}", kind: "EEXIST"))
}

export fn fs_file_chmod(file NativeFile, mode Int) Void! {
	void msstd_fs_file_op(file, 5, mode, 0)?
}

export fn fs_file_chown(file NativeFile, uid, gid Int) Void! {
	void msstd_fs_file_op(file, 6, uid, gid)?
}

export fn fs_file_truncate(file NativeFile, size Int) Void! {
	void msstd_fs_file_op(file, 0, size, 0)?
}

export fn fs_file_sync(file NativeFile) Void! {
	void msstd_fs_file_op(file, 1, 0, 0)?
}

export fn fs_file_data_sync(file NativeFile) Void! {
	void msstd_fs_file_op(file, 2, 0, 0)?
}

export fn fs_file_try_lock(file NativeFile, exclusive Bool) Int! {
	return msstd_fs_file_op(file, 3, if exclusive { 1 } else { 0 }, 0)
}

export fn fs_file_unlock(file NativeFile) Void! {
	void msstd_fs_file_op(file, 4, 0, 0)?
}

export fn fs_file_read_at(file NativeFile, offset Int, max_bytes Int?) Bytes! {
	var want = FS_READ_CHUNK
	limit := max_bytes

	if limit != null {
		if limit <= 0 { return error(invalid_fs()) }

		if limit < want { want = limit }
	}

	return msstd_fs_file_pread(file, offset, want, true)
}

export fn fs_file_write_at(file NativeFile, offset Int, data Bytes) Void! {
	return msstd_fs_file_pwrite(file, offset, data, true)
}

export fn fs_file_read_vectors(
	file NativeFile,
	sizes List[Int],
	offset Int,
) List[Bytes]! {
	var total = 0
	var bad = offset < -1

	for sz in sizes {
		if sz < 0 {
			bad = true
		} else if not bad and sz > LIMIT_UNBOUNDED - total {
			bad = true
		} else if not bad {
			total += sz
		}
	}

	if bad or sizes.is_empty() {
		void msstd_fs_file_pread(file, 0, 0, false)?
		if bad { return error(invalid_fs()) }

		return ok([])
	}

	var cur = offset
	var out = List[Bytes]()

	for sz in sizes {
		part := msstd_fs_file_pread(file, if cur < 0 { 0 } else { cur }, sz, cur >= 0)?
		if cur >= 0 { cur += part.length() }
		out.append(part)
	}

	return ok(out)
}

export fn fs_file_write_vectors(
	file NativeFile,
	buffers List[Bytes],
	offset Int,
) Void! {
	if offset < -1 {
		return msstd_fs_file_pwrite(file, -1, empty_bytes(), true)
	}
	if buffers.is_empty() {
		return msstd_fs_file_pwrite(file, offset, empty_bytes(), offset >= 0)
	}

	var cur = offset

	for buf in buffers {
		msstd_fs_file_pwrite(file, if cur < 0 { 0 } else { cur }, buf, cur >= 0)?
		if cur >= 0 { cur += buf.length() }
	}
}

// ---- Snapshots and polling watcher ----

type SnapEntry {
	path Bytes
	mode, size, seconds, nanos Int
}

fn snapshot_visit(
	path Bytes,
	depth Int,
	recursive Bool,
	max Int,
	var snap List[SnapEntry],
) Void! {
	if snap.length() >= max or depth > FS_OPS_MAX_DEPTH {
		return error(overflow_fs())
	}
	if path.decode_utf8() == null {
		return error(Error("operation not supported", kind: "ENOTSUP"))
	}

	res := msstd_fs_stat_raw(path, false)

	if res.is_error() {
		kind := res.err().kind.clone() or ""
		if depth > 0 and kind == "ENOENT" { return ok() }

		return error(res.err().clone())
	}

	raw := res.get()
	snap.append(
		SnapEntry(
			path: path.clone(),
			mode: raw.mode,
			size: raw.size,
			seconds: raw.m_sec,
			nanos: raw.m_ns,
		)
	)
	if raw.mode / 4096 != 4 or (depth > 0 and not recursive) { return ok() }

	entries := msstd_fs_scandir_typed(path)?
	for entry in entries {
		snapshot_visit(bytes_join(path, entry.name), depth + 1, recursive, max, snap)?
	}
}

fn snapshot_take(root String, recursive Bool, max Int) List[SnapEntry]! {
	var snap = List[SnapEntry]()
	snapshot_visit(root.view_bytes(), 0, recursive, max, snap)?
	if snap.length() > 1 {
		snap.sort((a, b) => compare_bytes(a.path, b.path))
	}
	return ok(snap)
}

fn same_snap(a, b SnapEntry) Bool {
	return (
		a.mode == b.mode
		and a.size == b.size
		and a.seconds == b.seconds
		and a.nanos == b.nanos
	)
}

fn push_event(var out List[FileEvent], path Bytes, kind String) Void {
	out.append(FileEvent(normalize(lossy_utf8(path)), kind.clone()))
}

fn snapshot_diff(before, now List[SnapEntry]) List[FileEvent] {
	var out = List[FileEvent]()
	var i = 0
	var j = 0
	nb := before.length()
	nn := now.length()

	while i < nb and j < nn {
		old := before[i]
		fresh := now[j]
		ord := compare_bytes(old.path, fresh.path)

		if ord < 0 {
			push_event(out, old.path, "rename")
			i += 1
		} else if ord > 0 {
			push_event(out, fresh.path, "rename")
			j += 1
		} else {
			if not same_snap(old, fresh) {
				push_event(out, fresh.path, "change")
			}
			i += 1
			j += 1
		}
	}

	while i < nb {
		push_event(out, before[i].path, "rename")
		i += 1
	}

	while j < nn {
		push_event(out, now[j].path, "rename")
		j += 1
	}

	return out
}

type PollWatchSource {
	root String
	recursive Bool
	interval_ns, max_entries Int
	before List[SnapEntry]
	pending List[FileEvent]
	gone, closed Bool
}

fn var PollWatchSource.next() FileEvent?! {
	while true {
		queued := self.pending.pop()
		if queued != null { return ok(queued) }
		if self.closed {
			return error(Error("resource is closed", kind: "EBADF"))
		}
		if self.gone { return ok(null) }

		msstd_fs_wait_tick(self.interval_ns)?

		var fresh = List[SnapEntry]()
		taken := snapshot_take(self.root, self.recursive, self.max_entries)

		if taken.is_ok() {
			fresh = taken.get()
		} else {
			cause := taken.err()
			kind := cause.kind.clone() or ""
			if kind != "ENOENT" { return error(cause.clone()) }

			self.gone = true
		}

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
	path String,
	recursive Bool,
	interval Duration,
	max_entries Int?,
) ReadStream[FileEvent]! {
	ns := interval.to_nanoseconds()
	if max_entries != null and max_entries < 0 { return error(invalid_fs()) }
	if ns <= 0 or path.is_empty() or path.view_bytes().index_of_byte(0) != null {
		return error(invalid_fs())
	}

	limit := max_entries or LIMIT_UNBOUNDED
	snap_res := snapshot_take(path, recursive, limit)
	if snap_res.is_error() {
		return error(wrap_fs_error(snap_res.err(), path))
	}

	return ok(
		ReadStream[FileEvent](
			PollWatchSource(
				root: path.clone(),
				recursive: recursive,
				interval_ns: ns,
				max_entries: limit,
				before: snap_res.get(),
				pending: [],
				gone: false,
				closed: false,
			)
		)
	)
}

export fn fs_watch_native_checked(
	path String,
	recursive Bool,
	max_entries,
	max_events Int?,
	overflow String,
) RawWatcher! {
	if max_entries != null and max_entries < 0 { return error(invalid_fs()) }
	if max_entries != null and max_entries <= 0 { return error(invalid_fs()) }
	if max_events != null and (max_events <= 0 or max_events > WATCH_MAX_EVENTS) {
		return error(invalid_fs())
	}
	if overflow != "error" and overflow != "ignore" and overflow != "rescan" {
		return error(invalid_fs())
	}
	if path.is_empty() or path.view_bytes().index_of_byte(0) != null {
		return error(invalid_fs())
	}

	limit := max_entries or LIMIT_UNBOUNDED
	snap_res := snapshot_take(path, recursive, limit)
	if snap_res.is_error() {
		return error(wrap_fs_error(snap_res.err(), path))
	}

	return msstd_fs_watch_native(path, recursive, max_events, overflow)
}
