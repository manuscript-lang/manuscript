// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	bytes_ptr from "@std/c.ms",
	decode_first from "@std/data/utf8.ms",
	FileInfo from "@std/os/fs.ms",

	kind_words from "@std/internal/abi/status.ms",
	memcmp from "@std/internal/c/memory.ms",
	bytes_clean, bytes_is_absolute, bytes_join,
	bytes_to_slashes from "@std/internal/path/core.ms",
	path_host_windows from "@std/internal/path/host.ms",
	msstd_process_working_directory from "@std/internal/process/process.ms",
)

export FS_MAX_DEPTH UInt := 1024

export fn wrap_fs_error(cause &Error, detail &String) Error {
	kind := cause.kind.clone() or ""
	if kind == "EIO" or kind.is_empty() or detail.is_empty() { return cause.clone() }

	words := kind_words(kind)
	if words == null { return cause.clone() }

	return Error(f"{words}: {detail}", kind: kind)
}

export fn lossy_utf8(raw &Bytes) String {
	valid := raw.decode_utf8()
	if valid != null { return valid }

	var out = BytesBuilder()
	var at UInt = 0
	n := raw.length()

	while at < n {
		scalar := decode_first(raw, at).scalar()

		if scalar != null {
			out.append_bytes(raw.view(at, at + scalar.width))
			at += scalar.width
		} else {
			out.append(239)
			out.append(191)
			out.append(189)
			at += 1
		}
	}

	return out.drain().decode_utf8() or ""
}

export fn valid_fs_bytes(raw &Bytes) Bool {
	return not raw.is_empty() and raw.index_of_byte(b'\0') == null
}

export fn fs_absolute_bytes(path Bytes) Bytes {
	windows := path_host_windows()
	if bytes_is_absolute(windows, path) { return bytes_clean(windows, path) }

	cwd := msstd_process_working_directory()
	if cwd_path := cwd {
		return bytes_join(
			windows, bytes_to_slashes(windows, cwd_path.view_bytes().clone()), path
		)
	}

	return path
}

export fn compare_bytes(a, b &Bytes) Int {
	la := a.length()
	lb := b.length()
	n := la.min(lb)

	if n > 0 {
		cmp := memcmp(bytes_ptr(a), bytes_ptr(b), n).to_int()
		if cmp != 0 { return cmp }
	}

	return if la < lb { -1 } else if la > lb { 1 } else { 0 }
}

export fn same_file(a, b &FileInfo) Bool {
	return a.device == b.device and a.inode == b.inode
}
