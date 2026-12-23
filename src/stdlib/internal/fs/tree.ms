// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	DirectoryEntry, FileInfo, GlobOptions, PathEntry from "@std/os/fs.ms",

	FS_MAX_DEPTH, compare_bytes, fs_absolute_bytes, fs_canonicalize, lossy_utf8,
	wrap_fs_error from "@std/internal/fs/fs.ms",
	fs_scandir_names, fs_stat from "@std/internal/fs/ops.ms",
	bytes_basename, bytes_clean, bytes_dirname, bytes_is_absolute, bytes_join,
	bytes_relative, bytes_to_slashes, bytes_within_path, clean_elements,
	parse_prefix from "@std/internal/path/core.ms",
	CompiledGlob, compile_glob_raw, match_glob_raw from "@std/internal/path/glob.ms",
	path_host_windows from "@std/internal/path/host.ms",
	NO_POS, invalid_input, limit_exceeded from "@std/internal/runtime/errors.ms",
	has_nul from "@std/internal/text/ascii.ms",
)

GLOB_CHARACTERS := "*?[]{}()!"

export type GlobPatternSpec {
	glob CompiledGlob
	directories_only, absolute Bool
	beyond CompiledGlob?
}

fn without_dot_segments(pattern &String, windows Bool) String {
	parts := pattern.split("/").filter(seg => not seg.is_empty() and seg != ".")
	leading := if windows and pattern.starts_with("//") {
		"//"
	} else if pattern.starts_with("/") {
		"/"
	} else {
		""
	}
	return f"{leading}{parts.join("/")}"
}

export fn compile_glob_pattern_for(pattern &String, windows Bool) GlobPatternSpec! {
	if has_nul(pattern) or pattern.view_bytes().decode_utf8() == null {
		return error(invalid_input())
	}

	raw := pattern.view_bytes()
	slashed := if windows {
		lossy_utf8(bytes_to_slashes(true, raw))
	} else {
		pattern.clone()
	}
	cleaned := without_dot_segments(slashed, windows)
	glob := compile_glob_raw(windows, cleaned)?
	var beyond CompiledGlob? = null
	if cleaned.length() > 3 and cleaned.ends_with("/**") {
		beyond = compile_glob_raw(windows, f"{cleaned}/*")?
	}
	return ok(GlobPatternSpec(
		glob: glob, directories_only: slashed.ends_with("/"),
		absolute: bytes_is_absolute(windows, raw), beyond: beyond
	))
}

fn compile_pattern_one(pattern &String) GlobPatternSpec! {
	return compile_glob_pattern_for(pattern, path_host_windows())
}

fn compile_pattern_list(patterns &List[String]) List[GlobPatternSpec]! {
	var specs = List[GlobPatternSpec](reserve: patterns.length())
	for p in patterns {
		specs.append(compile_pattern_one(p)?)
	}
	return ok(specs)
}

fn pattern_hit(
	spec &GlobPatternSpec, rel_val, abs_val &String, names_directory Bool
) Bool! {
	if spec.directories_only and not names_directory { return ok(false) }

	target := if spec.absolute { abs_val } else { rel_val }
	beyond := spec.beyond
	if beyond != null and not names_directory { return match_glob_raw(beyond, target) }

	return match_glob_raw(spec.glob, target)
}

fn any_hit(
	specs &List[GlobPatternSpec], rel_val, abs_val &String, names_directory,
	skip_relative Bool
) Bool! {
	for spec in specs {
		if skip_relative and not spec.absolute { continue }
		if pattern_hit(spec, rel_val, abs_val, names_directory)? { return ok(true) }
	}

	return ok(false)
}

fn has_glob_character(part &String) Bool {
	raw := part.view_bytes()
	table := GLOB_CHARACTERS.view_bytes()
	var i UInt = 0

	while i < raw.length() {
		if table.index_of_byte(raw[i]) != null { return true }

		i += 1
	}

	return false
}

export fn pattern_base_for(root &Bytes, pattern &String, windows Bool) Bytes {
	pat_bytes := pattern.view_bytes()
	var base = root.clone()
	var scan_from UInt = 0

	if bytes_is_absolute(windows, pat_bytes) {
		p := parse_prefix(pat_bytes, windows)
		base = clean_elements(windows, pat_bytes.view(0, p.body), 0)
		scan_from = p.body
	}

	tail := if windows {
		lossy_utf8(
			bytes_to_slashes(
				true, pat_bytes.view(scan_from, pat_bytes.length())
			)
		)
	} else {
		pattern.view(scan_from, pattern.length()).clone()
	}

	for part in tail.split("/") {
		if part.is_empty() or part == "." { continue }
		if has_glob_character(part) { break }

		if part == ".." {
			base = bytes_dirname(windows, base)
		} else {
			base = bytes_join(windows, base, part.view_bytes())
		}
	}

	return base
}

fn pattern_base(root &Bytes, pattern &String) Bytes {
	return pattern_base_for(root, pattern, path_host_windows())
}

fn collect_starts(root &Bytes, patterns &List[String]) List[Bytes] {
	var starts = [root.clone()]
	norm_root := bytes_clean(path_host_windows(), root)

	for pat in patterns {
		base := pattern_base(root, pat)
		st := fs_stat(base, false)

		if info := st {
			if info.is_directory() {
				starts.append(base)
				continue
			}
		}

		if bytes_clean(path_host_windows(), base) != norm_root {
			starts.append(bytes_dirname(path_host_windows(), base))
		}
	}

	return starts
}

fn compare_counts(a, b UInt) Int {
	if a < b { return -1 }
	if a > b { return 1 }

	return 0
}

fn select_starts(root &Bytes, patterns &List[String]) List[Bytes] {
	var all = collect_starts(root, patterns)

	all.sort(
		fn(a, b &Bytes) Int {
			if a.length() != b.length() {
				return compare_counts(a.length(), b.length())
			} return compare_bytes(a, b)
		}
	)

	var selected = List[Bytes]()
	windows := path_host_windows()
	for s in all {
		if not selected.any(prev => bytes_within_path(windows, prev, s)) {
			selected.append(s)
		}
	}
	return selected
}

type GlobFound {
	entry PathEntry
	order UInt
}

fn is_target_directory(path &Bytes) Bool {
	st := fs_stat(path, true)
	if info := st { return info.is_directory() }

	return false
}

fn names_directory(path &Bytes, info &FileInfo) Bool {
	return info.is_directory() or (info.is_symlink() and is_target_directory(path))
}

fn glob_entry(path &Bytes, rel String, info &FileInfo) PathEntry {
	return PathEntry(
		path: rel,
		entry: DirectoryEntry(
			name: lossy_utf8(bytes_basename(path_host_windows(), path)),
			directory: info.is_directory(), symlink: info.is_symlink()
		),
	)
}

fn call_exclude(exclude &(fn(&PathEntry) Bool)?, entry &PathEntry) Bool {
	if exclude == null { return false }
	return exclude(entry)
}

// Whether the walk descends into `path`: a directory, or a symlink to one when
// links are followed. A dangling or looping link is not entered.
fn should_enter(path &Bytes, info &FileInfo, follow_links Bool) Bool! {
	if not (info.is_symlink() and follow_links) { return ok(info.is_directory()) }

	target := fs_stat(path, true)
	if t_info := target { return ok(t_info.is_directory()) }

	cause := target.err()
	if cause.kind == "ENOENT" or cause.kind == "ELOOP" { return ok(false) }

	return error(cause.clone())
}

type GlobWalk {
	follow_links Bool
	remaining, max_results UInt
	patterns List[GlobPatternSpec]
	excluded List[GlobPatternSpec]
	root Bytes
	ancestors List[Bytes]
	found List[GlobFound]
}

fn var GlobWalk.walk_children(
	path &Bytes,
	depth UInt,
	exclude &(fn(&PathEntry) Bool)?,
) Void! {
	children := fs_scandir_names(path)?

	for child in children {
		child_path := bytes_join(path_host_windows(), path, child)
		self.visit_path(child_path, depth + 1, exclude)?
	}
}

fn var GlobWalk.enter_directory(
	path &Bytes,
	depth UInt,
	exclude &(fn(&PathEntry) Bool)?,
) Void! {
	canon := fs_canonicalize(path)?
	if self.ancestors.contains(canon) { return ok() }

	self.ancestors.append(canon)

	res := self.walk_children(path, depth, exclude)
	void self.ancestors.pop()
	return res
}

fn var GlobWalk.add_found(entry PathEntry) Void! {
	if self.found.length() >= self.max_results { return error(limit_exceeded()) }

	order := self.found.length()
	self.found.append(GlobFound(entry: entry, order: order))
}

// Matches `path` against the patterns and records it when selected. Returns
// whether the entry is excluded, in which case the walk does not descend.
fn var GlobWalk.record_path(
	path &Bytes,
	info &FileInfo,
	exclude &(fn(&PathEntry) Bool)?,
) Bool! {
	rel := lossy_utf8(bytes_relative(path_host_windows(), self.root, path))
	abs := lossy_utf8(bytes_to_slashes(path_host_windows(), path))
	names_dir := names_directory(path, info)
	by_pattern := any_hit(self.excluded, rel, abs, names_dir, false)?
	is_selected := (
		not by_pattern and any_hit(self.patterns, rel, abs, names_dir, rel == ".")?
	)
	entry := glob_entry(path, rel, info)
	is_excluded := by_pattern or call_exclude(exclude, entry)
	if not is_excluded and is_selected { self.add_found(entry)? }
	return ok(is_excluded)
}

fn var GlobWalk.visit_path(
	path &Bytes,
	depth UInt,
	exclude &(fn(&PathEntry) Bool)?,
) Void! {
	if self.remaining == 0 or depth > FS_MAX_DEPTH {
		return error(limit_exceeded())
	}

	self.remaining -= 1

	info := fs_stat(path, false)?
	if self.record_path(path, info, exclude)? { return ok() }
	if not should_enter(path, info, self.follow_links)? { return ok() }

	return self.enter_directory(path, depth, exclude)
}

fn var GlobWalk.visit_start(start &Bytes, exclude &(fn(&PathEntry) Bool)?) Void! {
	res := self.visit_path(start, 0, exclude)
	if res.is_ok() { return ok() }

	cause := res.err()
	if cause.kind == "ENOENT" { return ok() }

	return error(cause.clone())
}

// The found entries ordered by path, keeping the first of any duplicate path.
fn var GlobWalk.sorted_entries() List[PathEntry] {
	self.found.sort(
		fn(a, b &GlobFound) Int {
			c := a.entry.path.compare(b.entry.path)
			if c != 0 { return c } return compare_counts(a.order, b.order)
		}
	)

	var out = List[PathEntry]()
	var prev_path = ""
	var have_prev = false

	for item in self.found {
		if have_prev and item.entry.path == prev_path { continue }

		prev_path = item.entry.path.clone()
		have_prev = true
		out.append(item.entry.clone())
	}

	return out
}

fn run_glob_walk(
	path &String,
	options &GlobOptions,
	exclude &(fn(&PathEntry) Bool)?,
) List[PathEntry]! {
	max_entries := options.max_entries or NO_POS
	max_results := options.max_results or NO_POS
	patterns := compile_pattern_list(options.patterns)?
	excluded := compile_pattern_list(options.exclude)?
	if path.is_empty() { return error(invalid_input()) }

	root := fs_absolute_bytes(path.view_bytes().clone())
	var walk = GlobWalk(
		follow_links: options.follow_links, remaining: max_entries,
		max_results: max_results, patterns: patterns, excluded: excluded,
		root: root.clone(), ancestors: [], found: []
	)
	for start in select_starts(root, options.patterns) {
		walk.visit_start(start, exclude)?
	}
	return ok(walk.sorted_entries())
}

// Walks `path` returning sorted `PathEntry` matches for `options` and `exclude`.
export fn fs_glob_entries(
	path &String,
	options &GlobOptions,
	exclude (fn(&PathEntry) Bool)?,
) List[PathEntry]! {
	return run_glob_walk(path, options, exclude).map_error(e => wrap_fs_error(e, path))
}
