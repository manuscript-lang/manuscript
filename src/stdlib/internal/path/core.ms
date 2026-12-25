/*
Lexical path algorithms over bytes, Rust `Path` style: no function touches the filesystem. Every function takes the dialect as a `windows` flag, so the filesystem passes the host's and `@std/os/path.ms` passes the one its `Path` carries.
*/
import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	ascii_letter, ascii_lower from "@std/internal/text/ascii.ms",
)

enum PrefixKind {
	Plain
	Disk
	Other
}

fn fs_is_sep_byte(b UInt8, windows, verbatim Bool) Bool {
	if verbatim { return b == b'\\' }
	return b == b'/' or (windows and b == b'\\')
}

fn element_end(path &Bytes, start UInt, verbatim Bool) UInt {
	var at = start
	n := path.length()
	while at < n and not (path[at] == b'\\' or (not verbatim and path[at] == b'/')) {
		at += 1
	}
	return at
}

type ParsedPrefix {
	kind PrefixKind
	length UInt
	verbatim, physical_root, implicit_root Bool
	body UInt
}

fn is_any_sep(b UInt8) Bool {
	return b == b'/' or b == b'\\'
}

fn after_element(end, n UInt) UInt {
	return if end < n { end + 1 } else { end }
}

fn prefix_span(
	kind PrefixKind, length UInt, verbatim, implicit_root Bool
) ParsedPrefix {
	return ParsedPrefix(
		kind: kind, length: length, verbatim: verbatim, physical_root: false,
		implicit_root: implicit_root, body: 0
	)
}

fn starts_verbatim(path &Bytes) Bool {
	return path.starts_with("\\\\?\\".view_bytes())
}

fn starts_device(path &Bytes) Bool {
	return path.length() >= 4 and is_any_sep(path[3]) and path[2] == b'.'
}

fn starts_disk(path &Bytes) Bool {
	return path.length() >= 2 and ascii_letter(path[0]) and path[1] == b':'
}

// Skips the server and share elements of a UNC path that starts at `start`.
fn unc_end(path &Bytes, start UInt, verbatim Bool) UInt {
	n := path.length()
	server_end := element_end(path, start, verbatim)
	return element_end(path, after_element(server_end, n), verbatim)
}

fn is_verbatim_unc(path &Bytes, at, first_end UInt) Bool {
	return path.view(at, first_end) == "UNC".view_bytes()
}

fn is_verbatim_disk(path &Bytes, at, first_end UInt) Bool {
	return (first_end - at == 2 and ascii_letter(path[at]) and path[at + 1] == b':')
}

fn verbatim_prefix(path &Bytes) ParsedPrefix {
	first_end := element_end(path, 4, true)

	if is_verbatim_unc(path, 4, first_end) {
		at := unc_end(path, after_element(first_end, path.length()), true)
		return prefix_span(PrefixKind.Other, at, true, true)
	}

	if is_verbatim_disk(path, 4, first_end) {
		return prefix_span(PrefixKind.Disk, first_end, true, false)
	}

	return prefix_span(PrefixKind.Other, first_end, true, true)
}

fn windows_prefix(path &Bytes) ParsedPrefix {
	if path.length() >= 2 and is_any_sep(path[0]) and is_any_sep(path[1]) {
		return two_separator_prefix(path)
	}
	if starts_disk(path) { return prefix_span(PrefixKind.Disk, 2, false, false) }

	return prefix_span(PrefixKind.Plain, 0, false, false)
}

// The prefix of a path that starts with two separators: a verbatim, device or UNC
// prefix; a third leading separator makes a rooted path with no prefix.
fn two_separator_prefix(path &Bytes) ParsedPrefix {
	if starts_verbatim(path) { return verbatim_prefix(path) }
	if starts_device(path) {
		return prefix_span(PrefixKind.Other, element_end(path, 4, false), false, true)
	}
	if path.length() >= 3 and is_any_sep(path[2]) {
		return prefix_span(PrefixKind.Plain, 0, false, false)
	}

	return prefix_span(PrefixKind.Other, unc_end(path, 2, false), false, true)
}

export fn parse_prefix(path &Bytes, windows Bool) ParsedPrefix {
	span := if windows {
		windows_prefix(path)
	} else {
		prefix_span(PrefixKind.Plain, 0, false, false)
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

fn prefix_is_absolute(p &ParsedPrefix, windows Bool) Bool {
	if not windows { return p.physical_root }
	return p.kind != PrefixKind.Plain and (p.physical_root or p.implicit_root)
}

export fn bytes_is_absolute(windows Bool, path &Bytes) Bool {
	return prefix_is_absolute(parse_prefix(path, windows), windows)
}

type PathRange { start, end UInt }

fn collect_raw_elements(
	path &Bytes, start UInt, windows, verbatim Bool
) List[PathRange] {
	var elems = List[PathRange]()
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
		if seg_len == 0 or (seg_len == 1 and path[seg_start] == b'.') { continue }

		elems.append(PathRange(seg_start, i))
	}

	return elems
}

fn kept_count(total, drop UInt) UInt {
	if drop == 0 { return total }
	return if total > drop { total - drop } else { 0 }
}

fn is_parent_element(elem &Bytes) Bool {
	return elem.length() == 2 and elem[0] == b'.' and elem[1] == b'.'
}

// Resolves `..` against the preceding elements, keeping leading ones unless the
// path is rooted.
fn fold_elements(
	path &Bytes, elems &List[PathRange], keep UInt, rooted Bool
) List[PathRange] {
	var kept = List[PathRange]()
	var depth UInt = 0
	var idx UInt = 0

	while idx < keep {
		elem := elems[idx]
		idx += 1

		is_parent := is_parent_element(path.view(elem.start, elem.end))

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

fn append_kept(
	var out &BytesBuilder, path &Bytes, kept &List[PathRange], p &ParsedPrefix,
	sep UInt8
) Void {
	for elem in kept {
		cur_len := out.length()
		bare_disk := p.kind == PrefixKind.Disk and cur_len == p.length
		if cur_len > 0 and out.get(cur_len - 1) != sep and not bare_disk {
			out.append(sep)
		}
		out.append_bytes(path.view(elem.start, elem.end))
	}
}

export fn clean_elements(windows Bool, path &Bytes, drop UInt) Bytes {
	p := parse_prefix(path, windows)
	sep UInt8 := if p.verbatim { 92 } else { 47 }
	elems := collect_raw_elements(path, p.body, windows, p.verbatim)
	keep := kept_count(elems.length(), drop)
	kept := fold_elements(path, elems, keep, p.physical_root or p.implicit_root)
	var out = BytesBuilder()
	out.append_bytes(bytes_to_slashes(not p.verbatim, path.view(0, p.length)))
	if p.physical_root { out.append(sep) }
	append_kept(out, path, kept, p, sep)
	if out.length() == 0 { out.append(b'.') }
	return out.build()
}

export fn bytes_clean(windows Bool, path &Bytes) Bytes {
	return clean_elements(windows, path, 0)
}

export fn bytes_dirname(windows Bool, path &Bytes) Bytes {
	return clean_elements(windows, path, 1)
}

export fn bytes_basename(windows Bool, path &Bytes) Bytes {
	p := parse_prefix(path, windows)
	elems := collect_raw_elements(path, p.body, windows, p.verbatim)

	if not elems.is_empty() {
		last := elems[elems.length() - 1]
		return path.view(last.start, last.end).clone()
	}

	if p.physical_root {
		return Bytes([if p.verbatim { 92 } else { 47 }])
	}
	if p.length > 0 { return path.view(0, p.length).clone() }

	return Bytes([46])
}

export fn bytes_to_slashes(windows Bool, path &Bytes) Bytes {
	if not windows or path.index_of_byte(92) == null {
		return path.clone()
	}

	var out = BytesBuilder()
	n := path.length()
	out.reserve(n)

	var i UInt = 0

	while i < n {
		b := path[i]
		out.append(if b == b'\\' { 47 } else { b })
		i += 1
	}

	return out.build()
}

fn is_same_disk(first, second &Bytes, head, tail &ParsedPrefix) Bool {
	return (
		head.kind == PrefixKind.Disk and tail.kind == PrefixKind.Disk
		and head.length == 2 and tail.length == 2
		and ascii_lower(first[0]) == ascii_lower(second[0])
	)
}

// Whether `second` stands on its own instead of extending `first`.
fn replaces_head(tail &ParsedPrefix, same_disk, windows Bool) Bool {
	if prefix_is_absolute(tail, windows) { return true }
	return tail.kind != PrefixKind.Plain and not tail.physical_root and not same_disk
}

fn append_first_with_separator(
	var joined &BytesBuilder, first &Bytes, head &ParsedPrefix, windows Bool
) Void {
	last := first[first.length() - 1]
	bare_disk := (
		windows and head.kind == PrefixKind.Disk and first.length() == head.length
	)
	joined.append_bytes(first)
	if not bare_disk and not fs_is_sep_byte(last, windows, head.verbatim) {
		joined.append(if head.verbatim { 92 } else { 47 })
	}
}

export fn bytes_join(windows Bool, first, second &Bytes) Bytes {
	if first.is_empty() {
		if second.is_empty() { return Bytes([]) }
		return bytes_clean(windows, second)
	}

	if second.is_empty() { return bytes_clean(windows, first) }

	tail := parse_prefix(second, windows)
	head := parse_prefix(first, windows)
	same_disk := windows and is_same_disk(first, second, head, tail)
	if replaces_head(tail, same_disk, windows) { return bytes_clean(windows, second) }

	var joined = BytesBuilder()

	if tail.physical_root and tail.kind == PrefixKind.Plain and windows {
		joined.append_bytes(first.view(0, head.length))
		joined.append_bytes(second)
	} else {
		append_first_with_separator(joined, first, head, windows)
		joined.append_bytes(second.view(tail.length, second.length()))
	}

	return bytes_clean(windows, joined.build())
}

fn windows_within_path(prefix, whole &Bytes) Bool {
	if prefix.is_empty() { return true }

	p_pre := parse_prefix(prefix, true)
	w_pre := parse_prefix(whole, true)
	if p_pre.kind != w_pre.kind or p_pre.physical_root != w_pre.physical_root {
		return false
	}

	p_elems := split_fs_byte_elements(true, prefix)
	w_elems := split_fs_byte_elements(true, whole)
	if p_elems.length() > w_elems.length() { return false }

	for i in 0..p_elems.length() {
		if not same_element(true, p_elems[i], w_elems[i]) { return false }
	}
	return true
}

export fn bytes_within_path(windows Bool, source, target &Bytes) Bool {
	prefix := bytes_clean(windows, source)
	whole := bytes_clean(windows, target)
	if windows { return windows_within_path(prefix, whole) }
	if not whole.starts_with(prefix) { return false }

	p_len := prefix.length()
	w_len := whole.length()
	if p_len == 0 { return true }

	rooted := fs_is_sep_byte(prefix[p_len - 1], false, false)
	if rooted or w_len == p_len { return true }

	return fs_is_sep_byte(whole[p_len], false, false)
}

fn split_fs_byte_elements(windows Bool, raw &Bytes) List[Bytes] {
	var elems = List[Bytes]()
	var start UInt = 0

	if not raw.is_empty() and fs_is_sep_byte(raw[0], windows, false) {
		elems.append(Bytes([47]))
		start = 1
	}

	for part in collect_raw_elements(raw, start, windows, false) {
		elems.append(raw.view(part.start, part.end).clone())
	}
	return elems
}

// Whether two path elements name the same entry: Windows folds case with the per-scalar
// lowercase mapping, so a capital sigma folds to the same letter in every position.
export fn same_element(windows Bool, first, second &Bytes) Bool {
	if first == second { return true }
	if not windows { return false }

	left := first.decode_utf8() or ""
	right := second.decode_utf8() or ""
	return lowercase_path(left) == lowercase_path(right)
}

fn lowercase_path(text &String) String {
	if text.contains("Σ") { return text.replace("Σ", "σ").lower() }
	return text.lower()
}

export fn bytes_relative(windows Bool, root, path &Bytes) Bytes {
	from := split_fs_byte_elements(windows, bytes_clean(windows, root))
	to := split_fs_byte_elements(windows, bytes_clean(windows, path))
	var common UInt = 0

	while common < from.length() and common < to.length() {
		if not same_element(windows, from[common], to[common]) { break }

		common += 1
	}

	var out = BytesBuilder()
	var first = true
	var i = common

	while i < from.length() {
		if not first { out.append(b'/') }
		out.append(b'.')
		out.append(b'.')
		first = false
		i += 1
	}

	var j = common

	while j < to.length() {
		if not first { out.append(b'/') }
		out.append_bytes(to[j])
		first = false
		j += 1
	}

	if out.length() == 0 { return Bytes([46]) }

	return out.build()
}
