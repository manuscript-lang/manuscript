// The data of the interactive page of `ms map --format html`: the fact model as compact
// JSON that the page script reads (src/tooling/html.c). Files are interned, entities
// are arrays that refer to each other by index, and flows are arrays of `[kind, label,
// callee, children, line]`. The JSON is escaped for a script element, so no program
// text can close it.
import (
	JsonValue from "@std/data/json.ms",

	json_compact from "./json_out.ms",
	MapFact, MapModel, MapSlot from "./map_facts.ms",
	is_own from "./map_world.ms",
	review_gist from "./report_text.ms",
	Finding, TouchedFile, effect_words, review_cause from "./review.ms",
	ViewNode from "./view_tree.ms",
)

LABEL_CAP Int := 100

// The type the checker found for the identifier at a position: the file, the zero-based
// line, the column and length in UTF-16 units, and the type shown.
export type TypeHint {
	file, ty String
	line, col, len Int = 0
}

// The page's source text of each project file, by project-relative path.
export type PageSource {
	path, text String
}

fn num(n Int) JsonValue => JsonValue.NumberValue(f"{n}")

fn text(s String) JsonValue => JsonValue.StringValue(s.clone())

fn list(items List[JsonValue]) JsonValue => JsonValue.ArrayValue(items.clone())

fn texts(items List[String]) JsonValue => list(items.map(s => text(s)))

fn flag(b Bool) JsonValue => num(if b { 1 } else { 0 })

fn object(keys List[String], values List[JsonValue]) JsonValue {
	var members = Map[String, JsonValue]()
	for i in 0..keys.length() {
		members.add(keys[i].clone(), values[i].clone())
	}
	return JsonValue.ObjectValue(members)
}

// The page's index of the files, the entities and what refers to them.
type Index {
	files List[String] = []
	keys Map[String, Int] = Map[String, Int]()
}

// Every file of a fact or import is in `ix.files` (`page_index` builds it from them),
// so a miss is a bug in the page data, not a default to hide.
fn file_index(ix Index, file String) Int! {
	at := ix.files.find_index(f => f == file)
	if at == null {
		return error(Error(f"map html: {file} is not in the page's file table"))
	}

	return ok(at)
}

// The page's reference to an entity: its index, or -1 for a name that is not one of the
// map's entities (a standard-library or external callee), which the page reads as no
// link.
fn entity_ref(ix Index, key String) Int {
	at := ix.keys.get(key)
	if at == null { return -1 }

	return at
}

fn indices(ix Index, keys List[String]) JsonValue {
	return list(
		keys.filter(
			k => ix.keys.contains(k)
		).map(k => entity_ref(ix, k)).map(n => num(n))
	)
}

// How a parameter is passed: `var`, or the checker's mode with `hold` shown as
// `borrow`.
fn passing_mode(s MapSlot) String {
	if s.mutating { return "var" }
	return if s.mode == "hold" { "borrow" } else { s.mode.clone() }
}

fn slot_json(ix Index, s MapSlot, parameter Bool) JsonValue {
	var out = [text(s.name), text(s.ty), flag(s.mutating), indices(ix, s.refs)]
	if parameter { out.append(text(passing_mode(s))) }
	return list(out)
}

// The first `LABEL_CAP` characters of `label`.
fn capped(label String) String {
	chars := label.chars()
	if chars.length() <= LABEL_CAP { return label.clone() }

	return chars.slice(0, LABEL_CAP).get().join("")
}

fn flow_json(ix Index, nodes List[ViewNode]) JsonValue {
	return list(
		nodes.map(
			n => list(
				[
					text(n.kind),
					text(capped(n.label)),
					num(entity_ref(ix, n.reference)),
					flow_json(ix, n.kids),
					num(n.line),
				]
			)
		)
	)
}

fn entity_json(model MapModel, ix Index, f MapFact) JsonValue! {
	file := file_index(ix, f.file)?
	callable := f.kind == "fn" or f.kind == "method"
	result := if f.has_result {
		list(
			[
				text(f.result.ty),
				indices(ix, f.result.refs),
				text(if f.result_borrow { "borrow" } else { "owned" }),
			]
		)
	} else {
		num(0)
	}
	return ok(
		list(
			[
				num(file),
				text(f.kind),
				text(f.name),
				num(f.line),
				flag(f.exported),
				texts(f.effects),
				text(f.error),
				num(f.scopes),
				indices(ix, f.calls),
				texts(f.external),
				list(f.slots.map(s => slot_json(ix, s, callable))),
				result,
				flow_json(ix, f.flow),
				num(f.line),
				num(f.last),
				text(f.name),
				texts(f.effects.filter(e => is_own(model, f, e))),
			]
		)
	)
}

// `file#kind#name` of a standard function as code that imports it writes it: `fs.read_file`.
fn readable_id(id String) String {
	first := id.index_of("#")
	if first == null or first == 0 { return id.clone() }

	rest := id.slice(first + 1, id.length())
	second := rest.index_of("#")
	if second == null or second == 0 or second + 1 >= rest.length() { return id.clone() }

	var file = id.slice(0, first).clone()
	if file.ends_with("+source") {
		file = file.slice(0, file.length() - 7).clone()
	}

	slash := file.last_index_of("/")
	if slash != null {
		file = file.slice(slash + 1, file.length()).clone()
	}
	if file.ends_with(".ms") {
		file = file.slice(0, file.length() - 3).clone()
	}
	return f"{file}.{rest.slice(second + 1, rest.length())}"
}

fn source_of(sources List[PageSource], file String) String {
	for s in sources {
		if s.path == file { return s.text.clone() }
	}
	return ""
}

fn hint_row(a, b List[Int]) Bool {
	for i in 0..5 {
		if a[i] != b[i] { return a[i] < b[i] }
	}
	return false
}

// `[type table, [file index, line, column, length, type index, ...]]`, rows in source
// order.
fn hints_json(ix Index, hints List[TypeHint]) JsonValue {
	var table = List[String]()
	var rows = List[List[Int]]()

	for hint in hints {
		if rows.length() >= HINT_CAP { break }

		file := ix.files.find_index(f => f == hint.file)
		if file == null { continue }

		found := table.find_index(t => t == hint.ty)
		var at = table.length()

		if found != null {
			at = found
		} else {
			table.append(hint.ty.clone())
		}

		rows.append([file, hint.line, hint.col, hint.len, at])
	}

	rows.sort(
		(
			a,
			b,
		) => if hint_row(a, b) { -1 } else if hint_row(b, a) { 1 } else { 0 }
	)
	return list([texts(table), list(rows.flat_map(r => r.clone()).map(n => num(n)))])
}

HINT_CAP Int := 200000

// The index of the finding that caused finding `i`, or -1 for none, as the page reads
// it.
fn cause_ref(changes List[Finding], i Int) Int {
	cause := review_cause(changes, i)
	if cause == null { return -1 }

	return cause
}

fn findings_json(ix Index, changes List[Finding]) JsonValue {
	return list(
		(0..changes.length()).map(
			i => list(
				[
					num(entity_ref(ix, changes[i].id)),
					text(changes[i].entity),
					text(changes[i].tier),
					texts(changes[i].said),
					num(changes[i].reach),
					texts(changes[i].changes),
					num(cause_ref(changes, i)),
				]
			)
		)
	)
}

fn touched_json(ix Index, touched List[TouchedFile]) List[JsonValue] {
	var lines = List[JsonValue]()
	var hunks = List[JsonValue]()

	for t in touched {
		file := ix.files.find_index(f => f == t.file)
		if file == null { continue }

		var row = [num(file)]
		row.extend(t.lines.map(l => num(l)))
		lines.append(list(row))
		hunks.append(
			list(
				[
					num(file),
					list(t.added.map(l => num(l))),
					list(
						t.removed.map(
							r => list(
								[
									num(r.at),
									text(r.text),
								]
							)
						)
					),
				]
			)
		)
	}

	return [list(lines), list(hunks)]
}

fn page_index(model MapModel) Index {
	var ix = Index()
	for f in model.facts {
		if not ix.files.contains(f.file) {
			ix.files.append(f.file.clone())
		}
	}
	for m in model.imports {
		if not ix.files.contains(m.file) {
			ix.files.append(m.file.clone())
		}
	}
	for i in 0..model.facts.length() {
		ix.keys.add(model.facts[i].key.clone(), i)
	}
	return ix
}

// What a diff changed, for the page to mark: the findings and the changed lines.
export type PageChanges {
	findings List[Finding] = []
	touched List[TouchedFile] = []
}

// The page's data. `changes` is a diff's result, or null for none.
export fn page_data(
	model MapModel,
	sources List[PageSource],
	hints List[TypeHint],
	changes PageChanges?,
) String! {
	ix := page_index(model)
	var imports = List[JsonValue]()
	for m in model.imports {
		imports.append(list([num(file_index(ix, m.file)?), texts(m.paths)]))
	}

	var entities = List[JsonValue]()
	for f in model.facts {
		entities.append(entity_json(model, ix, f)?)
	}

	var keys = ["f", "s", "m", "e", "t"]
	var values = [
		texts(ix.files),
		list(ix.files.map(f => text(source_of(sources, f)))),
		list(imports),
		list(entities),
		hints_json(ix, hints),
	]

	// The effects the program reaches, in words, and what each standard function it
	// calls does.
	var said = List[String]()
	var words = Map[String, JsonValue]()

	for f in model.facts {
		for e in f.effects {
			if effect_words(e) != e and not said.contains(e) {
				said.append(e.clone())
				words.add(e.clone(), text(effect_words(e)))
			}
		}
	}

	keys.append("fw")
	values.append(JsonValue.ObjectValue(words))

	var library = Map[String, JsonValue]()
	for entry in model.library_effects.entries() {
		library.add(readable_id(entry.key), text(entry.value.join(", ")))
	}
	keys.append("lx")
	values.append(JsonValue.ObjectValue(library))

	if changes != null {
		keys.append("g")
		values.append(text(review_gist(changes.findings)))
		keys.append("x")
		values.append(findings_json(ix, changes.findings))

		shown := touched_json(ix, changes.touched)
		keys.append("d")
		values.append(shown[0].clone())
		keys.append("h")
		values.append(shown[1].clone())
	}

	return json_compact(object(keys, values))
}

// The page with its data in place of `__DATA__`.
export fn page_html(template, data String) String {
	at := template.index_of("__DATA__")
	if at == null { return template + "\n" }

	return (
		template.slice(0, at)
		+ data
		+ template.slice(at + 8, template.length())
		+ "\n"
	)
}
