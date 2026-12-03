// The pages `ms search` prints from the standard-library snapshot: the module index,
// one module, one declaration or one member, within a size budget
// (src/tooling/guide_pages.c).
import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	ApiDecl, ApiModule from "./guide.ms",
	one_spaced from "./search_text.ms",
)

PAGE_BUDGET Int := 3500
LINE_WIDTH Int := 150
MODULE_LINES Int := 45
INDEX_BUDGET Int := 3400

// ---- text helpers ----

export fn short_name(path String) String {
	var rest = path.clone()
	if rest.starts_with("@std/") {
		rest = rest.slice(5, rest.length())
	}
	if rest.ends_with(".ms") {
		rest = rest.slice(0, rest.length() - 3)
	}

	cut := rest.last_index_of("/")
	if cut == null { return rest }

	return rest.slice(cut + 1, rest.length())
}

fn package_name(path String) String {
	var rest = path.clone()
	if rest.starts_with("@std/") {
		rest = rest.slice(5, rest.length())
	}
	if rest.ends_with(".ms") { rest = rest.slice(0, rest.length() - 3) }
	return rest
}

// Drops a generic parameter list: `group_by[K Hashable]` becomes `group_by`.
fn bare(name String) String {
	cut := name.index_of("[")
	if cut == null { return name.clone() }

	return name.slice(0, cut)
}

fn std_path(module, name String) String => f"{short_name(module)}.{bare(name)}"

// The first `count` Unicode scalars of `text`.
fn scalar_prefix(text String, count Int) String {
	var out = ""
	var seen = 0

	for ch in text.chars() {
		if seen >= count { break }

		out += ch
		seen += 1
	}

	return out
}

fn is_blank_byte(b UInt8) Bool => b == 32 or b == 9 or b == 10 or b == 13

fn trimmed(text String) String {
	bytes := text.view_bytes()
	var from = 0
	var to = bytes.length()
	while from < to and is_blank_byte(bytes[from]) {
		from += 1
	}
	while to > from and is_blank_byte(bytes[to - 1]) {
		to -= 1
	}
	return text.slice(from, to)
}

// The first non-empty line of a doc, cut at a word boundary.
export fn first_line(doc String, limit Int) String {
	for raw in doc.split("\n") {
		line := one_spaced(raw)
		if line.is_empty() { continue }

		chars := line.scalar_length()
		if chars <= limit { return line }

		head := scalar_prefix(line, limit - 1)
		var cut = -1
		headb := head.view_bytes()

		for i in 0..headb.length() {
			if headb[headb.length() - 1 - i] == 32 {
				cut = headb.length() - 1 - i
				break
			}
		}

		if cut < limit / 2 { cut = limit - 1 }

		take := if cut < chars { cut } else { chars }
		return scalar_prefix(line, take) + "…"
	}

	return ""
}

// Collapses a signature to one line of at most `limit` characters.
fn one_line(text String, limit Int) String {
	var joined = one_spaced(text)
	if joined.ends_with(":") {
		joined = joined.slice(0, joined.length() - 1)
	}
	joined = trimmed(joined)
	if joined.scalar_length() > limit { return scalar_prefix(joined, limit - 1) + "…" }

	return joined
}

// Limits a full doc to `limit` bytes without cutting a character.
fn cap_doc(doc String, limit Int) String {
	text := trimmed(doc)
	if text.length() <= limit { return text }

	var chars = text.scalar_length()
	var bytes = text.length()

	while bytes > limit {
		chars = if chars > 20 { chars - 20 } else { 0 }
		bytes = scalar_prefix(text, chars).length()
	}

	return scalar_prefix(text, chars) + "…"
}

// The text with lines beyond `limit` replaced by `...`.
fn clip_lines(text String, limit Int) String {
	lines := text.split("\n")
	if lines.length() <= limit { return text.clone() }

	return lines.take(limit).join("\n") + "\n..."
}

fn trim_newlines_end(text String) String {
	var to = text.length()
	bytes := text.view_bytes()
	while to > 0 and bytes[to - 1] == 10 {
		to -= 1
	}
	return text.slice(0, to)
}

// Appends `bytes` with every invalid UTF-8 sequence replaced by U+FFFD.
fn append_lossy(var out BytesBuilder, s Bytes) Void {
	var i = 0
	count := s.length()

	while i < count {
		c := s[i]
		need := if c < 128 {
			1
		} else if c >= 194 and c <= 223 {
			2
		} else if c >= 224 and c <= 239 {
			3
		} else if c >= 240 and c <= 244 {
			4
		} else {
			0
		}

		if need == 0 {
			out.append(239)
			out.append(191)
			out.append(189)
			i += 1
			continue
		}

		var k = 1
		while k < need and i + k < count and s[i + k] / 64 == 2 {
			k += 1
		}

		if k < need {
			out.append(239)
			out.append(191)
			out.append(189)
			i += k
			continue
		}

		for j in 0..need {
			out.append(s[i + j])
		}
		i += need
	}
}

// Keeps the head and tail of long text, where errors and summaries usually sit.
fn clip_text(s String, limit Int) String {
	bytes := s.view_bytes()
	if bytes.length() <= limit { return s.clone() }

	room := if limit > 48 { limit - 48 } else { 0 }
	head := room * 2 / 3
	tail := room / 3
	var out = BytesBuilder()
	append_lossy(out, bytes.slice(0, head).get())

	omitted := bytes.length() - head - tail
	out.append_bytes(f"\n[... {omitted} bytes omitted ...]\n".to_bytes())
	append_lossy(out, bytes.slice(bytes.length() - tail, bytes.length()).get())
	return out.build().into_string() or ""
}

// ---- the index and pages ----

fn pad_to(text String, width Int) String {
	pad := width - text.scalar_length()
	return if pad > 0 { text + " ".repeat(pad) } else { text.clone() }
}

fn index_lines(modules List[ApiModule], width Int) String {
	var out = ""

	for m in modules {
		var line = pad_to(short_name(m.path), 12)
		var shown = 0

		for d in m.decls {
			if line.length() + 2 + d.name.length() > width and shown > 0 { break }

			line += " " + d.name + ","
			shown += 1
		}

		if line.ends_with(",") {
			line = line.slice(0, line.length() - 1)
		}

		rest := m.decls.length() - shown
		if rest > 0 { line += f" +{rest}" }
		out += line + "\n"
	}

	return out
}

// `ms search` with no words: every module with a few of its names.
export fn guide_index(modules List[ApiModule]) String {
	header := "Standard modules (prelude needs no import).\n`ms search <module>` lists one, `ms search <module>.<Name>` shows a declaration, `ms search <words>` searches.\n\n"
	var width = 84

	while true {
		body := index_lines(modules, width)
		if header.length() + body.length() <= INDEX_BUDGET or width <= 24 {
			return header + body
		}

		width -= 4
	}
}

fn import_line(m ApiModule) String {
	if m.path == "prelude" { return "available in every module; no import" }
	return f"import Name from \"{m.path}\""
}

fn module_page(m ApiModule) String {
	var out = f"{m.path}: {import_line(m)}\n"

	for i in 0..m.decls.length() {
		d := m.decls[i]

		if i == MODULE_LINES {
			out += f"... {m.decls.length() - MODULE_LINES} more; narrow with `ms search <words>`\n"
			break
		}

		if d.kind == "fn" and not d.declaration.is_empty() {
			out += one_line(d.declaration, LINE_WIDTH) + "\n"
			continue
		}

		out += if d.opaque { "opaque " } else { "" }
		out += f"{d.kind} {bare(d.name)}"

		doc := first_line(d.doc, 90)
		if not doc.is_empty() { out += f" // {doc}" }
		out += "\n"
	}

	out += f"Details: ms search {short_name(m.path)}.<Name>\n"
	return clip_text(out, PAGE_BUDGET)
}

fn declaration_page(m ApiModule, d ApiDecl) String {
	var out = if d.opaque { "opaque " } else { "" }
	out += f"{d.kind} {d.name} ({m.path})\n"
	if m.path != "prelude" { out += f"import {bare(d.name)} from \"{m.path}\"\n" }

	doc := cap_doc(d.doc, 500)
	if not doc.is_empty() { out += doc + "\n" }

	if d.members.is_empty() {
		if not d.declaration.is_empty() {
			out += clip_lines(trim_newlines_end(d.declaration), 12) + "\n"
		}
		return clip_text(out, PAGE_BUDGET)
	}

	out += f"members ({d.members.length()}):\n"

	for i in 0..d.members.length() {
		line := f"  {one_line(d.members[i].signature, LINE_WIDTH)}\n"

		if out.length() + line.length() > PAGE_BUDGET - 160 {
			out += f"  ... {d.members.length() - i} more; use `ms search {short_name(m.path)}.{bare(d.name)}.<member>`\n"
			break
		}

		out += line
	}

	out += f"Details: ms search {short_name(m.path)}.{bare(d.name)}.<member>\n"
	return out
}

// The page of a member, or the reason there is none.
type MemberPage {
	page, error String = ""
}

fn member_page(m ApiModule, d ApiDecl, name String) MemberPage {
	var out = ""
	var count = 0

	for member in d.members {
		if bare(member.name) != name { continue }

		count += 1
		if count > 3 { break }

		out += f"{d.name}.{member.name} ({m.path})\n{clip_lines(trim_newlines_end(member.signature), 6)}\n"

		doc := cap_doc(member.doc, 800)
		if not doc.is_empty() { out += doc + "\n" }
	}

	if count == 0 {
		return MemberPage(
			"",
			f"{d.name} has no member \"{name}\"; see `ms search {short_name(m.path)}.{bare(d.name)}`",
		)
	}

	return MemberPage(clip_text(out, PAGE_BUDGET), "")
}

// The dot-separated parts of a path, at most three; a leading `@std/` and `.ms` are
// accepted.
fn split_path(raw String) List[String] {
	var path = trimmed(raw)

	if path.starts_with("@std/") {
		path = path.slice(5, path.length())

		at := path.index_of(".ms")

		// `data/json.ms.parse` reads as `data/json.parse`
		if at != null {
			path = path.slice(0, at) + path.slice(at + 3, path.length())
		}
	}

	var parts = List[String]()
	var from = 0
	var i = 0
	count := path.length()
	bytes := path.view_bytes()

	while i <= count {
		if i == count or (bytes[i] == 46 and parts.length() < 2) {
			parts.append(path.slice(from, i))
			from = i + 1
		}

		i += 1
	}

	return parts
}

fn find_module(modules List[ApiModule], name String) Int {
	for i in 0..modules.length() {
		if short_name(modules[i].path) == name or package_name(modules[i].path) == name {
			return i
		}
	}
	return -1
}

// The result of looking a path up: its page, or the reason it names nothing.
export type GuidePage {
	found Bool
	text String
}

// The page of a module (`json`), a declaration (`json.parse`) or a member
// (`prelude.List.sorted`).
export fn guide_page(modules List[ApiModule], path String) GuidePage {
	parts := split_path(path)
	at := find_module(modules, parts[0])

	if at < 0 {
		names := modules.map(m => short_name(m.path)).join(", ")
		return GuidePage(false, f"no standard module \"{parts[0]}\"; modules: {names}")
	}

	module := modules[at]
	if parts.length() == 1 { return GuidePage(true, module_page(module)) }

	var found = -1

	for i in 0..module.decls.length() {
		if bare(module.decls[i].name) == parts[1] {
			found = i
			break
		}
	}

	if found < 0 {
		short := short_name(module.path)
		return GuidePage(
			false,
			f"{short} has no declaration \"{parts[1]}\"; see `ms search {short}` (or `ms search {parts[1]}`)",
		)
	}

	decl := module.decls[found]
	if parts.length() == 2 { return GuidePage(true, declaration_page(module, decl)) }

	member := member_page(module, decl, parts[2])
	if not member.error.is_empty() { return GuidePage(false, member.error) }

	return GuidePage(true, member.page)
}
