// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	BigInt, big_int_of_int from "@std/math/math.ms",
	DirectoryEntry, FileInfo, FileKind, OpenMode from "@std/os/fs.ms",
	Timestamp from "@std/time.ms",

	FILE_OP_CHMOD, FILE_OP_CHOWN, FILE_OP_DATA_SYNC, FILE_OP_SYNC, FILE_OP_TRUNCATE,
	FILE_OP_TRY_LOCK, FILE_OP_UNLOCK, PATH_OP_ACCESS, PATH_OP_CHMOD, PATH_OP_CHOWN,
	PATH_OP_LINK, PATH_OP_MKDIR, PATH_OP_REMOVE, PATH_OP_RENAME, PATH_OP_SYMLINK,
	PATH_OP_TRUNCATE, ms_host_tmp_dir, msstd_fs_exists, msstd_fs_file_op,
	msstd_fs_file_pwrite, msstd_fs_file_stat_raw, msstd_fs_open, msstd_fs_path_op,
	msstd_fs_scandir_typed, msstd_fs_stat_raw from "@std/internal/abi/fs.ms",
	MsFsDirEntry, MsFsStatRaw from "@std/internal/abi/types.ms",
	entropy_bytes from "@std/internal/crypto/random.ms",
	NativeFile, file_pread, fs_canonicalize, fs_file_name from "@std/internal/fs/fs.ms",
	lossy_utf8, valid_fs_bytes, wrap_fs_error from "@std/internal/fs/path.ms",
	bytes_basename, bytes_clean, bytes_dirname, bytes_is_absolute,
	bytes_join from "@std/internal/path/core.ms",
	path_host_windows from "@std/internal/path/host.ms",
	msstd_process_working_directory from "@std/internal/process/process.ms",
	NO_POS, invalid_input, limit_exceeded,
	unsupported from "@std/internal/runtime/errors.ms",
	monotonic_ns from "@std/internal/time/clock.ms",
)

export FS_OPS_MAX_DEPTH UInt := 4096
FS_READ_CHUNK UInt := 65536
// A native offset the host rejects with EINVAL, for UInt values above the signed range.
OUT_OF_RANGE_OFFSET Int := -2

// NOTE: Keep this module free of `// ms: effect` annotations so
// `TemporaryDirectory.close()` preserves its caller's `std.fs.write` effect.

fn bigint_from_u64(value UInt) BigInt {
	whole := value.to_int()
	if whole != null { return big_int_of_int(whole) }

	half := (value / 2).to_int() or 0
	return (
		big_int_of_int(half) * big_int_of_int(2)
		+ big_int_of_int((value % 2).to_int() or 0)
	)
}

fn bigint_from_seconds_nanos(seconds, nanoseconds Int) BigInt {
	if seconds == 0 { return big_int_of_int(nanoseconds) }

	scaled := big_int_of_int(seconds) * big_int_of_int(1000000000)
	if nanoseconds == 0 { return scaled }

	return scaled + big_int_of_int(nanoseconds)
}

export fn fs_open_raw(
	path &Bytes, mode OpenMode, exclusive Bool, permissions UInt
) NativeFile! {
	return ok(
		NativeFile(
			raw: msstd_fs_open(
				path, open_code(mode, exclusive), permissions
			)?
		)
	)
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

fn kind_of_mode(mode UInt) FileKind {
	fmt := mode / 4096
	if fmt == 4 { return FileKind.Directory }
	if fmt == 10 { return FileKind.Symlink }
	if fmt == 1 { return FileKind.Fifo }
	if fmt == 12 { return FileKind.Socket }
	if fmt == 6 { return FileKind.BlockDevice }
	if fmt == 2 { return FileKind.CharDevice }

	return FileKind.File
}

fn fs_build_file_info(name String, raw &MsFsStatRaw) FileInfo {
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
		"size": bigint_from_u64(raw.size), "mode": bigint_from_u64(raw.mode),
		"device": bigint_from_u64(raw.device), "inode": bigint_from_u64(raw.inode),
		"links": bigint_from_u64(raw.links), "uid": bigint_from_u64(raw.uid),
		"gid": bigint_from_u64(raw.gid), "block_size": bigint_from_u64(raw.block_size),
		"blocks": bigint_from_u64(raw.blocks), "rdev": bigint_from_u64(raw.rdev),
		"accessed_ns": bigint_from_seconds_nanos(accessed.seconds, accessed.nanos),
		"modified_ns": bigint_from_seconds_nanos(modified.seconds, modified.nanos),
		"changed_ns": bigint_from_seconds_nanos(changed.seconds, changed.nanos),
		"created_ns": bigint_from_seconds_nanos(created_ts.seconds, created_ts.nanos)
	}
	return FileInfo(
		name: name, size: raw.size, kind: kind_of_mode(raw.mode), modified: modified,
		accessed: accessed, changed: changed, mode: raw.mode,
		permissions: raw.mode % 4096, block_size: raw.block_size, blocks: raw.blocks,
		rdev: raw.rdev, exact: exact, device: raw.device, inode: raw.inode,
		links: raw.links, uid: raw.uid, gid: raw.gid,
		created: if has_created { created_ts } else { null }
	)
}

export fn fs_stat(path &Bytes, follow Bool) FileInfo! {
	raw := msstd_fs_stat_raw(path, follow)?
	return ok(
		fs_build_file_info(
			lossy_utf8(bytes_basename(path_host_windows(), path)), raw
		)
	)
}

export fn fs_file_stat(file &NativeFile) FileInfo! {
	raw := msstd_fs_file_stat_raw(file.raw)?
	base := bytes_basename(path_host_windows(), fs_file_name(file))
	text := base.decode_utf8()
	if text == null { return error(unsupported()) }

	return ok(fs_build_file_info(text, raw))
}

export fn fs_scandir_names(path &Bytes) List[Bytes]! {
	entries := msstd_fs_scandir_typed(path)?
	return ok(entries.map(entry => entry.name.clone()))
}

fn resolve_entry(dir &Bytes, raw &MsFsDirEntry) DirectoryEntry {
	var is_dir = raw.kind == 2
	var is_link = raw.kind == 3

	if raw.kind == 0 {
		st := msstd_fs_stat_raw(bytes_join(path_host_windows(), dir, raw.name), false)

		if info := st {
			fmt := info.mode / 4096
			is_dir = fmt == 4
			is_link = fmt == 10
		}
	}

	return DirectoryEntry(
		name: lossy_utf8(raw.name), directory: is_dir, symlink: is_link
	)
}

fn scan_directory_entries(
	path &String, max_entries UInt?, sorted Bool
) List[DirectoryEntry]! {
	raw_path := path.view_bytes()
	if not valid_fs_bytes(raw_path) { return error(invalid_input()) }

	st := msstd_fs_stat_raw(raw_path, true)
	if st.is_error() {
		return error(wrap_fs_error(st.err(), path))
	}
	if st.get().mode / 4096 != 4 {
		return error(wrap_fs_error(invalid_input(), path))
	}

	raw_entries := msstd_fs_scandir_typed(raw_path)?
	if max_entries != null and raw_entries.length() > max_entries {
		return error(wrap_fs_error(limit_exceeded(), path))
	}

	var out = raw_entries.map(item => resolve_entry(raw_path, item))
	if sorted {
		out.sort((a, b) => a.name.compare(b.name))
	}
	return ok(out)
}

export fn fs_list(path &String, max_entries UInt?) List[DirectoryEntry]! {
	return scan_directory_entries(path, max_entries, true)
}

export fn fs_open_directory_entries(path &String) List[DirectoryEntry]! {
	return scan_directory_entries(path, null, false)
}

// Owner-only access (0700) for directories made on the caller's behalf.
PRIVATE_DIR_MODE Int := 448

fn empty_bytes() Bytes {
	return Bytes([])
}

fn is_dir_at(path &Bytes) Bool {
	st := msstd_fs_stat_raw(path, true)
	if info := st { return info.mode / 4096 == 4 }

	return false
}

fn mkdir_one(path &Bytes) Void! {
	return msstd_fs_path_op(
		PATH_OP_MKDIR, path, empty_bytes(), PRIVATE_DIR_MODE, 0, false
	)
}

// Retries creating `path` after its parent was created.
fn mkdir_after_parent(path &Bytes) Void! {
	retry := mkdir_one(path)
	if retry.is_ok() { return retry }

	rkind := retry.err().kind.clone() or ""
	if rkind != "ENOENT" and is_dir_at(path) { return ok() }

	return retry
}

fn mkdir_recursive(path &Bytes, depth UInt) Void! {
	res := mkdir_one(path)
	if res.is_ok() { return res }

	kind := res.err().kind.clone() or ""

	if kind == "ENOENT" and depth < FS_OPS_MAX_DEPTH {
		up := bytes_dirname(path_host_windows(), path)

		if up.length() > 0 and up != path {
			mkdir_recursive(up, depth + 1)?
			return mkdir_after_parent(path)
		}
	}

	if kind != "ENOENT" and is_dir_at(path) { return ok() }

	return res
}

export fn fs_create_directory(path &Bytes, recursive Bool) Void! {
	if not valid_fs_bytes(path) { return error(invalid_input()) }
	return if recursive {
		mkdir_recursive(path, 0)
	} else {
		mkdir_one(path)
	}.map_error(e => wrap_fs_error(e, lossy_utf8(path)))
}

fn trim_trailing_seps(path &Bytes) Bytes {
	windows := path_host_windows()
	var n = path.length()

	while n > 1 {
		b := path[n - 1]
		if b != b'/' and not (windows and b == b'\\') { break }

		n -= 1
	}

	return path.view(0, n).clone()
}

fn refuse_ancestors(target &MsFsStatRaw, start &Bytes) Void! {
	var ancestor = start.clone()

	while true {
		up_raw := msstd_fs_stat_raw(ancestor, true)?
		if target.device == up_raw.device and target.inode == up_raw.inode {
			return error(invalid_input())
		}

		next := bytes_dirname(path_host_windows(), ancestor)
		if next == ancestor { break }

		ancestor = next
	}
}

fn invalid_removal_name(given &Bytes) Bool {
	base_str := lossy_utf8(bytes_basename(path_host_windows(), given))
	return not valid_fs_bytes(given) or base_str == "." or base_str == ".."
}

// Refuses removing a directory that contains the working directory.
fn check_removal_target(joined, canon_cwd &Bytes) Void! {
	target_res := msstd_fs_stat_raw(joined, false)

	if target_res.is_ok() {
		raw := target_res.get()
		if raw.mode / 4096 == 4 { return refuse_ancestors(raw, canon_cwd) }

		return ok()
	}

	kind := target_res.err().kind.clone() or ""
	if kind != "ENOENT" { return error(target_res.into_err()) }
}

fn removal_target(given &Bytes) Bytes! {
	if invalid_removal_name(given) { return error(invalid_input()) }

	cwd_res := msstd_process_working_directory()
	if cwd_res.is_error() { return error(invalid_input()) }

	cwd := cwd_res.get().view_bytes()
	joined := trim_trailing_seps(
		if bytes_is_absolute(path_host_windows(), given) {
			given.clone()
		} else {
			bytes_join(path_host_windows(), cwd, given)
		}
	)
	cleaned := bytes_clean(path_host_windows(), joined)
	if bytes_dirname(path_host_windows(), cleaned) == cleaned {
		return error(invalid_input())
	}

	canon_cwd := fs_canonicalize(cwd)?
	check_removal_target(joined, canon_cwd)?
	return ok(joined)
}

fn remove_leaf(path &Bytes) Void! {
	return msstd_fs_path_op(PATH_OP_REMOVE, path, empty_bytes(), 0, 0, false)
}

fn remove_child(child &Bytes, depth UInt) Void! {
	st := msstd_fs_stat_raw(child, false)

	if st.is_ok() {
		if st.get().mode / 4096 == 4 { return remove_tree_at(child, depth + 1) }
		return remove_leaf(child)
	}

	kind := st.err().kind.clone() or ""
	if kind != "ENOENT" { return remove_leaf(child) }
}

fn remove_tree_at(path &Bytes, depth UInt) Void! {
	if depth > FS_OPS_MAX_DEPTH {
		return error(Error("remove: limit exceeded", kind: "EIO"))
	}

	entries := msstd_fs_scandir_typed(path)?
	for entry in entries {
		remove_child(bytes_join(path_host_windows(), path, entry.name), depth)?
	}
	return remove_leaf(path)
}

fn remove_tree(path &Bytes) Void! {
	st := msstd_fs_stat_raw(path, false)

	if st.is_error() {
		kind := st.err().kind.clone() or ""
		if kind == "ENOENT" { return ok() }

		return error(st.into_err())
	}

	if st.get().mode / 4096 == 4 { return remove_tree_at(path, 0) }

	return remove_leaf(path)
}

export fn fs_remove(path &Bytes, recursive Bool) Void! {
	return fs_remove_inner(path, recursive).map_error(
		e => wrap_fs_error(e, lossy_utf8(path))
	)
}

fn fs_remove_inner(path &Bytes, recursive Bool) Void! {
	target := removal_target(path)?
	if recursive { return remove_tree(target) }

	return remove_leaf(target)
}

export fn fs_temporary_remove(path &String) Void! {
	return remove_tree(path.view_bytes())
}

export fn fs_rename(source, destination &String) Void! {
	return msstd_fs_path_op(
		PATH_OP_RENAME, source.view_bytes(), destination.view_bytes(), 0, 0, false
	).map_error(e => wrap_fs_error(e, f"{source} -> {destination}"))
}

export fn fs_hard_link(source, destination &String) Void! {
	return msstd_fs_path_op(
		PATH_OP_LINK, source.view_bytes(), destination.view_bytes(), 0, 0, false
	)
}

export fn fs_create_link(path, target &Bytes) Void! {
	return msstd_fs_path_op(PATH_OP_SYMLINK, path, target, 0, 0, false).map_error(
		e => wrap_fs_error(e, lossy_utf8(path))
	)
}

export fn fs_chmod(path &Bytes, mode UInt, follow Bool) Void! {
	return msstd_fs_path_op(
		PATH_OP_CHMOD, path, empty_bytes(), mode.to_int() or -1, 0, follow
	).map_error(e => wrap_fs_error(e, lossy_utf8(path)))
}

export fn fs_access(path &String, mode UInt) Void! {
	return msstd_fs_path_op(
		PATH_OP_ACCESS, path.view_bytes(), empty_bytes(), mode.to_int() or -1, 0, false
	).map_error(e => wrap_fs_error(e, path))
}

export fn fs_chown(path &String, uid, gid Int, follow Bool) Void! {
	return msstd_fs_path_op(
		PATH_OP_CHOWN, path.view_bytes(), empty_bytes(), uid, gid, follow
	).map_error(e => wrap_fs_error(e, path))
}

export fn fs_truncate(path &String, size UInt) Void! {
	return msstd_fs_path_op(
		PATH_OP_TRUNCATE, path.view_bytes(), empty_bytes(),
		size.to_int() or OUT_OF_RANGE_OFFSET, 0, false
	).map_error(e => wrap_fs_error(e, path))
}

fn random_u32() Int {
	if buf := entropy_bytes(4) {
		if v := buf.uint32_le(0) { return v.to_int() }
	}

	mask UInt := 4294967295
	return (monotonic_ns() & mask).to_int() or 0
}

export fn fs_temporary_root() String {
	raw := ms_host_tmp_dir()
	if raw.is_empty() { return "" }
	if bytes_is_absolute(path_host_windows(), raw) { return lossy_utf8(raw) }

	cwd := msstd_process_working_directory()
	if cwd_path := cwd {
		return lossy_utf8(bytes_join(path_host_windows(), cwd_path.view_bytes(), raw))
	}

	return lossy_utf8(raw)
}

fn valid_temp_prefix(prefix &String) Bool {
	raw := prefix.view_bytes()
	if raw.is_empty() { return false }

	return (
		raw.index_of_byte(47) == null and raw.index_of_byte(92) == null
		and raw.index_of_byte(0) == null
	)
}

export fn fs_temporary_directory(pattern &String) String! {
	if not valid_temp_prefix(pattern) { return error(invalid_input()) }

	root := fs_temporary_root()
	if root.is_empty() { return error(Error("service unavailable", kind: "EAGAIN")) }

	var prefix = pattern.clone()
	var suffix = ""
	star := pattern.last_index_of("*")

	if star != null {
		prefix = pattern.slice(0, star)
		suffix = pattern.slice(star + 1, pattern.length())
	}

	sep := if root.ends_with("/") or root.ends_with("\\") { "" } else { "/" }
	var tries = 0

	while tries < 10000 {
		tries += 1

		digits := random_u32()
		candidate := f"{root}{sep}{prefix}{digits}{suffix}"
		made := mkdir_one(candidate.view_bytes())
		if made.is_ok() { return ok(candidate) }

		kind := made.err().kind.clone() or ""
		if kind != "EEXIST" { return error(wrap_fs_error(made.err(), candidate)) }
	}

	return error(Error(f"already exists: {pattern}", kind: "EEXIST"))
}

export fn fs_file_chmod(file &NativeFile, mode UInt) Void! {
	void msstd_fs_file_op(file.raw, FILE_OP_CHMOD, mode.to_int() or -1, 0)?
}

export fn fs_file_chown(file &NativeFile, uid, gid Int) Void! {
	void msstd_fs_file_op(file.raw, FILE_OP_CHOWN, uid, gid)?
}

export fn fs_file_truncate(file &NativeFile, size UInt) Void! {
	void msstd_fs_file_op(
		file.raw, FILE_OP_TRUNCATE, size.to_int() or OUT_OF_RANGE_OFFSET, 0
	)?
}

export fn fs_file_sync(file &NativeFile) Void! {
	void msstd_fs_file_op(file.raw, FILE_OP_SYNC, 0, 0)?
}

export fn fs_file_data_sync(file &NativeFile) Void! {
	void msstd_fs_file_op(file.raw, FILE_OP_DATA_SYNC, 0, 0)?
}

// Whether the lock was taken; false when another handle holds a conflicting one.
export fn fs_file_try_lock(file &NativeFile, exclusive Bool) Bool! {
	taken := msstd_fs_file_op(
		file.raw, FILE_OP_TRY_LOCK, if exclusive { 1 } else { 0 }, 0
	)?
	return ok(taken == 1)
}

export fn fs_file_unlock(file &NativeFile) Void! {
	void msstd_fs_file_op(file.raw, FILE_OP_UNLOCK, 0, 0)?
}

export fn fs_file_read_at(file &NativeFile, offset UInt, max_bytes UInt?) Bytes! {
	var want = FS_READ_CHUNK
	limit := max_bytes

	if limit != null {
		if limit == 0 { return error(invalid_input()) }

		if limit < want { want = limit }
	}

	return file_pread(file, offset, want, true)
}

export fn fs_file_write_at(file &NativeFile, offset UInt, data &Bytes) Void! {
	return msstd_fs_file_pwrite(file.raw, offset, data, true)
}

// Whether the sizes cannot describe a vectored read.
fn vectors_invalid(sizes &List[UInt]) Bool {
	var total UInt = 0

	for sz in sizes {
		if sz > NO_POS - total { return true }

		total += sz
	}

	return false
}

fn read_each(file &NativeFile, sizes &List[UInt], offset UInt?) List[Bytes]! {
	var cur = offset
	var out = List[Bytes](reserve: sizes.length())

	for sz in sizes {
		at := cur or 0
		part := file_pread(file, at, sz, cur != null)?
		if cur != null { cur = at + part.length() }
		out.append(part)
	}

	return ok(out)
}

// Reads consecutive buffers; a null `offset` reads from the current position.
export fn fs_file_read_vectors(
	file &NativeFile, sizes &List[UInt], offset UInt?
) List[Bytes]! {
	bad := vectors_invalid(sizes)

	if bad or sizes.is_empty() {
		void file_pread(file, 0, 0, false)?
		if bad { return error(invalid_input()) }

		return ok([])
	}

	return read_each(file, sizes, offset)
}

// Writes every buffer; a null `offset` uses the current position.
export fn fs_file_write_vectors(
	file &NativeFile, buffers &List[Bytes], offset UInt?
) Void! {
	if buffers.is_empty() {
		at := offset or 0
		return msstd_fs_file_pwrite(file.raw, at, empty_bytes(), offset != null)
	}

	var cur = offset

	for buf in buffers {
		at := cur or 0
		msstd_fs_file_pwrite(file.raw, at, buf, cur != null)?
		if cur != null { cur = at + buf.length() }
	}
}

// The runtime's open code: the order of fopen modes `r r+ w wx w+ wx+ a ax a+ ax+`.
// `exclusive` makes creation exclusive, which only the creating modes have.
fn open_code(mode OpenMode, exclusive Bool) Int {
	base := match mode {
		Read => 0
		ReadWrite => 1
		Write => 2
		WriteRead => 4
		Append => 6
		AppendRead => 8
	}

	if exclusive and base >= 2 { return base + 1 }

	return base
}

// Whether `path` names anything; a missing path is false.
export fn fs_exists(path &String, follow_links Bool) Bool! {
	found := msstd_fs_exists(path, follow_links)?
	return ok(found != 0)
}
