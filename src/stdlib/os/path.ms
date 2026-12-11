/*
Lexical path text: no function here touches the filesystem.

Every function exists twice. The module-level one follows the host's rules (backslash and drive roots on Windows, slash elsewhere). `posix()` and `windows()` return the same operations for one chosen dialect, so a program can handle either spelling on any host.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import join, basename from "@std/os/path.ms"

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

// The components of a path: root, directory, base, extension, and name. `parse` splits
// a path into them and `format` joins them again.
export type PathParts {
	// Root prefix under the chosen path rules, including a POSIX slash or Windows
	// drive/UNC root.
	root String
	// Directory portion, including the root when present; `format` prefers it over
	// `root`.
	directory String
	// Final component with its extension; `format` prefers it over `name` plus
	// `extension`.
	base String
	// Final extension including its dot; simple dotfiles and dot/dot-dot components
	// have no extension.
	extension String
	// Final component with its extension removed, retaining the original spelling.
	name String
}

// Path operations using either POSIX or Windows path conventions.
export interface PathOperations {
	// Returns the last component after ignoring trailing separators under this view's
	// path rules.
	fn basename(path &String) String
	// Returns the basename with `suffix` removed when it matches exactly. It is not an
	// extension stripper: a suffix equal to the whole basename is not removed.
	fn basename_without(path, suffix &String) String
	// Returns the directory component using the selected POSIX or Windows convention.
	fn dirname(path &String) String
	// Returns the final dot extension, or empty text for extensionless names and simple
	// dotfiles.
	fn extension(path &String) String
	// Tests absolute-root syntax; a Windows drive-relative spelling is not absolute.
	fn is_absolute(path &String) Bool
	// Joins nonempty parts and normalizes separators/dot segments without filesystem
	// access.
	fn join(parts &List[String]) String
	// Cleans repeated separators and dot segments lexically; it does not resolve
	// symlinks.
	fn normalize(path &String) String
	// Computes the lexical relative path from `base` to `target`, both absolute. Paths
	// with different roots, such as Windows drives, return `target` normalized. A
	// relative argument or a NUL byte returns EINVAL.
	fn relative(base, target &String) String!
	// Resolves `parts` against the absolute `base`, without consulting the process
	// working directory. A relative `base` or a NUL byte returns EINVAL.
	fn resolve(base &String, parts &List[String]) String!
	// Splits the original spelling into root, directory, base, extension and name
	// without filesystem access.
	fn parse(path &String) PathParts
	// Builds a path from `parts`, preferring `directory` over `root` and `base` over
	// `name` plus `extension`.
	fn format(parts &PathParts) String
	// Returns slash for POSIX or backslash for Windows path components.
	fn separator() String
	// Returns colon for POSIX or semicolon for Windows path-list entries.
	fn delimiter() String
	// Returns a Windows namespaced absolute path when applicable; POSIX paths are
	// unchanged.
	fn to_namespaced_path(path &String) String
	// Tests one lexical path against the supported glob syntax; malformed patterns
	// return EINVAL.
	fn matches_glob(path, pattern &String) Bool!
	// Compiles a glob pattern once for matching many paths under this dialect's rules;
	// malformed patterns return EINVAL.
	fn compile_glob(pattern &String) Glob!
	// Returns the final component without its extension under this dialect's rules.
	fn stem(path &String) String
	// Replaces the final extension, or adds one when absent, under this dialect's
	// rules.
	fn with_extension(path, extension &String) String
}

// One dialect's rules; the interface implementation forwards to the functions below
// with its flag.
type Dialect {
	windows Bool
}

fn Dialect.basename(path &String) String {
	return basename_in(self.windows, path)
}

fn Dialect.stem(path &String) String {
	return parse_in(self.windows, path).name
}

fn Dialect.with_extension(path, extension &String) String {
	parts := parse_in(self.windows, path)
	if parts.name.is_empty() { return path.clone() }

	return format_in(
		self.windows,
		PathParts(
			root: parts.root.clone(), directory: parts.directory.clone(), base: "",
			extension: extension.clone(), name: parts.name
		),
	)
}

fn Dialect.basename_without(path, suffix &String) String {
	return basename_without_in(self.windows, path, suffix)
}

fn Dialect.dirname(path &String) String {
	return dirname_in(self.windows, path)
}

fn Dialect.extension(path &String) String {
	return extension_in(self.windows, path)
}

fn Dialect.is_absolute(path &String) Bool {
	return is_absolute_in(self.windows, path)
}

fn Dialect.join(parts &List[String]) String {
	return join_in(self.windows, parts)
}

fn Dialect.normalize(path &String) String {
	return normalize_in(self.windows, path)
}

fn Dialect.relative(base, target &String) String! {
	return relative_in(self.windows, base, target)
}

fn Dialect.resolve(base &String, parts &List[String]) String! {
	return resolve_in(self.windows, base, parts)
}

fn Dialect.parse(path &String) PathParts {
	return parse_in(self.windows, path)
}

fn Dialect.format(parts &PathParts) String {
	return format_in(self.windows, parts)
}

fn Dialect.separator() String {
	return if self.windows { "\\" } else { "/" }
}

fn Dialect.delimiter() String {
	return if self.windows { ";" } else { ":" }
}

fn Dialect.to_namespaced_path(path &String) String {
	return namespaced_in(self.windows, path)
}

fn Dialect.matches_glob(path, pattern &String) Bool! {
	return glob_in(self.windows, path, pattern)
}

fn Dialect.compile_glob(pattern &String) Glob! {
	return ok(Glob(compiled: compile_glob_raw(self.windows, pattern)?))
}

fn parse_in(windows Bool, original &String) PathParts {
	if windows { return parse_core(true, slash(true, original), original) }
	return parse_core(false, original, original)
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

// Splits by byte positions, so every field is one view of `original` decoded; `text` is
// `original` with backslashes read as slashes (the same positions).
fn parse_core(windows Bool, text, original &String) PathParts {
	root_len := root_of(windows, text).length()
	data := text.view_bytes()
	source := original.view_bytes()
	base := locate_base(windows, data, root_len)
	dot := extension_start(data, base.start, base.end)
	return PathParts(
		root: text_of(source, 0, root_len),
		directory: text_of(source, 0, base.directory_end),
		base: text_of(source, base.start, base.end),
		extension: text_of(source, dot, base.end),
		name: text_of(source, base.start, dot)
	)
}

// Builds a path from `parts`: `directory` (else `root`), then `base` (else `name` plus
// `extension`), joined by the dialect's separator.
fn format_in(windows Bool, parts &PathParts) String {
	directory := if parts.directory.is_empty() { parts.root.clone() } else { parts.directory.clone() }
	var base = parts.base.clone()

	if base.is_empty() {
		extension := parts.extension

		if not extension.is_empty() and not extension.starts_with(".") {
			base = f"{parts.name}.{extension}"
		} else {
			base = f"{parts.name}{extension}"
		}
	}

	if directory.is_empty() { return base }
	if directory == parts.root { return f"{directory}{base}" }

	return f"{directory}{native(windows, "/")}{base}"
}

fn extension_in(windows Bool, text &String) String {
	if windows { return parse_in(true, text).extension }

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

// Returns path operations using POSIX separators and parsing rules.
export fn posix() PathOperations {
	return Dialect(windows: false)
}

// Returns path operations using Windows separators and parsing rules.
export fn windows() PathOperations {
	return Dialect(windows: true)
}

// Returns the final path component, excluding trailing separators.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// import basename, dirname, extension from "@std/os/path.ms"
//
// print(basename("/srv/app/main.ms"))   // main.ms
// print(dirname("/srv/app/main.ms"))    // /srv/app
// print(extension("/srv/app/main.ms"))  // .ms
// ```
export fn basename(path &String) String {
	return basename_in(path_host_windows(), path)
}

// Returns the basename with `suffix` removed when it matches exactly. A suffix equal to
// the whole basename is not removed.
export fn basename_without(path, suffix &String) String {
	return basename_without_in(path_host_windows(), path, suffix)
}

// Returns the directory portion of a path, or `.` when it has none.
export fn dirname(path &String) String {
	return dirname_in(path_host_windows(), path)
}

// Returns the final extension, including its leading dot, or an empty string.
export fn extension(path &String) String {
	return extension_in(path_host_windows(), path)
}

// Reports whether a path is absolute according to the host path rules.
export fn is_absolute(path &String) Bool {
	return is_absolute_in(path_host_windows(), path)
}

// Joins path parts using the host separator and normalizes the result.
//
// <!-- manuscript-example: {"mode":"fragment","given":[]} -->
// ```manuscript
// import join, normalize from "@std/os/path.ms"
//
// print(join(["srv", "app", "main.ms"]))      // srv/app/main.ms
// print(normalize("srv/./app/../main.ms"))    // srv/main.ms
// ```
export fn join(parts &List[String]) String {
	return join_in(path_host_windows(), parts)
}

// Normalizes separators and dot segments without accessing the filesystem.
export fn normalize(path &String) String {
	return normalize_in(path_host_windows(), path)
}

// Computes a relative path from `base` to `target` using host path rules.
export fn relative(base, target &String) String! {
	return relative_in(path_host_windows(), base, target)
}

// Resolves path parts against a base using host path conventions.
export fn resolve(base &String, parts &List[String]) String! {
	return resolve_in(path_host_windows(), base, parts)
}

// Splits a path into its root, directory, base, extension, and name.
export fn parse(path &String) PathParts {
	return parse_in(path_host_windows(), path)
}

// Formats parsed path components as a path string.
export fn format(parts &PathParts) String {
	return format_in(path_host_windows(), parts)
}

// Returns the final component without its extension: `stem("a/b.tar.gz")` is `"b.tar"`
// and a dotfile such as `.bashrc` keeps its whole name.
export fn stem(path &String) String {
	return parse(path).name
}

// Replaces the final extension, or adds one when there is null, keeping the directory:
// `with_extension("a/b.txt", "md")` is `"a/b.md"`. A leading dot in `extension` is
// optional and an empty `extension` removes the current one. A path with no final
// component, such as `"/"`, comes back unchanged.
export fn with_extension(path, extension &String) String {
	parts := parse(path)
	if parts.name.is_empty() { return path.clone() }

	return format(PathParts(
		root: parts.root.clone(), directory: parts.directory.clone(), base: "",
		extension: extension.clone(), name: parts.name
	))
}

// Returns the host's path separator.
export fn separator() String {
	return if path_host_windows() { "\\" } else { "/" }
}

// Returns the host's path-list delimiter.
export fn delimiter() String {
	return if path_host_windows() { ";" } else { ":" }
}

// On Windows, returns the `\\?\` namespaced form of an absolute path; elsewhere, and
// for other paths, returns the path unchanged.
export fn to_namespaced_path(path &String) String {
	return namespaced_in(path_host_windows(), path)
}

// Tests a path against a glob pattern. To test many paths against one pattern, compile
// it once with `compile_glob`.
export fn matches_glob(path, pattern &String) Bool! {
	return glob_in(path_host_windows(), path, pattern)
}

// A compiled glob pattern that can be reused across paths. It matches `*`, `?`, `[...]`
// classes, `{a,b}` and `{1..3}` braces, `@(..)`, `+(..)`, `?(..)`, `!(..)` and `*(..)`
// groups, and `**` segments, as `matches_glob` does.
export opaque type Glob {
	// The compiled pattern representation evaluated on each `matches` call.
	compiled CompiledGlob
}

// Tests one lexical path against the compiled pattern; a path with a NUL byte returns
// EINVAL.
fn Glob.matches(path &String) Bool! {
	return match_glob_raw(self.compiled, path)
}

// Compiles a glob pattern under the host path rules. Malformed patterns return EINVAL.
export fn compile_glob(pattern &String) Glob! {
	return ok(Glob(compiled: compile_glob_raw(path_host_windows(), pattern)?))
}
