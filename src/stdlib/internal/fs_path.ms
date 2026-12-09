// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	decode_first from "@std/data/utf8.ms",
	FileInfo from "@std/os/fs.ms",

	msstd_process_working_directory from "@std/internal/env.ms",
	path_host_windows from "@std/internal/path_host.ms",
)

export FS_MAX_DEPTH UInt := 1024
export LIMIT_UNBOUNDED UInt := 18446744073709551615
PREFIX_NONE := 0
PREFIX_DISK := 1
PREFIX_OTHER := 2
FS_ERROR_KINDS := [
	"EINVAL", "ERANGE", "EOVERFLOW", "EBADMSG", "ENOENT", "EEXIST", "ENOTEMPTY",
	"EACCES", "ENOTSUP", "EBADF", "EAGAIN", "ETIMEDOUT", "ENOTTY", "EBUSY",
	"ENAMETOOLONG", "ELOOP", "ENOSPC", "EROFS", "EXDEV", "EMFILE", "EAUTH"
]
FS_ERROR_WORDS := [
	"invalid input", "value out of range", "limit exceeded", "invalid data",
	"file or directory not found", "already exists", "directory not empty",
	"permission denied", "operation not supported", "resource is closed",
	"service unavailable", "operation timed out", "not a terminal", "resource is busy",
	"file name too long", "too many symbolic links", "no space left on device",
	"read-only file system", "cross-device link", "too many open files",
	"authentication failed"
]

export fn invalid_fs() Error {
	return Error("invalid input", kind: "EINVAL")
}

export fn overflow_fs() Error {
	return Error("limit exceeded", kind: "EOVERFLOW")
}

export fn exists_fs() Error {
	return Error("already exists", kind: "EEXIST")
}

fn fs_words(kind String) String? {
	for i in 0..FS_ERROR_KINDS.length() {
		if FS_ERROR_KINDS[i] == kind { return FS_ERROR_WORDS[i].clone() }
	}
	return null
}

export fn wrap_fs_error(cause Error, detail String) Error {
	kind := cause.kind.clone() or ""
	if kind == "EIO" or kind.is_empty() or detail.is_empty() { return cause.clone() }

	words := fs_words(kind)
	if words == null { return cause.clone() }

	return Error(f"{words}: {detail}", kind: kind)
}

export fn lossy_utf8(raw Bytes) String {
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

	return out.drain_string() or ""
}

export fn valid_fs_bytes(raw Bytes) Bool {
	return not raw.is_empty() and raw.index_of_byte(0) == null
}

export fn has_nul_text(text String) Bool {
	return text.view_bytes().index_of_byte(0) != null
}

fn ascii_lower_byte(b UInt8) UInt8 {
	if b >= 65 and b <= 90 { return b + 32 }
	return b
}

fn is_ascii_letter(b UInt8) Bool {
	return (b >= 97 and b <= 122) or (b >= 65 and b <= 90)
}

fn fs_is_sep_byte(b UInt8, windows, verbatim Bool) Bool {
	if verbatim { return b == 92 }
	return b == 47 or (windows and b == 92)
}

fn element_end(path Bytes, start UInt, verbatim Bool) UInt {
	var at = start
	n := path.length()
	while at < n and not (path[at] == 92 or (not verbatim and path[at] == 47)) {
		at += 1
	}
	return at
}

type ParsedPrefix {
	kind Int
	length UInt
	verbatim, physical_root, implicit_root Bool
	body UInt
}

fn is_any_sep(b UInt8) Bool {
	return b == 47 or b == 92
}

fn after_element(end, n UInt) UInt {
	return if end < n { end + 1 } else { end }
}

fn prefix_span(kind Int, length UInt, verbatim, implicit_root Bool) ParsedPrefix {
	return ParsedPrefix(
		kind: kind, length: length, verbatim: verbatim, physical_root: false,
		implicit_root: implicit_root, body: 0
	)
}

fn starts_verbatim(path Bytes) Bool {
	return (
		path.length() >= 4 and path[0] == 92 and path[1] == 92 and path[2] == 63
		and path[3] == 92
	)
}

fn starts_device(path Bytes) Bool {
	return path.length() >= 4 and is_any_sep(path[3]) and path[2] == 46
}

fn starts_disk(path Bytes) Bool {
	return path.length() >= 2 and is_ascii_letter(path[0]) and path[1] == 58
}

// Skips the server and share elements of a UNC path that starts at `start`.
fn unc_end(path Bytes, start UInt, verbatim Bool) UInt {
	n := path.length()
	server_end := element_end(path, start, verbatim)
	return element_end(path, after_element(server_end, n), verbatim)
}

fn is_verbatim_unc(path Bytes, at, first_end UInt) Bool {
	return (
		first_end - at == 3 and path[at] == 85 and path[at + 1] == 78
		and path[at + 2] == 67
	)
}

fn is_verbatim_disk(path Bytes, at, first_end UInt) Bool {
	return first_end - at == 2 and is_ascii_letter(path[at]) and path[at + 1] == 58
}

fn verbatim_prefix(path Bytes) ParsedPrefix {
	first_end := element_end(path, 4, true)

	if is_verbatim_unc(path, 4, first_end) {
		at := unc_end(path, after_element(first_end, path.length()), true)
		return prefix_span(PREFIX_OTHER, at, true, true)
	}

	if is_verbatim_disk(path, 4, first_end) {
		return prefix_span(PREFIX_DISK, first_end, true, false)
	}

	return prefix_span(PREFIX_OTHER, first_end, true, true)
}

fn windows_prefix(path Bytes) ParsedPrefix {
	two_seps := (path.length() >= 2 and is_any_sep(path[0]) and is_any_sep(path[1]))
	if two_seps and starts_verbatim(path) { return verbatim_prefix(path) }
	if two_seps and starts_device(path) {
		return prefix_span(PREFIX_OTHER, element_end(path, 4, false), false, true)
	}
	if two_seps {
		return prefix_span(PREFIX_OTHER, unc_end(path, 2, false), false, true)
	}
	if starts_disk(path) { return prefix_span(PREFIX_DISK, 2, false, false) }

	return prefix_span(PREFIX_NONE, 0, false, false)
}

export fn parse_prefix(path Bytes, windows Bool) ParsedPrefix {
	span := if windows {
		windows_prefix(path)
	} else {
		prefix_span(PREFIX_NONE, 0, false, false)
	}
	at := span.length
	physical_root := (
		at < path.length() and fs_is_sep_byte(path[at], windows, span.verbatim)
	)
	return ParsedPrefix(
		kind: span.kind, length: at, verbatim: span.verbatim,
		physical_root: physical_root, implicit_root: span.implicit_root,
		body: if physical_root { at + 1 } else { at }
	)
}

fn prefix_is_absolute(p ParsedPrefix, windows Bool) Bool {
	if not windows { return p.physical_root }
	return p.kind != PREFIX_NONE and (p.physical_root or p.implicit_root)
}

export fn bytes_is_absolute(path Bytes) Bool {
	windows := path_host_windows()
	return prefix_is_absolute(parse_prefix(path, windows), windows)
}

fn collect_raw_elements(path Bytes, start UInt, windows, verbatim Bool) List[Bytes] {
	var elems = List[Bytes]()
	var i = start
	n := path.length()

	while i < n {
		while i < n and fs_is_sep_byte(path[i], windows, verbatim) {
			i += 1
		}

		seg_start := i
		while i < n and not fs_is_sep_byte(path[i], windows, verbatim) {
			i += 1
		}

		seg_len := i - seg_start
		if seg_len == 0 or (seg_len == 1 and path[seg_start] == 46) { continue }

		elems.append(path.view(seg_start, i).clone())
	}

	return elems
}

fn kept_count(total, drop UInt) UInt {
	if drop == 0 { return total }
	return if total > drop { total - drop } else { 0 }
}

fn is_parent_element(elem Bytes) Bool {
	return elem.length() == 2 and elem[0] == 46 and elem[1] == 46
}

// Resolves `..` against the preceding elements, keeping leading ones unless the
// path is rooted.
fn fold_elements(elems List[Bytes], keep UInt, rooted Bool) List[Bytes] {
	var kept = List[Bytes]()
	var depth UInt = 0
	var idx UInt = 0

	while idx < keep {
		elem := elems[idx]
		idx += 1

		is_parent := is_parent_element(elem)

		if is_parent and depth > 0 {
			void kept.pop()
			depth -= 1
			continue
		}

		if is_parent and rooted { continue }

		kept.append(elem.clone())
		if not is_parent { depth += 1 }
	}

	return kept
}

fn append_prefix_bytes(var out BytesBuilder, path Bytes, p ParsedPrefix) Void {
	var pi UInt = 0

	while pi < p.length {
		b := path[pi]
		out.append(if b == 92 and not p.verbatim { 47 } else { b })
		pi += 1
	}
}

fn append_kept(var out BytesBuilder, kept List[Bytes], p ParsedPrefix, sep UInt8) Void {
	for elem in kept {
		cur_len := out.length()
		bare_disk := p.kind == PREFIX_DISK and cur_len == p.length
		if cur_len > 0 and out.get(cur_len - 1) != sep and not bare_disk {
			out.append(sep)
		}
		out.append_bytes(elem)
	}
}

export fn clean_elements(path Bytes, drop UInt) Bytes {
	windows := path_host_windows()
	p := parse_prefix(path, windows)
	sep UInt8 := if p.verbatim { 92 } else { 47 }
	elems := collect_raw_elements(path, p.body, windows, p.verbatim)
	keep := kept_count(elems.length(), drop)
	kept := fold_elements(elems, keep, p.physical_root or p.implicit_root)
	var out = BytesBuilder()
	append_prefix_bytes(out, path, p)
	if p.physical_root { out.append(sep) }
	append_kept(out, kept, p, sep)
	if out.length() == 0 { out.append(46) }
	return out.build()
}

export fn bytes_clean(path Bytes) Bytes {
	return clean_elements(path, 0)
}

export fn bytes_dirname(path Bytes) Bytes {
	return clean_elements(path, 1)
}

export fn bytes_basename(path Bytes) Bytes {
	windows := path_host_windows()
	p := parse_prefix(path, windows)
	elems := collect_raw_elements(path, p.body, windows, p.verbatim)
	if not elems.is_empty() { return elems[elems.length() - 1].clone() }
	if p.physical_root {
		return Bytes([if p.verbatim { 92 } else { 47 }])
	}
	if p.length > 0 { return path.view(0, p.length).clone() }

	return Bytes([46])
}

export fn bytes_to_slashes(path Bytes) Bytes {
	if not path_host_windows() or path.index_of_byte(92) == null {
		return path.clone()
	}

	var out = BytesBuilder()
	n := path.length()
	out.reserve(n)

	var i UInt = 0

	while i < n {
		b := path[i]
		out.append(if b == 92 { 47 } else { b })
		i += 1
	}

	return out.build()
}

fn is_same_disk(first, second Bytes, head, tail ParsedPrefix) Bool {
	return (
		head.kind == PREFIX_DISK and tail.kind == PREFIX_DISK and head.length == 2
		and tail.length == 2
		and ascii_lower_byte(first[0]) == ascii_lower_byte(second[0])
	)
}

// Whether `second` stands on its own instead of extending `first`.
fn replaces_head(tail ParsedPrefix, same_disk, windows Bool) Bool {
	if prefix_is_absolute(tail, windows) { return true }
	return tail.kind != PREFIX_NONE and not tail.physical_root and not same_disk
}

fn append_first_with_separator(
	var joined BytesBuilder, first Bytes, head ParsedPrefix, windows Bool
) Void {
	last := first[first.length() - 1]
	bare_disk := windows and head.kind == PREFIX_DISK and first.length() == head.length
	joined.append_bytes(first)
	if not bare_disk and not fs_is_sep_byte(last, windows, head.verbatim) {
		joined.append(if head.verbatim { 92 } else { 47 })
	}
}

export fn bytes_join(first, second Bytes) Bytes {
	if first.is_empty() {
		if second.is_empty() { return Bytes([]) }
		return bytes_clean(second)
	}

	if second.is_empty() { return bytes_clean(first) }

	windows := path_host_windows()
	tail := parse_prefix(second, windows)
	head := parse_prefix(first, windows)
	same_disk := windows and is_same_disk(first, second, head, tail)
	if replaces_head(tail, same_disk, windows) { return bytes_clean(second) }

	var joined = BytesBuilder()

	if tail.physical_root and tail.kind == PREFIX_NONE and windows {
		joined.append_bytes(first.view(0, head.length))
		joined.append_bytes(second)
	} else {
		append_first_with_separator(joined, first, head, windows)
		joined.append_bytes(second.view(tail.length, second.length()))
	}

	return bytes_clean(joined.build())
}

export fn fs_absolute_bytes(path Bytes) Bytes {
	if bytes_is_absolute(path) { return bytes_clean(path) }

	cwd := msstd_process_working_directory()
	if cwd_path := cwd {
		return bytes_join(bytes_to_slashes(cwd_path.view_bytes().clone()), path)
	}

	return path.clone()
}

export fn bytes_within_path(source, target Bytes) Bool {
	prefix := bytes_clean(source)
	whole := bytes_clean(target)
	if not whole.starts_with(prefix) { return false }

	p_len := prefix.length()
	w_len := whole.length()
	if p_len == 0 { return true }

	windows := path_host_windows()
	rooted := fs_is_sep_byte(prefix[p_len - 1], windows, false)
	if rooted or w_len == p_len { return true }

	return fs_is_sep_byte(whole[p_len], windows, false)
}

fn scan_run(raw Bytes, from UInt, windows, separators Bool) UInt {
	var at = from
	len := raw.length()
	while at < len and fs_is_sep_byte(raw[at], windows, false) == separators {
		at += 1
	}
	return at
}

fn is_dot_element(part Bytes) Bool {
	return part.length() == 1 and part[0] == 46
}

fn split_fs_byte_elements(raw Bytes) List[Bytes] {
	windows := path_host_windows()
	len := raw.length()
	var elems = List[Bytes]()
	var i UInt = 0

	if len > 0 and fs_is_sep_byte(raw[0], windows, false) {
		elems.append(Bytes([47]))
		i = 1
	}

	while i < len {
		i = scan_run(raw, i, windows, true)

		start := i
		i = scan_run(raw, i, windows, false)
		if i > start and not is_dot_element(raw.view(start, i)) {
			elems.append(raw.view(start, i).clone())
		}
	}

	return elems
}

export fn fs_relative_bytes(root, path Bytes) Bytes {
	from := split_fs_byte_elements(bytes_clean(root))
	to := split_fs_byte_elements(bytes_clean(path))
	var common UInt = 0

	while common < from.length() and common < to.length() {
		if from[common] != to[common] { break }

		common += 1
	}

	var out = BytesBuilder()
	var first = true
	var i = common

	while i < from.length() {
		if not first { out.append(47) }
		out.append(46)
		out.append(46)
		first = false
		i += 1
	}

	var j = common

	while j < to.length() {
		if not first { out.append(47) }
		out.append_bytes(to[j])
		first = false
		j += 1
	}

	if out.length() == 0 { return Bytes([46]) }

	return out.build()
}

export fn compare_bytes(a, b Bytes) Int {
	la := a.length()
	lb := b.length()
	n := la.min(lb)
	var i UInt = 0

	while i < n {
		if a[i] != b[i] { return a[i].to_int() - b[i].to_int() }

		i += 1
	}

	if la < lb { return -1 }
	if la > lb { return 1 }

	return 0
}

export fn same_file(a, b FileInfo) Bool {
	return a.device == b.device and a.inode == b.inode
}
