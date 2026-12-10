// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CInt, CMemory, CSize, Ptr, c_memory, pointer_to from "@std/c.ms",
	BigInt, big_int_of_int from "@std/math/math.ms",
	DirectoryEntry, FileInfo, FileKind, OpenMode from "@std/os/fs.ms",
	Timestamp from "@std/time.ms",

	msstd_process_working_directory from "@std/internal/env.ms",
	invalid_input, limit_exceeded from "@std/internal/errors.ms",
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
	msstd_fs_stat_raw from "@std/internal/fs.ms",
	LIMIT_UNBOUNDED,
	bytes_basename,
	bytes_clean,
	bytes_dirname,
	bytes_is_absolute,
	bytes_join,
	lossy_utf8,
	valid_fs_bytes,
	wrap_fs_error from "@std/internal/fs_path.ms",
	path_host_windows from "@std/internal/path_host.ms",
	msstd_uv_is_err from "@std/internal/system.ms",
)

extern fn uv_os_tmpdir(buf Ptr[UInt8], size Ptr[CSize]) CInt

extern fn ms_path_from_os(text Ptr[UInt8], size CSize) Void

extern fn RAND_bytes(buf Ptr[UInt8], num CInt) CInt

extern fn uv_hrtime() UInt64

export FS_OPS_MAX_DEPTH UInt := 4096
FS_READ_CHUNK UInt := 65536
// A native offset the host rejects with EINVAL, for UInt values above the signed range.
OUT_OF_RANGE_OFFSET Int := -2
FS_OPEN_FLAGS := ["r", "r+", "w", "wx", "w+", "wx+", "a", "ax", "a+", "ax+"]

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

export fn fs_open_mode_code(flags &String) Int {
	for i in 0..FS_OPEN_FLAGS.length() {
		if FS_OPEN_FLAGS[i] == flags { return i.to_int() or -1 }
	}
	return -1
}

export fn fs_open_raw(path &Bytes, flags &String, mode UInt) NativeFile! {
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

export fn fs_build_file_info(name &String, raw &NativeStat) FileInfo {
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
		name: name.clone(), size: raw.size, kind: kind_of_mode(raw.mode),
		modified: modified, accessed: accessed, changed: changed, mode: raw.mode,
		permissions: raw.mode % 4096, block_size: raw.block_size, blocks: raw.blocks,
		rdev: raw.rdev, exact: exact, device: raw.device, inode: raw.inode,
		links: raw.links, uid: raw.uid, gid: raw.gid,
		created: if has_created { created_ts } else { null }
	)
}

export fn fs_stat(path &Bytes, follow Bool) FileInfo! {
	raw := msstd_fs_stat_raw(path, follow)?
	return ok(fs_build_file_info(lossy_utf8(bytes_basename(path)), raw))
}

export fn fs_file_stat(file &NativeFile) FileInfo! {
	raw := msstd_fs_file_stat_raw(file)?
	base := bytes_basename(msstd_fs_file_name(file).view_bytes())
	text := base.decode_utf8()
	if text == null { return error(Error("operation not supported", kind: "ENOTSUP")) }

	return ok(fs_build_file_info(text, raw))
}

export fn fs_scandir_names(path &Bytes) List[Bytes]! {
	entries := msstd_fs_scandir_typed(path)?
	return ok(entries.map(entry => entry.name.clone()))
}

fn resolve_entry(dir &Bytes, raw &NativeDirEntry) DirectoryEntry {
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

fn empty_bytes() Bytes {
	return Bytes([])
}

fn is_dir_at(path &Bytes) Bool {
	st := msstd_fs_stat_raw(path, true)
	if info := st { return info.mode / 4096 == 4 }

	return false
}

fn mkdir_one(path &Bytes) Void! {
	return msstd_fs_path_op(0, path, empty_bytes(), 448, 0, false)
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
		up := bytes_dirname(path)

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

	res := if recursive {
		mkdir_recursive(path, 0)
	} else {
		msstd_fs_path_op(0, path, empty_bytes(), 448, 0, false)
	}
	if res.is_ok() { return res }

	return error(wrap_fs_error(res.err(), lossy_utf8(path)))
}

fn trim_trailing_seps(path &Bytes) Bytes {
	windows := path_host_windows()
	var n = path.length()

	while n > 1 {
		b := path[n - 1]
		if b != 47 and not (windows and b == 92) { break }

		n -= 1
	}

	return path.view(0, n).clone()
}

fn refuse_ancestors(target &NativeStat, start &Bytes) Void! {
	var ancestor = start.clone()

	while true {
		up_raw := msstd_fs_stat_raw(ancestor, true)?
		if target.device == up_raw.device and target.inode == up_raw.inode {
			return error(invalid_input())
		}

		next := bytes_dirname(ancestor)
		if next == ancestor { break }

		ancestor = next
	}
}

fn invalid_removal_name(given &Bytes) Bool {
	base_str := lossy_utf8(bytes_basename(given))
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
	if kind != "ENOENT" { return error(target_res.err().clone()) }
}

fn removal_target(given &Bytes) Bytes! {
	if invalid_removal_name(given) { return error(invalid_input()) }

	cwd_res := msstd_process_working_directory()
	if cwd_res.is_error() { return error(invalid_input()) }

	cwd := cwd_res.get().view_bytes()
	joined := trim_trailing_seps(
		if bytes_is_absolute(given) {
			given.clone()
		} else {
			bytes_join(cwd, given)
		}
	)
	cleaned := bytes_clean(joined)
	if bytes_dirname(cleaned) == cleaned { return error(invalid_input()) }

	canon_cwd := msstd_fs_canonicalize(cwd)?
	check_removal_target(joined, canon_cwd)?
	return ok(joined)
}

fn remove_leaf(path &Bytes) Void! {
	return msstd_fs_path_op(1, path, empty_bytes(), 0, 0, false)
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
		remove_child(bytes_join(path, entry.name), depth)?
	}
	return remove_leaf(path)
}

fn remove_tree(path &Bytes) Void! {
	st := msstd_fs_stat_raw(path, false)

	if st.is_error() {
		kind := st.err().kind.clone() or ""
		if kind == "ENOENT" { return ok() }

		return error(st.err().clone())
	}

	if st.get().mode / 4096 == 4 { return remove_tree_at(path, 0) }

	return msstd_fs_path_op(1, path, empty_bytes(), 0, 0, false)
}

export fn fs_remove(path &Bytes, recursive Bool) Void! {
	res := fs_remove_inner(path, recursive)
	if res.is_ok() { return res }

	return error(wrap_fs_error(res.err(), lossy_utf8(path)))
}

fn fs_remove_inner(path &Bytes, recursive Bool) Void! {
	target := removal_target(path)?
	if recursive { return remove_tree(target) }

	return msstd_fs_path_op(1, target, empty_bytes(), 0, 0, false)
}

export fn fs_temporary_remove(path &String) Void! {
	return remove_tree(path.view_bytes())
}

export fn fs_rename(source, destination &String) Void! {
	res := msstd_fs_path_op(
		2, source.view_bytes(), destination.view_bytes(), 0, 0, false
	)
	if res.is_ok() { return res }

	return error(wrap_fs_error(res.err(), f"{source} -> {destination}"))
}

export fn fs_hard_link(source, destination &String) Void! {
	return msstd_fs_path_op(
		3, source.view_bytes(), destination.view_bytes(), 0, 0, false
	)
}

export fn fs_create_link(path, target &Bytes) Void! {
	res := msstd_fs_path_op(4, path, target, 0, 0, false)
	if res.is_ok() { return res }

	return error(wrap_fs_error(res.err(), lossy_utf8(path)))
}

export fn fs_chmod(path &Bytes, mode UInt, follow Bool) Void! {
	res := msstd_fs_path_op(5, path, empty_bytes(), mode.to_int() or -1, 0, follow)
	if res.is_ok() { return res }

	return error(wrap_fs_error(res.err(), lossy_utf8(path)))
}

export fn fs_access(path &String, mode UInt) Void! {
	res := msstd_fs_path_op(
		6, path.view_bytes(), empty_bytes(), mode.to_int() or -1, 0, false
	)
	if res.is_ok() { return res }

	return error(wrap_fs_error(res.err(), path))
}

export fn fs_chown(path &String, uid, gid Int, follow Bool) Void! {
	res := msstd_fs_path_op(7, path.view_bytes(), empty_bytes(), uid, gid, follow)
	if res.is_ok() { return res }

	return error(wrap_fs_error(res.err(), path))
}

export fn fs_truncate(path &String, size UInt) Void! {
	res := msstd_fs_path_op(
		8, path.view_bytes(), empty_bytes(), size.to_int() or OUT_OF_RANGE_OFFSET, 0,
		false
	)
	if res.is_ok() { return res }

	return error(wrap_fs_error(res.err(), path))
}

fn tmpdir_text(buf &CMemory[UInt8], sz CSize) String! {
	ms_path_from_os(buf.pointer(), sz)
	return ok(lossy_utf8(buf.to_bytes().slice(0, sz)?))
}

// Retries `uv_os_tmpdir` with the buffer size it asked for.
fn tmpdir_grown(need UInt) String! {
	var sz CSize = need
	buf := c_memory[UInt8](need)?
	rc := uv_os_tmpdir(buf.pointer(), pointer_to(sz))
	if rc != 0 { return ok("") }

	return tmpdir_text(buf, sz)
}

fn raw_tmpdir() String! {
	var sz CSize = 1024
	buf := c_memory[UInt8](1024)?
	rc := uv_os_tmpdir(buf.pointer(), pointer_to(sz))

	if rc < 0 and msstd_uv_is_err(rc, "ENOBUFS") {
		need := sz
		if need == 0 { return ok("") }

		return tmpdir_grown(need)
	}

	if rc != 0 { return ok("") }

	return tmpdir_text(buf, sz)
}

fn random_u32() Int {
	if buf := c_memory[UInt8](4) {
		if RAND_bytes(buf.pointer(), 4) == 1 {
			if v := buf.to_bytes().uint32_le(0) { return v.to_int() }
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
		made := msstd_fs_path_op(
			0, candidate.view_bytes(), empty_bytes(), 448, 0, false
		)
		if made.is_ok() { return ok(candidate) }

		kind := made.err().kind.clone() or ""
		if kind != "EEXIST" { return error(wrap_fs_error(made.err(), candidate)) }
	}

	return error(Error(f"already exists: {pattern}", kind: "EEXIST"))
}

export fn fs_file_chmod(file &NativeFile, mode UInt) Void! {
	void msstd_fs_file_op(file, 5, mode.to_int() or -1, 0)?
}

export fn fs_file_chown(file &NativeFile, uid, gid Int) Void! {
	void msstd_fs_file_op(file, 6, uid, gid)?
}

export fn fs_file_truncate(file &NativeFile, size UInt) Void! {
	void msstd_fs_file_op(file, 0, size.to_int() or OUT_OF_RANGE_OFFSET, 0)?
}

export fn fs_file_sync(file &NativeFile) Void! {
	void msstd_fs_file_op(file, 1, 0, 0)?
}

export fn fs_file_data_sync(file &NativeFile) Void! {
	void msstd_fs_file_op(file, 2, 0, 0)?
}

export fn fs_file_try_lock(file &NativeFile, exclusive Bool) Int! {
	return msstd_fs_file_op(file, 3, if exclusive { 1 } else { 0 }, 0)
}

export fn fs_file_unlock(file &NativeFile) Void! {
	void msstd_fs_file_op(file, 4, 0, 0)?
}

export fn fs_file_read_at(file &NativeFile, offset UInt, max_bytes UInt?) Bytes! {
	var want = FS_READ_CHUNK
	limit := max_bytes

	if limit != null {
		if limit == 0 { return error(invalid_input()) }

		if limit < want { want = limit }
	}

	return msstd_fs_file_pread(file, offset, want, true)
}

export fn fs_file_write_at(file &NativeFile, offset UInt, data &Bytes) Void! {
	return msstd_fs_file_pwrite(file, offset, data, true)
}

// Whether the sizes cannot describe a vectored read.
fn vectors_invalid(sizes &List[UInt]) Bool {
	var total UInt = 0

	for sz in sizes {
		if sz > LIMIT_UNBOUNDED - total { return true }

		total += sz
	}

	return false
}

fn read_each(file &NativeFile, sizes &List[UInt], offset UInt?) List[Bytes]! {
	var cur = offset
	var out = List[Bytes]()

	for sz in sizes {
		at := cur or 0
		part := msstd_fs_file_pread(file, at, sz, cur != null)?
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
		void msstd_fs_file_pread(file, 0, 0, false)?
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
		return msstd_fs_file_pwrite(file, at, empty_bytes(), offset != null)
	}

	var cur = offset

	for buf in buffers {
		at := cur or 0
		msstd_fs_file_pwrite(file, at, buf, cur != null)?
		if cur != null { cur = at + buf.length() }
	}
}

// The runtime's mode text: `x` after the first letter makes creation exclusive.
export fn fs_open_flags(mode OpenMode, exclusive Bool) String {
	base := match mode {
		Read => "r"
		ReadWrite => "r+"
		Write => "w"
		WriteRead => "w+"
		Append => "a"
		AppendRead => "a+"
	}

	if not exclusive or base.starts_with("r") { return base.clone() }
	if base.starts_with("w") { return base.replace_first("w", "wx") }

	return base.replace_first("a", "ax")
}
