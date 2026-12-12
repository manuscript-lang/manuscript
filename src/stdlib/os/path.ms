/*
Lexical path text: no function here touches the filesystem.

`path(text)` reads text under the running host's rules: backslash and drive roots on Windows, slash elsewhere. `posix(text)` and `windows(text)` fix one dialect, so a program can handle either spelling on any host. A `Path` carries its text and rules; methods return paths, so calls chain.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import path from "@std/os/path.ms"

config := path("/etc").join(["app", "main.toml"])
print(config.basename())
print(config.dirname().text)
```
*/
import (
	Bytes from "@std/bytes.ms",

	CompiledGlob, compile_glob_raw, match_glob_raw from "@std/internal/path/glob.ms",
	path_host_windows from "@std/internal/path/host.ms",
	basename_in,
	basename_without_in,
	dirname_in,
	extension_of_base,
	is_absolute_in,
	join_in,
	namespaced_in,
	native,
	normalize_in,
	relative_in,
	resolve_in,
	root_of,
	slash,
	text_of,
	trim_end_slashes,
	trim_slash_end from "@std/internal/path/lex.ms",
)

// A lexical path: its text and the rules that read it, POSIX or Windows. Build one with
// `path`, `posix` or `windows`; every method is lexical and never touches the filesystem.
// Methods that name a path return a `Path`, so calls chain; read `.text` to hand it to
// the filesystem.
export type Path {
	// The path as written.
	text String
	// Whether the Windows rules read this path (`true`) or the POSIX rules (`false`).
	windows Bool
}

// Returns the path text, so a `Path` is accepted where a `PathLike` is, such as
// `read_file(config)`.
fn hold Path.path_text() &String {
	return self.text
}

// Returns the last component after ignoring trailing separators.
fn Path.basename() String {
	return basename_in(self.windows, self.text)
}

// Returns the root prefix: `/` for POSIX, and a drive, UNC or slash root for Windows;
// empty text for a relative path.
fn Path.root() String {
	return split_path(self.windows, self.text).root()
}

// Returns the final component without its extension.
fn Path.stem() String {
	return split_path(self.windows, self.text).stem()
}

// Replaces the final extension, or adds one when absent.
fn Path.with_extension(extension &String) Path {
	split := split_path(self.windows, self.text)
	if split.stem().is_empty() { return Path(self.text.clone(), self.windows) }

	dot := if extension.is_empty() or extension.starts_with(".") { "" } else { "." }
	text := f"{split.directory_with_separator(self.windows)}{split.stem()}{dot}{extension}"
	return Path(text, self.windows)
}

// Returns the basename with `suffix` removed when it matches exactly. It is not an
// extension stripper: a suffix equal to the whole basename is not removed.
fn Path.basename_without(suffix &String) String {
	return basename_without_in(self.windows, self.text, suffix)
}

// Returns the directory component.
fn Path.dirname() Path {
	return Path(dirname_in(self.windows, self.text), self.windows)
}

// Returns the final dot extension, or empty text for extensionless names and simple
// dotfiles.
fn Path.extension() String {
	return extension_in(self.windows, self.text)
}

// Tests absolute-root syntax; a Windows drive-relative spelling is not absolute.
fn Path.is_absolute() Bool {
	return is_absolute_in(self.windows, self.text)
}

// Appends `parts` and normalizes separators and dot segments; empty parts are skipped.
fn Path.join(parts &List[String]) Path {
	var all = [self.text.clone()]
	all.extend(parts.clone())
	return Path(join_in(self.windows, all), self.windows)
}

// Cleans repeated separators and dot segments lexically; it does not resolve symlinks.
fn Path.normalize() Path {
	return Path(normalize_in(self.windows, self.text), self.windows)
}

// Computes the lexical relative path from this path to `target`, both absolute. Paths
// with different roots, such as Windows drives, return `target` normalized. A relative
// path or a NUL byte returns EINVAL.
fn Path.relative(target &Path) Path! {
	text := relative_in(self.windows, self.text, target.text)?
	return ok(Path(text, self.windows))
}

// Resolves `parts` against this absolute path, without consulting the process working
// directory. A relative path or a NUL byte returns EINVAL.
fn Path.resolve(parts &List[String]) Path! {
	text := resolve_in(self.windows, self.text, parts)?
	return ok(Path(text, self.windows))
}

// Returns slash for POSIX or backslash for Windows path components.
fn Path.separator() String {
	return if self.windows { "\\" } else { "/" }
}

// Returns colon for POSIX or semicolon for Windows path-list entries.
fn Path.delimiter() String {
	return if self.windows { ";" } else { ":" }
}

// Returns a Windows namespaced absolute path when applicable; POSIX paths are
// unchanged.
fn Path.to_namespaced_path() Path {
	return Path(namespaced_in(self.windows, self.text), self.windows)
}

// Tests this lexical path against the supported glob syntax; malformed patterns return
// EINVAL.
fn Path.matches_glob(pattern &String) Bool! {
	return glob_in(self.windows, self.text, pattern)
}

// Compiles a glob pattern once for matching many paths under these rules; malformed
// patterns return EINVAL.
fn Path.compile_glob(pattern &String) Glob! {
	return ok(Glob(compiled: compile_glob_raw(self.windows, pattern)?))
}

// Where the base lies in the text: bytes [start, end), with the directory ending at
// `directory_end`.
type BaseSpan {
	start, end, directory_end UInt
}

fn locate_base(windows Bool, data &Bytes, root_len UInt) BaseSpan {
	end := trim_slash_end(data, data.length())
	root_core := trim_slash_end(data, root_len)
	if end <= root_core { return BaseSpan(start: 0, end: 0, directory_end: root_len) }

	var at = end
	while at > 0 and data[at - 1].to_int() != 47 { at -= 1 }

	var start UInt = 0
	var directory_end UInt = 0

	if at > 0 {
		start = at
		directory_end = at - 1
	} else if windows and root_len == 2 {
		start = 2
		directory_end = root_len
	}

	if directory_end < root_len { directory_end = root_len }
	return BaseSpan(start: start, end: end, directory_end: directory_end)
}

// The extension starts at the last dot of the base, unless that dot is the base's first
// byte or the base is `..`; with none it is empty, starting at the base's end.
fn extension_start(data &Bytes, base_start, base_end UInt) UInt {
	// `dot_end` is one past the last dot of the base, or `base_start` without one.
	var dot_end = base_end
	while dot_end > base_start and data[dot_end - 1].to_int() != 46 { dot_end -= 1 }

	is_parent := (
		base_end - base_start == 2 and dot_end == base_start + 2
		and data[base_start].to_int() == 46
	)
	if dot_end <= base_start + 1 or is_parent { return base_end }

	return dot_end - 1
}

// Where the parts of a path lie, by byte position in its original spelling.
type Split {
	source String
	root_len, base_start, base_end, directory_end, dot UInt
}

fn Split.root() String {
	return text_of(self.source.view_bytes(), 0, self.root_len)
}

fn Split.stem() String {
	return text_of(self.source.view_bytes(), self.base_start, self.dot)
}

fn Split.extension() String {
	return text_of(self.source.view_bytes(), self.dot, self.base_end)
}

// The directory part, followed by the dialect's separator unless it is only the root or
// empty.
fn Split.directory_with_separator(windows Bool) String {
	directory := text_of(self.source.view_bytes(), 0, self.directory_end)
	if directory.is_empty() or self.directory_end == self.root_len { return directory }

	return f"{directory}{native(windows, "/")}"
}

// Splits by byte positions, so every part is one view of `original`; backslashes are
// read as slashes on Windows (the same positions).
fn split_path(windows Bool, original &String) Split {
	text := slash(windows, original)
	root_len := root_of(windows, text).length()
	data := text.view_bytes()
	base := locate_base(windows, data, root_len)
	dot := extension_start(data, base.start, base.end)
	return Split(
		original.clone(), root_len, base.start, base.end, base.directory_end, dot
	)
}

fn extension_in(windows Bool, text &String) String {
	if windows { return split_path(true, text).extension() }

	trimmed := trim_end_slashes(text)
	slash_at := trimmed.last_index_of("/")
	base := if slash_at == null {
		trimmed
	} else {
		trimmed.view((slash_at or 0) + 1, trimmed.length()).clone()
	}
	return extension_of_base(base)
}

fn glob_in(windows Bool, path, pattern &String) Bool! {
	compiled := compile_glob_raw(windows, pattern)?
	return match_glob_raw(compiled, path)
}

// Returns `text` as a path under the running host's rules: backslash and drive roots on
// Windows, slash elsewhere.
export fn path(text &String) Path {
	return Path(text.clone(), path_host_windows())
}

// Returns `text` as a path under POSIX rules, on any host.
export fn posix(text &String) Path {
	return Path(text.clone(), false)
}

// Returns `text` as a path under Windows rules, on any host.
export fn windows(text &String) Path {
	return Path(text.clone(), true)
}

// A compiled glob pattern that can be reused across paths. It matches `*`, `?`, `[...]`
// classes, `{a,b}` and `{1..3}` braces, `@(..)`, `+(..)`, `?(..)`, `!(..)` and `*(..)`
// groups, and `**` segments, as `Path.matches_glob` does.
export opaque type Glob {
	// The compiled pattern representation evaluated on each `matches` call.
	compiled CompiledGlob
}

// Tests one lexical path against the compiled pattern; a path with a NUL byte returns
// EINVAL.
fn Glob.matches(path &String) Bool! {
	return match_glob_raw(self.compiled, path)
}
