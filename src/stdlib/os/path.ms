/*
Lexical path text: no function here touches the filesystem.

The module functions (`join`, `basename`, `normalize`, ...) follow the running host: backslash and drive roots on Windows, slash elsewhere. `posix()` and `windows()` return a `Path` with the same operations as methods for one fixed dialect, so a program can handle either spelling on any host.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import basename, join from "@std/os/path.ms"

config := join(["/etc", "app", "main.toml"])
name := basename(config)
print(name)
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

// The path rules of one platform, POSIX or Windows. Get one from `posix()` or
// `windows()` and call its methods; they are lexical and never touch the filesystem. The
// functions of this module (`join`, `basename`, ...) are the same operations under the
// running host's rules.
export type Path {
	// Whether these rules are the Windows ones (`true`) or the POSIX ones (`false`).
	windows Bool
}

// Returns the last component after ignoring trailing separators under this view's
// path rules.
fn Path.basename(path &String) String {
	return basename_in(self.windows, path)
}

// Returns the root prefix under this dialect's rules: `/` for POSIX, and a drive, UNC
// or slash root for Windows; empty text for a relative path.
fn Path.root(path &String) String {
	return split_path(self.windows, path).root()
}

// Returns the final component without its extension under this dialect's rules.
fn Path.stem(path &String) String {
	return split_path(self.windows, path).stem()
}

// Replaces the final extension, or adds one when absent, under this dialect's
// rules.
fn Path.with_extension(path, extension &String) String {
	split := split_path(self.windows, path)
	if split.stem().is_empty() { return path.clone() }

	dot := if extension.is_empty() or extension.starts_with(".") { "" } else { "." }
	return f"{split.directory_with_separator(self.windows)}{split.stem()}{dot}{extension}"
}

// Returns the basename with `suffix` removed when it matches exactly. It is not an
// extension stripper: a suffix equal to the whole basename is not removed.
fn Path.basename_without(path, suffix &String) String {
	return basename_without_in(self.windows, path, suffix)
}

// Returns the directory component using the selected POSIX or Windows convention.
fn Path.dirname(path &String) String {
	return dirname_in(self.windows, path)
}

// Returns the final dot extension, or empty text for extensionless names and simple
// dotfiles.
fn Path.extension(path &String) String {
	return extension_in(self.windows, path)
}

// Tests absolute-root syntax; a Windows drive-relative spelling is not absolute.
fn Path.is_absolute(path &String) Bool {
	return is_absolute_in(self.windows, path)
}

// Joins nonempty parts and normalizes separators/dot segments without filesystem
// access.
fn Path.join(parts &List[String]) String {
	return join_in(self.windows, parts)
}

// Cleans repeated separators and dot segments lexically; it does not resolve
// symlinks.
fn Path.normalize(path &String) String {
	return normalize_in(self.windows, path)
}

// Computes the lexical relative path from `base` to `target`, both absolute. Paths
// with different roots, such as Windows drives, return `target` normalized. A
// relative argument or a NUL byte returns EINVAL.
fn Path.relative(base, target &String) String! {
	return relative_in(self.windows, base, target)
}

// Resolves `parts` against the absolute `base`, without consulting the process
// working directory. A relative `base` or a NUL byte returns EINVAL.
fn Path.resolve(base &String, parts &List[String]) String! {
	return resolve_in(self.windows, base, parts)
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
fn Path.to_namespaced_path(path &String) String {
	return namespaced_in(self.windows, path)
}

// Tests one lexical path against the supported glob syntax; malformed patterns
// return EINVAL.
fn Path.matches_glob(path, pattern &String) Bool! {
	return glob_in(self.windows, path, pattern)
}

// Compiles a glob pattern once for matching many paths under this dialect's rules;
// malformed patterns return EINVAL.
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

// The rules of the running host: POSIX, or Windows on Windows. The functions below use
// them; `posix()` and `windows()` choose a dialect explicitly.
fn host_rules() Path {
	return Path(windows: path_host_windows())
}

// Returns the last component after ignoring trailing separators. Same as
// `Path.basename` under the running host's rules.
export fn basename(path &String) String {
	return host_rules().basename(path)
}

// Returns the final component without its extension. Same as `Path.stem` under the
// running host's rules.
export fn stem(path &String) String {
	return host_rules().stem(path)
}

// Returns the root prefix: `/` on POSIX, a drive, UNC or slash root on Windows; empty
// text for a relative path. Same as `Path.root` under the running host's rules.
export fn root(path &String) String {
	return host_rules().root(path)
}

// Replaces the final extension, or adds one when absent. Same as `Path.with_extension`
// under the running host's rules.
export fn with_extension(path, extension &String) String {
	return host_rules().with_extension(path, extension)
}

// Returns the basename with `suffix` removed when it matches exactly; a suffix equal to
// the whole basename is not removed. Same as `Path.basename_without` under the running
// host's rules.
export fn basename_without(path, suffix &String) String {
	return host_rules().basename_without(path, suffix)
}

// Returns the directory component. Same as `Path.dirname` under the running host's
// rules.
export fn dirname(path &String) String {
	return host_rules().dirname(path)
}

// Returns the final dot extension, or empty text for extensionless names and simple
// dotfiles. Same as `Path.extension` under the running host's rules.
export fn extension(path &String) String {
	return host_rules().extension(path)
}

// Tests absolute-root syntax; a Windows drive-relative spelling is not absolute. Same
// as `Path.is_absolute` under the running host's rules.
export fn is_absolute(path &String) Bool {
	return host_rules().is_absolute(path)
}

// Joins nonempty parts and normalizes separators and dot segments without filesystem
// access. Same as `Path.join` under the running host's rules.
export fn join(parts &List[String]) String {
	return host_rules().join(parts)
}

// Cleans repeated separators and dot segments lexically; it does not resolve symlinks.
// Same as `Path.normalize` under the running host's rules.
export fn normalize(path &String) String {
	return host_rules().normalize(path)
}

// Computes the lexical relative path from `base` to `target`, both absolute. Paths with
// different roots return `target` normalized. A relative argument or a NUL byte returns
// EINVAL. Same as `Path.relative` under the running host's rules.
export fn relative(base, target &String) String! {
	return host_rules().relative(base, target)
}

// Resolves `parts` against the absolute `base`, without consulting the process working
// directory. A relative `base` or a NUL byte returns EINVAL. Same as `Path.resolve`
// under the running host's rules.
export fn resolve(base &String, parts &List[String]) String! {
	return host_rules().resolve(base, parts)
}

// Returns slash on POSIX or backslash on Windows. Same as `Path.separator` under the
// running host's rules.
export fn separator() String {
	return host_rules().separator()
}

// Returns colon on POSIX or semicolon on Windows, for path-list entries. Same as
// `Path.delimiter` under the running host's rules.
export fn delimiter() String {
	return host_rules().delimiter()
}

// Returns a Windows namespaced absolute path on Windows; POSIX paths are unchanged.
// Same as `Path.to_namespaced_path` under the running host's rules.
export fn to_namespaced_path(path &String) String {
	return host_rules().to_namespaced_path(path)
}

// Tests one lexical path against the supported glob syntax; malformed patterns return
// EINVAL. Same as `Path.matches_glob` under the running host's rules.
export fn matches_glob(path, pattern &String) Bool! {
	return host_rules().matches_glob(path, pattern)
}

// Compiles a glob pattern once for matching many paths; malformed patterns return
// EINVAL. Same as `Path.compile_glob` under the running host's rules.
export fn compile_glob(pattern &String) Glob! {
	return host_rules().compile_glob(pattern)
}

// Returns path operations using POSIX separators and parsing rules.
export fn posix() Path {
	return Path(windows: false)
}

// Returns path operations using Windows separators and parsing rules.
export fn windows() Path {
	return Path(windows: true)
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
