/*
Lexical path algorithms shared by `@std/os/path.ms`: roots, normalization, resolution, basenames, joins and relative paths. The functions take the dialect as a `windows` flag.
*/
import (
	Bytes from "@std/bytes.ms",

	invalid_input from "@std/internal/errors.ms",
)

fn is_letter(text &String) Bool {
	code := text.scalar_at(0, -1)
	return (code >= 65 and code <= 90) or (code >= 97 and code <= 122)
}

// The path with every backslash read as a slash under Windows rules; POSIX text is
// unchanged.
export fn slash(windows Bool, text &String) String {
	if windows { return text.replace("\\", "/") }
	return text.clone()
}

// The path with slashes written as the dialect's separator.
export fn native(windows Bool, text &String) String {
	if windows { return text.replace("/", "\\") }
	return text.clone()
}

// Removes every trailing slash.
export fn trim_end_slashes(text &String) String {
	if not text.ends_with("/") { return text.clone() }
	if not text.ends_with("//") {
		return text.view(0, text.length() - 1).clone()
	}

	data := text.view_bytes()
	var end = data.length()
	while end > 0 and data[end - 1].to_int() == 47 { end -= 1 }
	return text_of(data, 0, end)
}

// Removes every leading slash.
fn trim_start_slashes(text &String) String {
	if not text.starts_with("/") { return text.clone() }
	if not text.starts_with("//") {
		return text.view(1, text.length()).clone()
	}

	data := text.view_bytes()
	var start UInt = 0
	count := data.length()
	while start < count and data[start].to_int() == 47 { start += 1 }
	return text_of(data, start, count)
}

// Whether a slash-normalized Windows path starts with a `//?/` or `//./` namespace
// prefix.
fn is_device(text &String) Bool {
	return text.starts_with("//?/") or text.starts_with("//./")
}

// The `//server/share` root of a slash-normalized UNC path, or empty when the text is
// not one.
fn unc_root(text &String) String {
	data := text.view_bytes()
	count := data.length()
	var start UInt = 2

	// A third leading separator makes the text a rooted path, not a UNC server.
	if start < count and data[start].to_int() == 47 { return "" }

	server_end := data.index_of_byte(47, start) or count
	if server_end == count { return "" }

	var share_start = server_end + 1
	while share_start < count and data[share_start].to_int() == 47 { share_start += 1 }
	if share_start >= count { return "" }

	share_end := data.index_of_byte(47, share_start) or count
	if share_end == count { return text.clone() }

	return text_of(data, 0, share_end + 1)
}

// A `//server//share/` root with its repeated separators collapsed to `//server/share`
// plus the trailing separator the root already had.
fn canonical_unc_root(root &String) String {
	parts := root.split("/").filter(part => not part.is_empty())
	joined := "//" + parts.join("/")
	if root.ends_with("/") { return joined + "/" }

	return joined
}

// A segment of the bytes being normalized, packed as `start * 2^32 + end`.
fn span(start, end UInt) UInt {
	return start * 4294967296 + end
}

fn span_start(packed UInt) UInt {
	return packed / 4294967296
}

fn span_end(packed UInt) UInt {
	return packed % 4294967296
}

// True when the segment is `..`.
fn span_is_parent(data &Bytes, packed UInt) Bool {
	start := span_start(packed)
	return (
		span_end(packed) - start == 2 and data[start].to_int() == 46
		and data[start + 1].to_int() == 46
	)
}

// The final extension of a basename that holds no slash: a leading dot alone and `..`
// have none.
export fn extension_of_base(base &String) String {
	dot := base.last_index_of(".")
	if dot == null { return "" }

	at := dot
	if at == 0 or base == ".." { return "" }

	return base.view(at, base.length()).clone()
}

// The text of bytes [start, end) of `data`.
export fn text_of(data &Bytes, start, end UInt) String {
	if start >= end { return "" }
	return data.view(start, end).decode_utf8() or ""
}

fn equal_fold(left, right &String) Bool {
	if left == right { return true }
	return lowercase_path(left) == lowercase_path(right)
}

// Path comparisons retain the original per-scalar lowercase mapping. Whole-string
// lowercasing makes a capital sigma contextual (Σ -> ς at word end), unlike that
// mapping (Σ -> σ).
fn lowercase_path(text &String) String {
	if text.contains("Σ") { return text.replace("Σ", "σ").lower() }
	return text.lower()
}

export fn resolve_in(windows Bool, base &String, parts &List[String]) String! {
	value := resolve_inner(windows, base, parts)
	if value != null { return ok(value) }

	return error(invalid_input())
}

export fn dirname_in(windows Bool, original &String) String {
	text := slash(windows, original)
	root := root_of(windows, text)
	trimmed := trim_end_slashes(text)
	at := trimmed.last_index_of("/")

	if at == null {
		if root.is_empty() { return "." }
		return original.view(0, root.length()).clone()
	}

	if (at) < root.length() {
		return original.view(0, root.length()).clone()
	}

	return original.view(0, at).clone()
}

fn same_text(windows Bool, left, right &String) Bool {
	if windows { return equal_fold(left, right) }
	return left == right
}

export fn namespaced_in(windows Bool, text &String) String {
	root := root_in(windows, text)
	if (
		not windows or not is_absolute_in(true, text) or root == "/"
		or text.starts_with("\\\\?\\") or text.starts_with("\\\\.\\")
	) {
		return text.clone()
	}

	resolved := resolve_inner(true, text, [])
	if resolved == null { return text.clone() }

	value := resolved
	if value.starts_with("\\\\") {
		return f"\\\\?\\UNC\\{value.view(2, value.length())}"
	}

	return f"\\\\?\\{value}"
}

export fn root_in(windows Bool, text &String) String {
	if not windows { return root_of(false, text) }
	return root_of(true, slash(true, text))
}

export fn is_absolute_in(windows Bool, text &String) Bool {
	root := root_in(windows, text)
	return root.ends_with("/") or (windows and root.starts_with("//"))
}

// The drive root of a slash-normalized Windows path (`C:` or `C:/`), or empty.
fn drive_root(text &String) String {
	if text.length() < 2 or not is_letter(text) or text.scalar_at(1, -1) != 58 {
		return ""
	}
	if text.length() > 2 and text.scalar_at(2, -1) == 47 {
		return text.view(0, 3).clone()
	}

	return text.view(0, 2).clone()
}

// Whether the text after a `//?/` or `//./` prefix leaves the prefix alone: `.`, `..`
// and nothing end the root at the prefix.
fn leaves_device_prefix(rest &String) Bool {
	if rest.is_empty() or rest == "." or rest == ".." { return true }
	return rest.starts_with("./") or rest.starts_with("../")
}

// The `//?/` or `//./` namespace prefix root: the first segment after the prefix
// belongs to the root, unless `leaves_device_prefix`.
fn device_root(text &String) String {
	if not is_device(text) { return "" }
	if leaves_device_prefix(text.view(4, text.length())) {
		return text.view(0, 4).clone()
	}

	return ""
}

// The root a Windows path has beyond a lone `/`: a drive, namespace prefix, or UNC
// share; empty when none.
fn windows_root(text &String) String {
	drive := drive_root(text)
	if drive != "" { return drive }

	device := device_root(text)
	if device != "" { return device }
	if text.starts_with("//") { return unc_root(text) }

	return ""
}

// The root of an already slash-normalized path: a Windows drive or UNC share, `/`, or
// empty.
export fn root_of(windows Bool, text &String) String {
	if windows {
		root := windows_root(text)
		if root != "" { return root }
	}

	if text.starts_with("/") { return "/" }

	return ""
}

// Whether the segment [start, end) of `data` is empty, `.` or `..`.
fn is_special_segment(data &Bytes, start, end UInt) Bool {
	size := end - start
	if size == 0 { return true }
	if size == 1 { return data[start].to_int() == 46 }

	return size == 2 and data[start].to_int() == 46 and data[start + 1].to_int() == 46
}

// A POSIX path that normalizing would leave unchanged: no empty, `.` or `..` segment
// and no trailing separator (the root alone is clean). One scan, so already-clean paths
// skip the span list and the rebuild.
fn is_clean(data &Bytes) Bool {
	count := data.length()
	if count == 1 {
		return data[0].to_int() == 47
	}

	var start UInt = if data[0].to_int() == 47 { 1 } else { 0 }

	while start <= count {
		end := data.index_of_byte(47, start) or count
		if is_special_segment(data, start, end) { return false }

		start = end + 1
	}

	return true
}

// Pushes the segment [start, end) onto the stack of kept segments: `.` and empty
// segments vanish, `..` removes the previous segment unless that is itself `..`, and a
// leading `..` survives only under a relative root.
fn push_segment(
	var stack &List[UInt], data &Bytes, start, end UInt, root_ends_slash Bool
) Void {
	size := end - start
	dot := size == 1 and data[start].to_int() == 46
	if size == 0 or dot { return }

	parent := (
		size == 2 and data[start].to_int() == 46 and data[start + 1].to_int() == 46
	)

	if not parent {
		stack.append(span(start, end))
		return
	}

	if not stack.is_empty() and not span_is_parent(data, stack[stack.length() - 1]) {
		stack.pop()
		return
	}

	if not root_ends_slash { stack.append(span(start, end)) }
}

// One pass over the bytes after the root: segments are spans into `data`, never copied
// until written.
fn segment_stack(data &Bytes, root_bytes UInt, root_ends_slash Bool) List[UInt] {
	count := data.length()
	var stack List[UInt] = []
	var start = root_bytes

	while start <= count {
		end := data.index_of_byte(47, start) or count
		push_segment(stack, data, start, end, root_ends_slash)
		start = end + 1
	}

	return stack
}

// Appends the kept segments, copied as views of valid text. Segments one separator
// apart in the input are one run of the input: copy a run at a time, not a segment and
// a separator at a time.
fn append_runs(var out &String, text &String, stack &List[UInt]) Void {
	var index UInt = 0
	var first_run = true

	while index < stack.length() {
		run_start := span_start(stack[index])
		var run_end = span_end(stack[index])
		index += 1

		while index < stack.length() and span_start(stack[index]) == run_end + 1 {
			run_end = span_end(stack[index])
			index += 1
		}

		if not first_run { out += "/" }
		first_run = false
		out += text.view(run_start, run_end)
	}
}

// The Windows-only fixes to a normalized path, then its native separators.
fn windows_normal(value, root &String, stack &List[UInt], data &Bytes) String {
	if root.length() == 2 and stack.is_empty() { return native(true, f"{root}.") }
	if not root.is_empty() or stack.is_empty() { return native(true, value) }

	// A relative first component shaped like a drive ("./C:") must not become a
	// drive-relative path once the leading "." is removed.
	first := stack[0]
	head := data.view(span_start(first), span_end(first)).decode_utf8() or ""
	if root_of(true, head) != "" { return native(true, f"./{value}") }

	return native(true, value)
}

fn is_unc_root(root &String) Bool {
	return root.starts_with("//") and not is_device(root)
}

// Whether a trailing separator of the input survives: unless the result already ends
// with one.
fn keeps_trailing_slash(text &String, stack &List[UInt], root_ends_slash Bool) Bool {
	return text.ends_with("/") and not (stack.is_empty() and root_ends_slash)
}

// The root as written to the result; a UNC root without a trailing separator gets one.
fn root_head(text, root &String, unc Bool) String {
	if unc and root.ends_with("/") { return canonical_unc_root(root) }
	if unc { return canonical_unc_root(root) + "/" }

	return text.view(0, root.length()).clone()
}

// `text` already reads backslashes as slashes under Windows rules.
fn normalize_core(windows Bool, text &String) String {
	if text.is_empty() { return "." }

	root := root_of(windows, text)
	unc := windows and is_unc_root(root)
	root_ends_slash := unc or root.ends_with("/")
	data := text.view_bytes()
	if not windows and is_clean(data) { return text.clone() }

	stack := segment_stack(data, root.length(), root_ends_slash)
	var out = root_head(text, root, unc)
	append_runs(out, text, stack)
	if root.is_empty() and stack.is_empty() { out += "." }
	if keeps_trailing_slash(text, stack, root_ends_slash) { out += "/" }
	if not windows { return out }

	return windows_normal(out, root, stack, data)
}

export fn normalize_in(windows Bool, raw &String) String {
	if windows {
		text := slash(true, raw)
		if is_device(text) and text.view(4, text.length()).starts_with("/") {
			return normalize_core(
				true,
				f"{text.view(0, 4)}{trim_start_slashes(text.view(4, text.length()))}"
			)
		}

		return normalize_core(true, text)
	}

	return normalize_core(false, raw)
}

// Resolves from the last component for Windows: absolute paths supersede earlier tails,
// while an earlier absolute path on the chosen drive supplies its base.
type WindowsResolve {
	device, tail String
	absolute Bool = false
}

// Folds one nonempty slash-normalized component in; true once the result is fixed.
fn var WindowsResolve.add(part &String) Bool {
	root := root_of(true, part)
	part_device := root.cut_suffix("/") or root.clone()

	if not part_device.is_empty() {
		if not self.device.is_empty() and not equal_fold(self.device, part_device) {
			return false
		}

		self.device = part_device.clone()
	}

	if not self.absolute {
		self.tail = f"{part.view(root.length(), part.length())}/{self.tail}"
		self.absolute = is_absolute_in(true, part)
	}

	return self.absolute and not self.device.is_empty()
}

fn resolve_windows(base &String, parts &List[String]) String? {
	var state = WindowsResolve(device: "", tail: "")
	var components = [base.clone()]
	components.extend(parts)

	var at = components.length()

	while at > 0 {
		at -= 1

		part := slash(true, components[at])
		if part.is_empty() { continue }
		if state.add(part) { break }
	}

	if not state.absolute { return null }

	return f"{state.device}/{state.tail}"
}

// Appends the nonempty `parts` from `start` to `anchor`, one separator apart.
fn append_tails(anchor &String, parts &List[String], start UInt) String {
	var out = ""
	out += anchor

	var separated = anchor.ends_with("/")

	for at in start..parts.length() {
		part := parts[at]
		if part.is_empty() { continue }

		if not separated { out += "/" }
		out += part
		separated = part.ends_with("/")
	}

	return out
}

// Only the last absolute part and its following tails survive resolution.
fn resolve_posix(base &String, parts &List[String]) String {
	var start = parts.length()
	var has_tail = false

	while start > 0 {
		part := parts[start - 1]
		if is_absolute_in(false, part) { break }

		if not part.is_empty() { has_tail = true }
		start -= 1
	}

	anchor := if start == 0 { base.clone() } else { parts[start - 1].clone() }
	if not has_tail { return anchor }

	return append_tails(anchor, parts, start)
}

fn has_nul(parts &List[String]) Bool {
	for part in parts {
		if part.contains("\u{0}") { return true }
	}
	return false
}

// Resolves `parts` against the absolute `base`; null when `base` is not absolute or any
// text holds NUL.
export fn resolve_inner(windows Bool, base &String, parts &List[String]) String? {
	if not is_absolute_in(windows, base) or base.contains("\u{0}") { return null }
	if has_nul(parts) { return null }

	if windows {
		value := resolve_windows(base, parts)
		if value == null { return null }

		normalized := normalize_in(true, value)
		if normalized == native(true, root_in(true, normalized)) { return normalized }

		stripped := normalized.cut_suffix("\\")
		if stripped != null { return stripped.clone() }

		return normalized
	}

	normalized := normalize_in(false, resolve_posix(base, parts))

	// POSIX: a trailing separator survives only on the root itself.
	if normalized.length() > 1 and normalized.ends_with("/") {
		return normalized.view(0, normalized.length() - 1).clone()
	}

	return normalized
}

// The length of a Windows drive prefix (`C:`) on a slash-normalized path, else 0.
fn drive_prefix(windows Bool, text &String) UInt {
	if not windows or text.length() < 2 { return 0 }
	if text.scalar_at(1, -1) != 58 or not is_letter(text) { return 0 }

	return 2
}

// The basename with `suffix` removed, for a nonempty `suffix` no longer than `raw`;
// null when the basename stays as it is.
fn strip_suffix(raw, suffix, base &String, prefix UInt) String? {
	if raw == suffix { return "" }
	if base.is_empty() {
		return raw.view(prefix, raw.length()).clone()
	}
	if suffix == base { return null }

	stripped := base.cut_suffix(suffix)
	if stripped == null { return null }

	return stripped.clone()
}

fn basename_inner(windows Bool, raw, suffix &String, strip Bool) String {
	text := slash(windows, raw)
	prefix := drive_prefix(windows, text)
	var base = trim_end_slashes(text.view(prefix, text.length()))
	at := base.last_index_of("/")
	if at != null {
		base = base.view(at + 1, base.length()).clone()
	}
	if not strip or suffix.is_empty() or suffix.length() > raw.length() {
		return base
	}

	stripped := strip_suffix(raw, suffix, base, prefix)
	if stripped != null { return stripped }

	return base
}

fn first_nonempty(items &List[String]) String {
	for part in items {
		if not part.is_empty() { return part.clone() }
	}
	return ""
}

// The nonempty parts joined by `/`.
fn join_nonempty(items &List[String]) String {
	var has_empty = false

	for part in items {
		if part.is_empty() {
			has_empty = true
			break
		}
	}

	// Without empty parts the joined text is one exact-size allocation.
	if not has_empty { return items.join("/") }

	var out = ""
	var count = 0

	for part in items {
		if part.is_empty() { continue }

		if count > 0 { out += "/" }
		out += part
		count += 1
	}

	return out
}

// Whether the first nonempty part is itself a UNC server path (`//server...`, not a
// third separator).
fn starts_with_unc_server(items &List[String]) Bool {
	first := slash(true, first_nonempty(items))
	return (
		first.length() > 2 and first.starts_with("//") and first.scalar_at(2, -1) != 47
	)
}

export fn join_in(windows Bool, items &List[String]) String {
	var joined = join_nonempty(items)

	// Windows text joined to a `//` start stays UNC only when the first part is a UNC
	// server path; otherwise it collapses to one leading separator.
	if (
		windows and slash(true, joined).starts_with("//")
		and not starts_with_unc_server(items)
	) {
		joined = f"/{trim_start_slashes(slash(true, joined))}"
	}
	return normalize_in(windows, joined)
}

// How many leading bytes of `path` the root `root` takes.
fn root_bytes_of(path, root &String) UInt {
	if path.starts_with(root) { return root.length() }
	return 0
}

// The byte offsets just past the leading components `base` and `target` share.
type SharedPrefix {
	base_at, target_at UInt
}

fn shared_prefix(windows Bool, base_rest, target_rest &String) SharedPrefix {
	base_data := base_rest.view_bytes()
	target_data := target_rest.view_bytes()
	base_count := base_rest.length()
	target_count := target_rest.length()
	var base_at UInt = 0
	var target_at UInt = 0

	while base_at < base_count and target_at < target_count {
		base_end := base_data.index_of_byte(47, base_at) or base_count
		target_end := target_data.index_of_byte(47, target_at) or target_count
		if not same_text(
			windows, base_rest.view(base_at, base_end),
			target_rest.view(target_at, target_end)
		) {
			break
		}

		base_at = base_end + 1
		target_at = target_end + 1
	}

	return SharedPrefix(base_at: base_at, target_at: target_at)
}

// How many components of `rest` start at or after byte `from`.
fn component_count(rest &String, from UInt) UInt {
	data := rest.view_bytes()
	count := rest.length()
	var climbs UInt = 0
	var scan = from

	while scan < count {
		climbs += 1
		scan = (data.index_of_byte(47, scan) or count) + 1
	}

	return climbs
}

// Climbs out of what is left of `base_rest` and descends into what is left of
// `target_rest`, after their shared leading components.
fn climb_and_descend(base_rest, target_rest &String, shared &SharedPrefix) String {
	climbs := component_count(base_rest, shared.base_at)
	var out = ""

	for step in 0..climbs {
		if step > 0 { out += "/" }
		out += ".."
	}

	if shared.target_at < target_rest.length() {
		if climbs > 0 { out += "/" }
		out += target_rest.view(shared.target_at, target_rest.length())
	}

	return out
}

export fn relative_in(windows Bool, base_arg, target_arg &String) String! {
	base_resolved := resolve_inner(windows, base_arg, [])
	target_resolved := resolve_inner(windows, target_arg, [])
	if (base_resolved == null) or (target_resolved == null) {
		return error(invalid_input())
	}

	base := slash(windows, base_resolved)
	target := slash(windows, target_resolved.clone())
	base_root := root_of(windows, base)
	target_root := root_of(windows, target)
	if not same_text(windows, base_root, target_root) { return ok(target_resolved) }

	// The components borrow `base` and `target` for the comparison; only the result
	// copies.
	base_rest := base.view(root_bytes_of(base, base_root), base.length())
	target_rest := target.view(root_bytes_of(target, target_root), target.length())
	shared := shared_prefix(windows, base_rest, target_rest)
	return ok(native(windows, climb_and_descend(base_rest, target_rest, shared)))
}

// The end of `data` after dropping slashes that trail the first `end` bytes.
export fn trim_slash_end(data &Bytes, end UInt) UInt {
	var at = end
	while at > 0 and data[at - 1].to_int() == 47 { at -= 1 }
	return at
}

export fn basename_in(windows Bool, raw &String) String {
	return basename_inner(windows, raw, "", false)
}

export fn basename_without_in(windows Bool, raw, suffix &String) String {
	return basename_inner(windows, raw, suffix, true)
}
