// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// Completion inside an `import` declaration: module paths in the string, and the
// exported names of the module elsewhere.
import (
	GlobOptions, glob, list, read_file from "@std/os/fs.ms",
	path as lexical_path from "@std/os/path.ms",
	working_directory from "@std/os/process.ms",

	Item,
	completion_item,
	is_word,
	item_order,
	name_matches from "./completion_item.ms",
	is_exported from "./navigation.ms",
	encode from "./protocol.ms",
	Position, line_starts, offset_at, range_between from "./text.ms",
	project_root from "./workspace.ms",
	is_prelude_type_name from "@hir/resolve_prelude.ms",
	find_enclosing_manifest, load_manifest from "@project/manifest.ms",
	find_stdlib_root from "@project/stdlib.ms",
	NK_CONST_DECL,
	NK_ENUM_DECL,
	NK_EXTERN_TYPE,
	NK_FN_DECL,
	NK_INTERFACE_DECL,
	NK_TYPE_ALIAS,
	NK_TYPE_DECL from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
)

KIND_FUNCTION Int := 3
KIND_TYPE Int := 7
KIND_MODULE Int := 17
KIND_CONSTANT Int := 21

// One exported name of a module.
type Export {
	name String
	kind Int
}

// A bundled module: the path it is imported by and its text.
type Bundled {
	path, text String
}

// The `import` declaration the cursor is in: whether it is a parenthesized group.
type Site {
	grouped Bool
}

fn is_type_tag(tag UInt8) Bool {
	return (
		tag == NK_TYPE_DECL or tag == NK_ENUM_DECL or tag == NK_INTERFACE_DECL
		or tag == NK_TYPE_ALIAS or tag == NK_EXTERN_TYPE
	)
}

// The exported, non-method names of module `text`, without the prelude types a bundled
// module declares for every program.
fn exports_of(text &String, prelude_module Bool) List[Export] {
	ast := parse(0, text)
	var out = List[Export]()

	for decl in ast.decls {
		tag := ast.tag(decl)
		if ast.lhs(decl) == 0 or not is_exported(text, ast.span(decl).start.to_int()) {
			continue
		}

		is_type := is_type_tag(tag)
		if not is_type and tag != NK_FN_DECL and tag != NK_CONST_DECL { continue }

		name := ast.strings.get(ast.lhs(decl)).clone()
		if prelude_module and is_prelude_type_name(name) { continue }
		if name.starts_with("__") { continue }

		kind := if is_type {
			KIND_TYPE
		} else if tag == NK_CONST_DECL {
			KIND_CONSTANT
		} else {
			KIND_FUNCTION
		}
		out.append(Export(name: name, kind: kind))
	}

	return out
}

fn is_prelude_file(path &String) Bool {
	return path == "@std/core.ms" or path == "@std/collections/collections.ms"
}

// The public bundled modules: not the internal ones.
fn bundled_modules() List[Bundled] {
	var out = List[Bundled]()
	root := find_stdlib_root(working_directory().get_or("."))
	if root == null { return out }

	found := glob(root, GlobOptions(patterns: ["**/*.ms"]))
	if found.is_error() { return out }

	for entry in found.get() {
		rel := entry.path.clone()
		if rel.starts_with("internal/") { continue }

		raw := read_file(f"{root}/{rel}").wait()
		if raw.is_error() { continue }

		text := raw.get().decode_utf8()
		if text == null { continue }

		name := if rel.starts_with("core/") {
			rel.slice(5, rel.length()).clone()
		} else {
			rel
		}
		out.append(Bundled(path: f"@std/{name}", text: text.clone()))
	}

	out.sort(
		(
			a, b
		) => if a.path < b.path { -1 } else if a.path > b.path { 1 } else { 0 }
	)
	return out
}

fn text_between(
	source &String, a, b Int
) String => source.slice(a.to_uint64_wrapping(), b.to_uint64_wrapping()).clone()

// The offset where the line holding `at` starts.
fn line_start(source &String, at Int) Int {
	bytes := source.view_bytes()
	var i = at
	while i > 0 and bytes.get((i - 1).to_uint64_wrapping()) != 10 { i -= 1 }
	return i
}

// The offset where the line holding `at` ends.
fn line_end(source &String, at Int) Int {
	bytes := source.view_bytes()
	var i = at
	while (
		i < bytes.length().to_int_wrapping() and bytes.get(i.to_uint64_wrapping()) != 10
	) {
		i += 1
	}
	return i
}

fn starts_import(line &String) Bool {
	t := line.trim()
	return t == "import" or t.starts_with("import ") or t.starts_with("import(")
}

fn opens_group(line &String) Bool {
	rest := line.trim().slice(6, line.trim().length()).trim()
	return rest.starts_with("(") and not rest.contains(")")
}

// Whether the line begins something that cannot be inside an import group.
fn leaves_group(line &String) Bool {
	t := line.trim()
	if t.starts_with(")") { return true }

	for word in [
		"fn ", "type ", "enum ", "interface ", "export ", "extern ", "test ", "bench "
	] {
		if t.starts_with(word) { return true }
	}
	return false
}

// The import declaration holding `offset`, or `null`.
fn import_site(source &String, offset Int) Site? {
	here := line_start(source, offset)
	line := source.slice(
		here.to_uint64_wrapping(), line_end(source, offset).to_uint64_wrapping()
	)

	if starts_import(line) {
		before := source.slice(here.to_uint64_wrapping(), offset.to_uint64_wrapping())
		grouped := starts_import(before) and opens_group(before)
		return Site(grouped: grouped)
	}

	var at = here

	while at > 0 {
		before := line_start(source, at - 1)
		above := source.slice(
			before.to_uint64_wrapping(), (at - 1).to_uint64_wrapping()
		)

		if starts_import(above) {
			if opens_group(above) { return Site(grouped: true) }
			return null
		}

		if leaves_group(above) { return null }

		at = before
	}

	return null
}

// The text of the quote-delimited path being written at `offset` on its line, or `null`
// when the cursor is not inside a string.
fn path_start(source &String, offset Int) Int? {
	here := line_start(source, offset)
	bytes := source.view_bytes()
	var open Int? = null
	for i in here..offset {
		if bytes.get(i.to_uint64_wrapping()) == 34 {
			open = if open == null { i + 1 } else { null }
		}
	}
	return open
}

fn path_item(path &String) Item {
	return Item(
		label: path.clone(), detail: path.clone(), documentation: "",
		sort: path.clone(), insert: path.clone(), kind: KIND_MODULE, format: 1
	)
}

fn bundled_paths(prefix &String) List[Item] {
	var out = List[Item]()

	for module in bundled_modules() {
		if not module.path.starts_with(prefix) { continue }
		if exports_of(module.text, is_prelude_file(module.path)).is_empty() {
			continue
		}

		out.append(path_item(module.path))
	}

	return out
}

// The `.ms` files and directories of `dir` whose path, written after `shown`, starts
// with `prefix`.
fn directory_items(dir, root, shown, prefix &String) List[Item] {
	var out = List[Item]()
	if not lexical_path(dir).normalize().text.starts_with(root) { return out }

	found := list(lexical_path(dir).normalize().text)
	if found.is_error() { return out }

	for entry in found.get() {
		full := f"{shown}{entry.name}"
		if not full.starts_with(prefix) { continue }

		if entry.directory {
			out.append(path_item(f"{full}/"))
		} else if entry.name.ends_with(".ms") {
			out.append(path_item(full))
		}
	}

	return out
}

// The module paths that start with `prefix`.
fn path_items(path, prefix &String) List[Item] {
	var out = bundled_paths(prefix)
	dir := lexical_path(path).dirname().text
	slash := (prefix.last_index_of("/") or 18446744073709551615).to_int_wrapping()
	shown := if slash < 0 {
		""
	} else {
		prefix.slice(0, (slash + 1).to_uint64_wrapping()).clone()
	}
	relative := prefix.starts_with("./") or prefix.starts_with("../")
	manifest := find_enclosing_manifest(dir)

	if manifest != null {
		loaded := load_manifest(manifest)
		if loaded.is_ok() {
			for dep in loaded.get().deps.entries() {
				if dep.key.starts_with(prefix) {
					out.append(path_item(dep.key))
				}
			}
		}
	}

	if slash >= 0 and relative {
		out.extend(directory_items(
			lexical_path(dir.clone()).join([shown.clone()]).text, project_root(dir),
			shown, prefix
		))
	}
	out.sort(item_order)
	return out
}

// The module path of the `from "..."` after `from` on the same line, or `null`.
fn following_path(source &String, at Int) String? {
	rest := source.slice(
		at.to_uint64_wrapping(), line_end(source, at).to_uint64_wrapping()
	)
	parts := rest.split_once("from \"")
	if parts == null { return null }

	close := parts.after.index_of("\"")
	if close == null { return null }

	return parts.after.slice(0, close).clone()
}

// The names an import declaration already lists, except the word under the cursor.
fn imported_names(source &String, offset, start, end Int, grouped Bool) Set[String] {
	var out = Set[String]()
	var from = line_start(source, offset)

	if grouped {
		var at = from

		while at > 0 {
			before := line_start(source, at - 1)

			if starts_import(
				source.slice(
					before.to_uint64_wrapping(), (at - 1).to_uint64_wrapping()
				)
			) {
				from = before
				break
			}

			at = before
		}
	}

	var to = line_end(source, offset)

	if grouped {
		close := source.slice(
			offset.to_uint64_wrapping(), source.length()
		).index_of(")")
		if close != null { to = offset + close.to_int_wrapping() }
	}

	bytes := source.view_bytes()
	var i = from
	var in_string = false

	while i < to {
		b := bytes.get(i.to_uint64_wrapping())
		if b == 34 { in_string = not in_string }

		if in_string or not is_word(b) {
			i += 1
			continue
		}

		var j = i
		while j < to and is_word(bytes.get(j.to_uint64_wrapping())) { j += 1 }

		word := source.slice(i.to_uint64_wrapping(), j.to_uint64_wrapping())
		if word != "import" and word != "from" and (j <= start or i >= end) {
			out.add(word.clone())
		}
		i = j
	}

	return out
}

fn name_item(name &String, kind Int, path, insert &String) Item {
	return Item(
		label: name.clone(), detail: path.clone(), documentation: "",
		sort: name.clone(), insert: insert.clone(), kind: kind, format: 1
	)
}

// The exports of the module `text` (imported as `path`) that match `prefix` and are not
// listed yet.
fn export_items(
	text, path, prefix &String, prelude_module, known, with_from Bool,
	imported &Set[String]
) List[Item] {
	var out = List[Item]()

	for item in exports_of(text, prelude_module) {
		if imported.contains(item.name) or not name_matches(item.name, prefix) {
			continue
		}

		insert := if with_from { f"{item.name} from \"{path}\"" } else { item.name.clone() }
		out.append(name_item(
			item.name, if known { item.kind } else { KIND_TYPE }, path, insert
		))
	}

	return out
}

// The text of the module a relative or dependency `spec` names, read from the open
// documents before the disk.
fn module_text(path, spec &String, overlay &Map[String, String]) String? {
	var file String? = null

	if spec.starts_with(".") {
		file = lexical_path(
			lexical_path(lexical_path(path).dirname().text).join(
				[spec.clone()]
			).text
		).normalize().text
	} else if spec.starts_with("@") {
		manifest := find_enclosing_manifest(lexical_path(path).dirname().text)
		if manifest == null { return null }

		loaded := load_manifest(manifest)
		if loaded.is_error() { return null }

		slash := (spec.index_of("/") or 18446744073709551615).to_int_wrapping()
		name := if slash < 0 {
			spec.clone()
		} else {
			spec.slice(0, slash.to_uint64_wrapping()).clone()
		}
		root := loaded.get().deps.get(name)
		if root == null { return null }

		rest := if slash < 0 {
			""
		} else {
			spec.slice((slash + 1).to_uint64_wrapping(), spec.length()).clone()
		}
		file = lexical_path(lexical_path(root.clone()).join([rest]).text).normalize().text
	}

	if file == null { return null }

	open := overlay.get(file or "")
	if open != null { return open.clone() }

	raw := read_file(file or "").wait()
	if raw.is_error() { return null }

	return raw.get().decode_utf8()
}

fn module_items(
	path, spec, prefix &String, overlay &Map[String, String], imported &Set[String]
) List[Item] {
	if spec.starts_with("@std/") {
		for module in bundled_modules() {
			if module.path != spec { continue }
			return export_items(
				module.text, spec, prefix, is_prelude_file(spec), true, false, imported
			)
		}

		return []
	}

	text := module_text(path, spec, overlay)
	if text == null { return [] }

	return export_items(text, spec, prefix, false, true, false, imported)
}

// The items of an import declaration at `position` of the document at `path`, or `null`
// when the cursor is not inside one.
export fn import_completion(
	path, source &String, overlay &Map[String, String], position &Position
) String? {
	offset := offset_at(source, position, false)
	if offset == null { return null }

	site := import_site(source, offset)
	if site == null { return null }

	opened := path_start(source, offset)

	if opened != null {
		var close = offset
		bytes := source.view_bytes()
		while (
			close < bytes.length().to_int_wrapping()
			and bytes.get(close.to_uint64_wrapping()) != 34
			and bytes.get(close.to_uint64_wrapping()) != 10
		) {
			close += 1
		}

		items := path_items(
			path, source.slice(opened.to_uint64_wrapping(), offset.to_uint64_wrapping())
		)
		range := range_between(source, line_starts(source), opened, close)
		return encode(items.map(i => completion_item(i, range.clone())))
	}

	bytes := source.view_bytes()
	var start = offset
	while start > 0 and is_word(bytes.get((start - 1).to_uint64_wrapping())) {
		start -= 1
	}

	var end = offset
	while (
		end < bytes.length().to_int_wrapping()
		and is_word(bytes.get(end.to_uint64_wrapping()))
	) {
		end += 1
	}

	prefix := source.slice(start.to_uint64_wrapping(), offset.to_uint64_wrapping())
	imported := imported_names(source, offset, start, end, site.grouped)
	spec := following_path(source, end)
	var items = List[Item]()

	if spec != null {
		items = module_items(path, spec, prefix, overlay, imported)
	} else {
		for module in bundled_modules() {
			items.extend(export_items(
				module.text, module.path, prefix, is_prelude_file(module.path), false,
				not site.grouped, imported
			))
		}
	}

	items.sort(item_order)

	range := range_between(source, line_starts(source), start, end)
	return encode(items.map(i => completion_item(i, range.clone())))
}
