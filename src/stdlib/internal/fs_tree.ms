import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	decode_first from "@std/data/utf8.ms",
	CloneMode,
	CopyOptions,
	DirectoryEntry,
	FileInfo,
	GlobOptions,
	PathEntry from "@std/os/fs.ms",

	msstd_process_working_directory from "@std/internal/env.ms",
	msstd_fs_canonicalize,
	msstd_fs_chmod,
	msstd_fs_create_directory,
	msstd_fs_create_link,
	msstd_fs_file_chmod,
	msstd_fs_file_clone_into,
	msstd_fs_file_stat,
	msstd_fs_open,
	msstd_fs_read_link,
	msstd_fs_remove,
	msstd_fs_scandir,
	msstd_fs_set_times,
	msstd_fs_stat,
	msstd_io_close,
	msstd_io_read,
	msstd_io_write_bytes from "@std/internal/fs.ms",
	CompiledGlob, compile_glob_raw, match_glob_raw from "@std/internal/path_glob.ms",
	path_host_windows from "@std/internal/path_host.ms",
)

FS_MAX_DEPTH := 1024
COPY_CHUNK_BYTES := 65536
LIMIT_UNBOUNDED := 9223372036854775807
PREFIX_NONE := 0
PREFIX_DISK := 1
PREFIX_OTHER := 2

fn invalid_fs() Error {
	return Error("invalid input", kind: "EINVAL")
}

fn overflow_fs() Error {
	return Error("limit exceeded", kind: "EOVERFLOW")
}

fn exists_fs() Error {
	return Error("already exists", kind: "EEXIST")
}

fn fs_words(kind String) String {
	if kind == "EINVAL" { return "invalid input" }
	if kind == "ERANGE" { return "value out of range" }
	if kind == "EOVERFLOW" { return "limit exceeded" }
	if kind == "EBADMSG" { return "invalid data" }
	if kind == "ENOENT" { return "file or directory not found" }
	if kind == "EEXIST" { return "already exists" }
	if kind == "ENOTEMPTY" { return "directory not empty" }
	if kind == "EACCES" { return "permission denied" }
	if kind == "ENOTSUP" { return "operation not supported" }
	if kind == "EBADF" { return "resource is closed" }
	if kind == "EAGAIN" { return "service unavailable" }
	if kind == "ETIMEDOUT" { return "operation timed out" }
	if kind == "ENOTTY" { return "not a terminal" }
	if kind == "EBUSY" { return "resource is busy" }
	if kind == "ENAMETOOLONG" { return "file name too long" }
	if kind == "ELOOP" { return "too many symbolic links" }
	if kind == "ENOSPC" { return "no space left on device" }
	if kind == "EROFS" { return "read-only file system" }
	if kind == "EXDEV" { return "cross-device link" }
	if kind == "EMFILE" { return "too many open files" }
	if kind == "EAUTH" { return "authentication failed" }

	return "-"
}

fn wrap_fs_error(cause Error, detail String) Error {
	kind := cause.kind.clone() or ""
	if kind == "EIO" or kind.is_empty() or detail.is_empty() { return cause.clone() }

	words := fs_words(kind)
	if words == "-" { return cause.clone() }

	return Error(f"{words}: {detail}", kind: kind)
}

fn lossy_utf8(raw Bytes) String {
	valid := raw.decode_utf8()
	if valid != null { return valid }

	var out = BytesBuilder()
	var at UInt = 0
	n := raw.length()

	while at < n {
		dec := decode_first(raw, at)

		if scalar := dec {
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

fn valid_fs_bytes(raw Bytes) Bool {
	return not raw.is_empty() and raw.index_of_byte(0) == null
}

fn has_nul_text(text String) Bool {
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
	var at UInt = start
	n := path.length()
	while at < n and not (path[at] == 92 or (not verbatim and path[at] == 47)) {
		at += 1
	}
	return at
}

type ParsedPrefix {
	kind, length Int
	verbatim, physical_root, implicit_root Bool
	body UInt
}

fn parse_prefix(path Bytes, windows Bool) ParsedPrefix {
	n := path.length()
	var kind = PREFIX_NONE
	var length UInt = 0
	var verbatim = false
	var implicit_root = false

	if windows {
		two_seps := (
			n >= 2
			and (path[0] == 47 or path[0] == 92)
			and (path[1] == 47 or path[1] == 92)
		)

		if (
			two_seps
			and n >= 4
			and path[0] == 92
			and path[1] == 92
			and path[2] == 63
			and path[3] == 92
		) {
			verbatim = true
			kind = PREFIX_OTHER

			var at UInt = 4
			first_end UInt := element_end(path, at, true)
			is_unc := (
				first_end - at == 3
				and path[at] == 85
				and path[at + 1] == 78
				and path[at + 2] == 67
			)

			if is_unc {
				at = if first_end < n { first_end + 1 } else { first_end }

				server_end UInt := element_end(path, at, true)
				at = if server_end < n { server_end + 1 } else { server_end }
				at = element_end(path, at, true)
			} else if (
				first_end - at == 2
				and is_ascii_letter(path[at])
				and path[at + 1] == 58
			) {
				kind = PREFIX_DISK
				at = first_end
			} else {
				at = first_end
			}

			length = at
			implicit_root = kind != PREFIX_DISK
		} else if (
			two_seps
			and n >= 4
			and (path[3] == 47 or path[3] == 92)
			and path[2] == 46
		) {
			kind = PREFIX_OTHER
			length = element_end(path, 4, false)
			implicit_root = true
		} else if two_seps {
			var at UInt = 2
			server_end UInt := element_end(path, at, false)
			at = if server_end < n { server_end + 1 } else { server_end }
			at = element_end(path, at, false)
			kind = PREFIX_OTHER
			length = at
			implicit_root = true
		} else if n >= 2 and is_ascii_letter(path[0]) and path[1] == 58 {
			kind = PREFIX_DISK
			length = 2
		}
	}

	var at UInt = length
	var physical_root = false

	if at < n and fs_is_sep_byte(path[at], windows, verbatim) {
		physical_root = true
		at += 1
	}

	return ParsedPrefix(
		kind: kind,
		length: length,
		verbatim: verbatim,
		physical_root: physical_root,
		implicit_root: implicit_root,
		body: at,
	)
}

fn prefix_is_absolute(p ParsedPrefix, windows Bool) Bool {
	if not windows { return p.physical_root }
	return p.kind != PREFIX_NONE and (p.physical_root or p.implicit_root)
}

fn bytes_is_absolute(path Bytes) Bool {
	windows := path_host_windows()
	return prefix_is_absolute(parse_prefix(path, windows), windows)
}

fn collect_raw_elements(path Bytes, start UInt, windows, verbatim Bool) List[Bytes] {
	var elems = List[Bytes]()
	var i UInt = start
	n := path.length()

	while i < n {
		while i < n and fs_is_sep_byte(path[i], windows, verbatim) {
			i += 1
		}

		seg_start UInt := i
		while i < n and not fs_is_sep_byte(path[i], windows, verbatim) {
			i += 1
		}

		seg_len := i - seg_start
		if seg_len == 0 or (seg_len == 1 and path[seg_start] == 46) { continue }

		elems.append(path.view(seg_start, i).clone())
	}

	return elems
}

fn clean_elements(path Bytes, drop UInt) Bytes {
	windows := path_host_windows()
	p UInt := parse_prefix(path, windows)
	sep UInt8 := if p.verbatim { 92 } else { 47 }
	elems := collect_raw_elements(path, p.body, windows, p.verbatim)
	total := elems.length()
	keep := if drop > 0 {
		if total > drop { total - drop } else { 0 }
	} else {
		total
	}
	var kept = List[Bytes]()
	var depth = 0
	var idx UInt = 0
	rooted := p.physical_root or p.implicit_root

	while idx < keep {
		elem := elems[idx]
		is_parent := elem.length() == 2 and elem[0] == 46 and elem[1] == 46

		if is_parent and depth > 0 {
			_pop := kept.pop()
			depth -= 1
		} else if is_parent and rooted {
			idx += 1
			continue
		} else {
			kept.append(elem.clone())
			if not is_parent { depth += 1 }
		}

		idx += 1
	}

	var out = BytesBuilder()
	var pi = 0

	while pi < p.length {
		b := path[pi]
		out.append(if b == 92 and not p.verbatim { 47 } else { b })
		pi += 1
	}

	if p.physical_root { out.append(sep) }

	for elem in kept {
		cur_len := out.length()
		bare_disk := p.kind == PREFIX_DISK and cur_len == p.length
		if cur_len > 0 and out.get(cur_len - 1) != sep and not bare_disk {
			out.append(sep)
		}
		out.append_bytes(elem)
	}

	if out.length() == 0 { out.append(46) }
	return out.build()
}

fn bytes_clean(path Bytes) Bytes {
	return clean_elements(path, 0)
}

fn bytes_dirname(path Bytes) Bytes {
	return clean_elements(path, 1)
}

fn bytes_basename(path Bytes) Bytes {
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

fn bytes_to_slashes(path Bytes) Bytes {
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

fn bytes_join(first, second Bytes) Bytes {
	if first.is_empty() {
		if second.is_empty() { return Bytes([]) }
		return bytes_clean(second)
	}

	if second.is_empty() { return bytes_clean(first) }

	windows := path_host_windows()
	tail := parse_prefix(second, windows)
	head UInt := parse_prefix(first, windows)
	same_disk := (
		windows
		and head.kind == PREFIX_DISK
		and tail.kind == PREFIX_DISK
		and head.length == 2
		and tail.length == 2
		and ascii_lower_byte(first[0]) == ascii_lower_byte(second[0])
	)
	if (
		prefix_is_absolute(tail, windows)
		or (
			tail.kind != PREFIX_NONE
			and not tail.physical_root
			and not same_disk
		)
	) {
		return bytes_clean(second)
	}

	var joined = BytesBuilder()

	if tail.physical_root and tail.kind == PREFIX_NONE and windows {
		joined.append_bytes(first.view(0, head.length))
		joined.append_bytes(second)
	} else {
		last := first[first.length() - 1]
		bare_disk := (
			windows
			and head.kind == PREFIX_DISK
			and first.length() == head.length
		)
		joined.append_bytes(first)
		if not bare_disk and not fs_is_sep_byte(last, windows, head.verbatim) {
			joined.append(if head.verbatim { 92 } else { 47 })
		}
		joined.append_bytes(second.view(tail.length, second.length()))
	}

	return bytes_clean(joined.build())
}

fn fs_absolute_bytes(path Bytes) Bytes {
	if bytes_is_absolute(path) { return bytes_clean(path) }

	cwd := msstd_process_working_directory()
	if cwd_path := cwd {
		return bytes_join(bytes_to_slashes(cwd_path.view_bytes().clone()), path)
	}

	return path.clone()
}

fn bytes_within_path(source, target Bytes) Bool {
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
		while i < len and fs_is_sep_byte(raw[i], windows, false) {
			i += 1
		}

		start UInt := i
		while i < len and not fs_is_sep_byte(raw[i], windows, false) {
			i += 1
		}

		if i > start {
			part := raw.view(start, i)
			if not (part.length() == 1 and part[0] == 46) {
				elems.append(part.clone())
			}
		}
	}

	return elems
}

fn fs_relative_bytes(root, path Bytes) Bytes {
	from := split_fs_byte_elements(bytes_clean(root))
	to := split_fs_byte_elements(bytes_clean(path))
	var common UInt = 0

	while common < from.length() and common < to.length() {
		if from[common] != to[common] { break }

		common += 1
	}

	var out = BytesBuilder()
	var first = true
	var i UInt = common

	while i < from.length() {
		if not first { out.append(47) }
		out.append(46)
		out.append(46)
		first = false
		i += 1
	}

	var j UInt = common

	while j < to.length() {
		if not first { out.append(47) }
		out.append_bytes(to[j])
		first = false
		j += 1
	}

	if out.length() == 0 { return Bytes([46]) }

	return out.build()
}

fn compare_bytes(a, b Bytes) UInt {
	la := a.length()
	lb := b.length()
	n := if la < lb { la } else { lb }
	var i UInt = 0

	while i < n {
		if a[i] != b[i] { return a[i].to_int() - b[i].to_int() }

		i += 1
	}

	return la - lb
}

fn same_file(a, b FileInfo) Bool {
	return a.device == b.device and a.inode == b.inode
}

// ---- Glob ----

type GlobPatternSpec {
	glob CompiledGlob
	directories_only, absolute Bool
	beyond CompiledGlob? = null
}

fn without_dot_segments(pattern String) String {
	var parts = List[String]()

	for seg in pattern.split("/") {
		if seg.is_empty() or seg == "." { continue }

		parts.append(seg.clone())
	}

	leading := if pattern.starts_with(
		"/"
	) { "/" } else { "" }
	return f"{leading}{parts.join("/")}"
}

fn compile_pattern_one(pattern String) GlobPatternSpec! {
	if has_nul_text(pattern) or pattern.view_bytes().decode_utf8() == null {
		return error(invalid_fs())
	}

	cleaned := without_dot_segments(pattern)
	glob := compile_glob_raw(false, cleaned)?
	var beyond CompiledGlob? = null
	if cleaned.length() > 3 and cleaned.ends_with("/**") {
		beyond = compile_glob_raw(false, f"{cleaned}/*")?
	}
	return ok(
		GlobPatternSpec(
			glob: glob,
			directories_only: pattern.ends_with("/"),
			absolute: pattern.starts_with("/"),
			beyond: beyond,
		)
	)
}

fn compile_pattern_list(patterns List[String]) List[GlobPatternSpec]! {
	var specs = List[GlobPatternSpec]()
	for p in patterns {
		specs.append(compile_pattern_one(p)?)
	}
	return ok(specs)
}

fn pattern_hit(
	spec GlobPatternSpec,
	rel_val,
	abs_val String,
	names_directory Bool,
) Bool! {
	if spec.directories_only and not names_directory { return ok(false) }

	target := if spec.absolute { abs_val } else { rel_val }
	beyond := spec.beyond
	if beyond != null and not names_directory { return match_glob_raw(beyond, target) }

	return match_glob_raw(spec.glob, target)
}

fn any_hit(
	specs List[GlobPatternSpec],
	rel_val,
	abs_val String,
	names_directory,
	skip_relative Bool,
) Bool! {
	for spec in specs {
		if skip_relative and not spec.absolute { continue }
		if pattern_hit(spec, rel_val, abs_val, names_directory)? { return ok(true) }
	}

	return ok(false)
}

fn has_glob_character(part String) Bool {
	raw := part.view_bytes()
	var i UInt = 0

	while i < raw.length() {
		b := raw[i]
		if (
			b == 42
			or b == 63
			or b == 91
			or b == 93
			or b == 123
			or b == 125
			or b == 40
			or b == 41
			or b == 33
		) { return true }

		i += 1
	}

	return false
}

fn pattern_base(root Bytes, pattern String) Bytes {
	windows := path_host_windows()
	pat_bytes := pattern.view_bytes()
	var base = root.clone()
	var scan_from = 0

	if bytes_is_absolute(pat_bytes) {
		p := parse_prefix(pat_bytes, windows)
		base = clean_elements(pat_bytes.view(0, p.body).clone(), 0)
		scan_from = p.body
	}

	tail := pattern.view(scan_from, pattern.length())

	for part in tail.split("/") {
		if part.is_empty() or part == "." { continue }
		if has_glob_character(part) { break }

		if part == ".." {
			base = bytes_dirname(base)
		} else {
			base = bytes_join(base, part.view_bytes().clone())
		}
	}

	return base
}

fn collect_starts(root Bytes, patterns List[String]) List[Bytes] {
	var starts = [root.clone()]
	norm_root := bytes_clean(root)

	for pat in patterns {
		base := pattern_base(root, pat)
		st := msstd_fs_stat(base, false)

		if info := st {
			if info.is_directory() {
				starts.append(base)
				continue
			}
		}

		if bytes_clean(base) != norm_root {
			starts.append(bytes_dirname(base))
		}
	}

	return starts
}

fn select_starts(root Bytes, patterns List[String]) List[Bytes] {
	var all = collect_starts(root, patterns)

	all.sort(
		fn(a, b Bytes) Int {
			if a.length() != b.length() { return a.length() - b.length() } return compare_bytes(
				a,
				b,
			)
		}
	)

	var selected = List[Bytes]()

	for s in all {
		var inside = false

		for prev in selected {
			if bytes_within_path(prev, s) {
				inside = true
				break
			}
		}

		if not inside { selected.append(s) }
	}

	return selected
}

type GlobFound {
	entry PathEntry
	order Int
}

fn is_target_directory(path Bytes) Bool {
	st := msstd_fs_stat(path, true)
	if info := st { return info.is_directory() }

	return false
}

type GlobWalk {
	follow_links Bool
	remaining, max_results Int
	patterns List[GlobPatternSpec]
	excluded List[GlobPatternSpec]
	root Bytes
	ancestors List[Bytes]
	found List[GlobFound]
}

fn var GlobWalk.walk_children(
	path Bytes,
	depth Int,
	exclude (fn(PathEntry) Bool)?,
) Void! {
	children := msstd_fs_scandir(path)?

	for child in children {
		child_path := bytes_join(path, child)
		self.visit_path(child_path, depth + 1, exclude)?
	}
}

fn var GlobWalk.enter_directory(
	path Bytes,
	depth Int,
	exclude (fn(PathEntry) Bool)?,
) Void! {
	canon := msstd_fs_canonicalize(path)?
	if self.ancestors.contains(canon) { return ok() }

	self.ancestors.append(canon)

	res := self.walk_children(path, depth, exclude)
	_popped := self.ancestors.pop()
	return res
}

fn var GlobWalk.visit_path(path Bytes, depth Int, exclude (fn(PathEntry) Bool)?) Void! {
	if self.remaining <= 0 or depth > FS_MAX_DEPTH {
		return error(overflow_fs())
	}

	self.remaining -= 1

	info := msstd_fs_stat(path, false)?
	dir_flag := info.is_directory()
	sym_flag := info.is_symlink()
	rel := lossy_utf8(fs_relative_bytes(self.root, path))
	abs := lossy_utf8(bytes_to_slashes(path))
	names_dir := dir_flag or (sym_flag and is_target_directory(path))
	is_excluded := any_hit(self.excluded, rel, abs, names_dir, false)?
	is_selected := if not is_excluded {
		any_hit(self.patterns, rel, abs, names_dir, rel == ".")?
	} else {
		false
	}
	entry := PathEntry(
		path: rel,
		entry: DirectoryEntry(
			name: lossy_utf8(bytes_basename(path)),
			directory: dir_flag,
			symlink: sym_flag,
		),
	)
	if not is_excluded and exclude != null {
		is_excluded = exclude(entry.clone())
	}

	if not is_excluded and is_selected {
		if self.found.length() >= self.max_results { return error(overflow_fs()) }

		order := self.found.length()
		self.found.append(GlobFound(entry: entry, order: order))
	}

	if is_excluded { return ok() }

	var should_enter = dir_flag

	if sym_flag and self.follow_links {
		target := msstd_fs_stat(path, true)

		if t_info := target {
			should_enter = t_info.is_directory()
		} else {
			cause := target.err()
			if cause.kind == "ENOENT" or cause.kind == "ELOOP" { return ok() }

			return error(cause.clone())
		}
	}

	if not should_enter { return ok() }

	return self.enter_directory(path, depth, exclude)
}

fn run_glob_walk(
	path String,
	options GlobOptions,
	exclude (fn(PathEntry) Bool)?,
) List[PathEntry]! {
	max_entries := options.max_entries or LIMIT_UNBOUNDED
	max_results := options.max_results or LIMIT_UNBOUNDED
	if max_entries < 0 or max_results < 0 { return error(invalid_fs()) }

	patterns := compile_pattern_list(options.patterns)?
	excluded := compile_pattern_list(options.exclude)?
	if path.is_empty() { return error(invalid_fs()) }

	root := fs_absolute_bytes(path.view_bytes().clone())
	var walk = GlobWalk(
		follow_links: options.follow_links,
		remaining: max_entries,
		max_results: max_results,
		patterns: patterns,
		excluded: excluded,
		root: root.clone(),
		ancestors: [],
		found: [],
	)
	starts := select_starts(root, options.patterns)

	for start in starts {
		res := walk.visit_path(start, 0, exclude)

		if res.is_error() {
			cause := res.err()
			if cause.kind == "ENOENT" { continue }

			return error(cause.clone())
		}
	}

	walk.found.sort(
		fn(a, b GlobFound) Int {
			c := a.entry.path.compare(b.entry.path)
			if c != 0 { return c } return a.order - b.order
		}
	)

	var out = List[PathEntry]()
	var prev_path = ""
	var have_prev = false

	for item in walk.found {
		if have_prev and item.entry.path == prev_path { continue }

		prev_path = item.entry.path.clone()
		have_prev = true
		out.append(item.entry.clone())
	}

	return ok(out)
}

// Walks `path` returning sorted `PathEntry` matches for `options` and `exclude`.
export fn fs_glob_entries(
	path String,
	options GlobOptions,
	move exclude (fn(PathEntry) Bool)?,
) List[PathEntry]! {
	res := run_glob_walk(path, options, exclude)
	if res.is_ok() { return res }

	return error(wrap_fs_error(res.err(), path))
}

// ---- Copy ----

fn remove_ignoring_missing(path Bytes) Void! {
	if not valid_fs_bytes(path) { return error(invalid_fs()) }

	res := msstd_fs_remove(path, false)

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
		st := msstd_fs_stat(source, false)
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

		st := msstd_fs_stat(ancestor, false)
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

	st := msstd_fs_stat(destination, false)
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
	return msstd_fs_create_link(destination, link)
}

type Copier {
	entries, bytes Int
	destination Bytes
	ancestors List[Bytes]
}

fn var Copier.copy_file_bytes(
	source,
	destination Bytes,
	info FileInfo,
	exists Bool,
	options CopyOptions,
) Void! {
	input := msstd_fs_open(source, "r", 0)?
	acquired := msstd_fs_file_stat(input)?

	if not same_file(info, acquired) {
		void msstd_io_close(input)
		return error(invalid_fs())
	}

	if exists { remove_ignoring_missing(destination)? }

	var output = msstd_fs_open(destination, "wx", info.permissions)?
	var cloned = false

	if options.clone != CloneMode.Off {
		cl_res := msstd_fs_file_clone_into(output, input)

		if cl_res.is_ok() {
			made := msstd_fs_file_stat(output)?

			if made.size > self.bytes {
				void msstd_io_close(output)
				void msstd_io_close(input)
				return error(overflow_fs())
			}

			self.bytes -= made.size
			cloned = true
		} else {
			void msstd_io_close(output)
			void msstd_fs_remove(destination, false)

			if options.clone == CloneMode.Require {
				void msstd_io_close(input)
				return cl_res
			}

			output = msstd_fs_open(destination, "wx", info.permissions)?
		}
	}

	if not cloned {
		while true {
			room UInt := self.bytes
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

		msstd_fs_file_chmod(output, info.permissions)?
	}

	msstd_io_close(output)?
	void msstd_io_close(input)
	msstd_fs_chmod(destination, info.permissions, true)?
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

fn var Copier.copy_directory(
	source,
	destination Bytes,
	info FileInfo,
	previous FileInfo?,
	depth Int,
	options CopyOptions,
) Void! {
	if not options.recursive { return error(invalid_fs()) }
	if previous != null and not previous.is_directory() { return error(invalid_fs()) }
	if previous != null and not options.replace { return error(exists_fs()) }
	if not valid_fs_bytes(source) { return error(invalid_fs()) }

	canon := msstd_fs_canonicalize(source)?
	if bytes_within_path(canon, self.destination) or self.ancestors.contains(canon) {
		return error(invalid_fs())
	}

	exists := previous != null

	if not exists {
		if not valid_fs_bytes(destination) { return error(invalid_fs()) }

		msstd_fs_create_directory(destination, false)?
	}

	self.ancestors.append(canon)

	children_res := self.copy_children(source, destination, depth, options)
	_popped := self.ancestors.pop()
	if children_res.is_error() { return children_res }

	if not exists { msstd_fs_chmod(destination, info.permissions, true)? }
	if options.preserve_timestamps {
		msstd_fs_set_times(destination, info.accessed, info.modified, true)?
	}
}

fn var Copier.copy_children(
	source,
	destination Bytes,
	depth Int,
	options CopyOptions,
) Void! {
	children := msstd_fs_scandir(source)?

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

	filter := options.filter
	if filter != null {
		if not filter(lossy_utf8(source), lossy_utf8(destination)) { return ok() }
	}
	if not valid_fs_bytes(source) { return error(invalid_fs()) }

	var info = msstd_fs_stat(source, false)?
	if options.dereference { info = msstd_fs_stat(source, true)? }

	previous := destination_state(destination)?
	if previous != null {
		if same_file(info, previous) { return error(invalid_fs()) }
	}
	if info.is_directory() {
		return self.copy_directory(source, destination, info, previous, depth, options)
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
