// The review report: fixed templates filled with checker facts, as text or JSON
// (src/tooling/report.c).
import (
	sha256 from "@std/crypto/crypto.ms",
	hex_encode from "@std/data/encoding.ms",
	JsonValue, StringifyOptions, stringify from "@std/data/json.ms",

	effect_matches from "./effect_directives.ms",
	Report,
	ReviewOptions,
	Section,
	finding_number,
	is_internal,
	report_finding_text,
	report_text from "./report_text.ms",
	DiffInput, Finding, ReviewFact, ReviewModel, compare_facts from "./review.ms",
)

export REPORT_FORMAT Int := 2
ROW_CAP Int := 5

// A section of a table: the first ROW_CAP rows unless `all`.
fn table(title String, headers, cells List[String], options ReviewOptions) Section {
	rows := cells.length() / headers.length()
	shown := if options.all or rows <= ROW_CAP { rows } else { ROW_CAP }
	var section = Section(title.clone(), headers.clone())
	section.cells = cells.filter(c => true).take(shown * headers.length())
	section.more = rows - shown
	return section
}

fn lines_section(title String, lines List[String]) Section {
	return Section(title.clone(), [], [], lines.clone())
}

fn limits_section(diff Bool) Section {
	var lines = ["Static analysis of checked source; tests are not run."]

	if diff {
		lines.append(
			"INTERNAL means no tracked contract, effect, error-flow, or resource change; runtime behavior can still change."
		)
		lines.append(
			"Use --explain <number|id> for one finding's evidence, callers and diagram."
		)
	} else {
		lines.append("Pass a unified diff with --diff to rank what a change affects.")
	}

	return lines_section("READING THIS REPORT", lines)
}

fn import_map(head ReviewModel) Section {
	lines := head.imports.map(
		i => f"{i.file} imports {if i.paths.is_empty() { "nothing" } else { i.paths.join(", ") }}"
	)
	return lines_section("DEPENDENCIES", lines)
}

fn summary_section(lines List[String]) Section {
	var section = lines_section("SUMMARY", lines)
	section.json_only = true
	return section
}

// `n` and the noun, singular when `n` is 1.
fn counted(n Int, one, many String) String => f"{n} {if n == 1 { one } else { many }}"

fn digest_of(report Report) String {
	return f"sha256:{hex_encode(sha256(report_text(report, false).to_bytes()))}"
}

fn effects_joined(
	effects List[String]
) String => if effects.is_empty() { "none" } else { effects.join(", ") }

// The report of a project: its public surface, entry points, error types, resources and
// dependencies.
export fn project_report(head ReviewModel, options ReviewOptions) Report {
	var r = Report("project", "project (no diff)")
	r.options = options.clone()

	var exported = 0
	var tests = 0
	var scopes = 0
	var files = List[String]()

	for f in head.facts {
		if f.exported { exported += 1 }
		if f.kind == "test" { tests += 1 }
		if f.scopes > 0 { scopes += 1 }
		if not files.contains(f.file) {
			files.append(f.file.clone())
		}
	}

	for i in head.imports {
		if not files.contains(i.file) {
			files.append(i.file.clone())
		}
	}

	entities := head.facts.length()
	r.result = f"{counted(files.length(), "module", "modules")}, {counted(entities, "declaration", "declarations")}, {exported} exported, {counted(tests, "test", "tests")}, {counted(scopes, "resource scope", "resource scopes")}"

	summary := [
		f"modules               {files.length()}", f"entities              {entities}",
		f"exported              {exported}", f"tests                 {tests}",
		f"resource scopes       {scopes}"
	]
	var surface = List[String]()
	var entries = List[String]()
	var resources = List[String]()
	var error_types = List[String]()
	var error_counts = List[Int]()

	for f in head.facts {
		at := f"{f.file}:{f.line}"
		if f.exported {
			surface.extend([f.name.clone(), f.kind.clone(), f.ty.clone(), at.clone()])
		}
		if (f.name == "main" and f.kind == "fn") or f.kind == "test" {
			entries.extend(
				[
					f.name.clone(),
					f.kind.clone(),
					effects_joined(f.reach),
					at.clone(),
				]
			)
		}
		if f.scopes > 0 {
			resources.extend([f.name.clone(), f"{f.scopes}", at.clone()])
		}

		if not f.error.is_empty() {
			index := error_types.index_of(f.error)

			if index == null {
				error_types.append(f.error.clone())
				error_counts.append(1)
			} else {
				error_counts[index] += 1
			}
		}
	}

	// BTreeMap order: by error text, bytewise
	var order = (0..error_types.length()).map(i => i)
	order.sort(
		(a, b) => if error_types[a] < error_types[b] { -1 } else if error_types[
			a
		] > error_types[b] { 1 } else { 0 }
	)

	var errors = List[String]()
	for k in order {
		errors.extend([error_types[k].clone(), f"{error_counts[k]}"])
	}
	r.sections.append(summary_section(summary))

	var public_surface = table(
		"PUBLIC SURFACE",
		["ENTITY", "KIND", "TYPE", "WHERE"],
		surface,
		options,
	)
	public_surface.wide = 3
	r.sections.append(public_surface)

	var entry_points = table(
		"ENTRY POINTS",
		["ENTITY", "KIND", "EFFECTS", "WHERE"],
		entries,
		options,
	)
	entry_points.wide = 3
	r.sections.append(entry_points)
	r.sections.append(table("ERROR TYPES", ["TYPE", "FUNCTIONS"], errors, options))
	r.sections.append(
		table("RESOURCES", ["ENTITY", "WITH", "WHERE"], resources, options)
	)
	r.sections.append(import_map(head))
	r.sections.append(limits_section(false))
	r.digest = digest_of(r)
	return r
}

// ---- diff reports ----

// Whether an effect row of the finding (`permits: + std.fs.*`,
// `reaches: + std.net.connect`) lists `effect`, or a listed name matches `effect` read
// as a pattern.
fn names_effect(finding Finding, effect String) Bool {
	for change in finding.changes {
		var names = ""

		if change.starts_with("permits: + ") or change.starts_with("reaches: + ") {
			names = change.slice(11, change.length()).clone()
		} else {
			continue
		}

		for name in names.split(", ") {
			if name == effect or effect_matches(effect, name) { return true }
		}
	}

	return false
}

fn capped_lines(title String, lines List[String], options ReviewOptions) Section {
	shown := if options.all or lines.length() <= ROW_CAP { lines.length() } else { ROW_CAP }
	var section = Section(title.clone())
	section.lines = lines.take(shown)
	section.more = lines.length() - shown
	return section
}

// Entities whose reasons include the tier's prefixes, including those ranked into other
// tiers.
fn tier_section(
	title String,
	prefixes List[String],
	findings List[Finding],
	options ReviewOptions,
) Section {
	var lines = List[String]()
	for f in findings {
		for change in f.changes {
			for prefix in prefixes {
				if change.starts_with(
					prefix
				) { lines.append(f"{f.entity} {change}") }
			}
		}
	}
	return capped_lines(title, lines, options)
}

fn imports_of(model ReviewModel, file String) List[String]? {
	found := model.imports.find(i => i.file == file)
	if found == null { return null }

	return found.paths.clone()
}

fn import_section(base, head ReviewModel) Section {
	var names = base.imports.map(i => i.file.clone())
	for i in head.imports {
		if not names.contains(i.file) { names.append(i.file.clone()) }
	}
	names.sort((a, b) => if a < b { -1 } else if a > b { 1 } else { 0 })

	var lines = List[String]()

	for name in names {
		old := imports_of(base, name)
		now := imports_of(head, name)
		if now != null {
			for path in now {
				if old == null or not old.contains(
					path
				) { lines.append(f"+ {name} imports {path}") }
			}
		}
		if old != null {
			for path in old {
				if now == null or not now.contains(path) {
					lines.append(f"- {name} imports {path}")
				}
			}
		}
	}

	return lines_section("DEPENDENCIES", lines)
}

fn internal_section(findings List[Finding], options ReviewOptions) Section {
	var lines = findings.filter(
		f => is_internal(f)
	).map(f => f"{f.entity} ({f.changes.join("; ")})")
	lines.sort((a, b) => if a < b { -1 } else if a > b { 1 } else { 0 })
	return capped_lines("INTERNAL", lines, options)
}

fn count_tier(findings List[Finding], tier String) Int {
	return findings.filter(f => f.tier == tier).length()
}

// The report of a change: head facts, base facts and the input.
export fn diff_report(
	base,
	head ReviewModel,
	input DiffInput,
	options ReviewOptions,
) Report {
	all := compare_facts(base, head, input)
	findings := all.filter(
		f => (options.effect.is_empty() or names_effect(f, options.effect))
	)
	counts := ["CONTRACT", "EFFECT+", "ERROR", "RESOURCE", "INTERNAL", "CHECK"].map(
		t => count_tier(findings, t)
	)
	attention := findings.filter(f => not is_internal(f)).length()
	var r = Report("diff", "")
	r.has_base = true
	r.base_checked = input.base_checked
	r.options = options.clone()
	r.diff = input.clone()
	r.input = f"diff ({counted(input.files, "file", "files")}, {input.sources} source, +{input.insertions} -{input.deletions})"

	if not input.base_checked {
		r.result = "base did not check; semantic comparison unavailable"
	} else if findings.is_empty() {
		r.result = "no tracked semantic changes"
	} else {
		names := ["contract", "effect", "error flow", "resource", "", "weaker check"]
		parts := (0..6).filter(
			t => counts[t] > 0 and t != 4
		).map(t => f"{counts[t]} {names[t]}")
		r.result = if parts.is_empty() {
			f"0 need attention, {counts[4]} internal"
		} else {
			f"{attention} need attention ({parts.join(", ")}), {counts[4]} internal"
		}
	}

	var summary = [
		f"changed entities      {findings.length()}",
		f"contract              {counts[0]}", f"effect                {counts[1]}",
		f"error flow            {counts[2]}", f"resource              {counts[3]}",
		f"internal only         {counts[4]}"
	]
	if counts[5] > 0 {
		summary.append(f"weaker check          {counts[5]}")
	}

	var rows = List[String]()
	var evidence = List[String]()
	var row = 0

	for f in findings {
		if is_internal(f) { continue }

		row += 1
		rows.extend(
			[
				f"{row}",
				f.tier.clone(),
				f.entity.clone(),
				f.changes.join("; "),
				f"{f.reach}",
				f.location.clone(),
				f"{f.score}",
			]
		)

		var detail = f.evidence.clone()
		detail.append(f"score: {f.terms.join(", ")}")
		evidence.extend([f"{row}", detail.join(" | ")])
	}

	r.sections.append(summary_section(summary))

	var look = table(
		"LOOK HERE FIRST",
		["#", "TIER", "ENTITY", "CHANGE", "REACH", "WHERE", "SCORE"],
		rows,
		options,
	)
	look.wide = 4
	r.sections.append(look)

	var ev = table("EVIDENCE", ["#", "DETAIL"], evidence, options)
	ev.more = 0
	r.sections.append(ev)
	r.sections.append(
		tier_section("EFFECTS", ["permits:", "reaches:"], findings, options)
	)
	r.sections.append(
		tier_section(
			"ERROR FLOW",
			["error type:", "try sites:"],
			findings,
			options,
		)
	)
	r.sections.append(
		tier_section("RESOURCES", ["resource scopes:"], findings, options)
	)
	r.sections.append(import_section(base, head))
	r.sections.append(internal_section(findings, options))
	r.sections.append(limits_section(true))
	r.findings = findings
	r.digest = digest_of(r)
	return r
}

// ---- explain ----

fn parse_integer(s String) Int? {
	var digits = s.clone()
	var negative = false

	if digits.starts_with("-") or digits.starts_with("+") {
		negative = digits.starts_with("-")
		digits = digits.slice(1, digits.length()).clone()
	}

	if digits.is_empty() or digits.length() > 17 { return null }

	for b in digits.to_bytes().values() {
		if b < 48 or b > 57 { return null }
	}

	value := digits.parse_int()
	if value == null { return null }

	return if negative { -value } else { value }
}

// The finding a selector names, or why none does.
type Selected {
	finding Finding = Finding()
	number Int = 0
	error String = ""
}

fn select_error(message String) Selected => Selected(Finding(), 0, message.clone())

fn select_finding(findings List[Finding], selector String) Selected {
	attention := findings.filter(f => not is_internal(f)).length()
	n := parse_integer(selector)

	if n != null {
		if n < 1 or n > attention {
			return select_error(
				f"no finding {n}; LOOK HERE FIRST numbers run 1 to {attention}"
			)
		}

		for i in 0..findings.length() {
			if finding_number(findings, i) == n {
				return Selected(findings[i].clone(), n, "")
			}
		}
	}

	var matches = findings.filter(f => f.id == selector)

	if matches.is_empty() {
		matches = findings.filter(f => f.entity == selector)
		if matches.length() > 1 {
			return select_error(
				f"finding \"{selector}\" is ambiguous; pass a number from LOOK HERE FIRST or a full finding id"
			)
		}
		if matches.is_empty() {
			return select_error(
				f"no finding \"{selector}\"; pass a number from LOOK HERE FIRST or a finding id"
			)
		}
	}

	found := matches[0].clone()
	var number = 0

	for i in 0..findings.length() {
		if findings[i].id == found.id {
			number = finding_number(findings, i)
			break
		}
	}

	return Selected(found.clone(), number, "")
}

fn diagram_available(found Finding, head ReviewModel) Bool {
	f := head.facts.find(e => e.key == found.id)
	return f != null and (f.kind == "fn" or f.kind == "method" or f.kind == "test")
}

fn callers_of(found Finding, head ReviewModel) List[ReviewFact] {
	return head.facts.filter(f => f.calls.contains(found.id))
}

// One finding in full, or why none was selected.
export type Explained {
	text, error String = ""
}

export fn review_explain(
	findings List[Finding],
	head ReviewModel,
	selector String,
) Explained {
	picked := select_finding(findings, selector)
	if not picked.error.is_empty() { return Explained("", picked.error.clone()) }

	found := picked.finding
	block := report_finding_text(found, picked.number)
	var out = block.slice(1, block.length()).clone()
	out += f"\nWHY IT RANKS HERE\n  score {found.score}: {found.terms.join(", ")}\n"
	out += "\nCALLED BY\n"

	var callers = callers_of(found, head).map(f => f"{f.name}  {f.file}:{f.line}")
	callers.sort((a, b) => if a < b { -1 } else if a > b { 1 } else { 0 })
	if callers.is_empty() { out += "  none\n" }
	for caller in callers {
		out += f"  {caller}\n"
	}

	if diagram_available(found, head) {
		quoted := found.id.replace("'", "'\\''")
		out += f"\nNEXT\n  ms map <project> --view flow --entity '{quoted}' --diff <diff>\n"
	} else {
		out += "\nNEXT\n  Inspect the declaration in the diff and its callers; no flow exists for this entity in the current tree.\n"
	}

	return Explained(out, "")
}

// ---- JSON ----

fn num(n Int) JsonValue => JsonValue.NumberValue(f"{n}")

fn text(s String) JsonValue => JsonValue.StringValue(s.clone())

fn list(items List[JsonValue]) JsonValue => JsonValue.ArrayValue(items.clone())

fn texts(items List[String]) JsonValue => list(items.map(s => text(s)))

fn texts_or_null(items List[String]) JsonValue {
	return if items.is_empty() { JsonValue.Null } else { texts(items) }
}

fn object(keys List[String], values List[JsonValue]) JsonValue {
	var members = Map[String, JsonValue]()
	for i in 0..keys.length() {
		members.add(keys[i].clone(), values[i].clone())
	}
	return JsonValue.ObjectValue(members)
}

// The document as the encoder writes it: two spaces a level, strings escaped for HTML.
fn encoded(document JsonValue) String! {
	return stringify(document, StringifyOptions(indent: 2, html_safe: true))
}

fn json_section(s Section) JsonValue {
	var keys = ["title"]
	var values = [text(s.title)]

	if not s.headers.is_empty() {
		keys.append("headers")
		values.append(texts(s.headers))
	}

	if not s.cells.is_empty() {
		columns := s.headers.length()
		rows := s.cells.length() / columns
		keys.append("rows")
		values.append(
			list(
				(0..rows).map(
					r => texts(
						s.cells.drop(r * columns).take(columns)
					)
				)
			)
		)
	}

	if not s.lines.is_empty() {
		keys.append("lines")
		values.append(texts(s.lines))
	}

	if s.more > 0 {
		keys.append("more")
		values.append(num(s.more))
	}

	return object(keys, values)
}

// A finding; `number` 0 reads null.
fn json_finding(f Finding, number Int, with_number Bool) JsonValue {
	var keys = ["id", "tier", "entity", "where", "changes", "reach", "score", "terms"]
	var values = [
		text(f.id),
		text(f.tier),
		text(f.entity),
		text(f.location),
		texts_or_null(f.changes),
		num(f.reach),
		num(f.score),
		texts_or_null(f.terms),
	]

	if not f.evidence.is_empty() {
		keys.append("evidence")
		values.append(texts(f.evidence))
	}

	if with_number {
		keys.append("number")
		values.append(if number == 0 { JsonValue.Null } else { num(number) })
	}

	return object(keys, values)
}

// One finding as its JSON document, or why none was selected.
export fn review_explain_json(
	findings List[Finding],
	head ReviewModel,
	selector String,
) Explained {
	picked := select_finding(findings, selector)
	if not picked.error.is_empty() { return Explained("", picked.error.clone()) }

	found := picked.finding
	callers := callers_of(found, head).map(
		f => object(
			["id", "entity", "file", "line"],
			[text(f.key), text(f.name), text(f.file), num(f.line)],
		)
	)
	diagram := if diagram_available(found, head) {
		object(["view", "entity"], [text("flow"), text(found.id)])
	} else {
		JsonValue.Null
	}
	document := object(
		["format", "number", "finding", "callers", "diagram"],
		[
			num(REPORT_FORMAT),
			if picked.number == 0 {
				JsonValue.Null
			} else {
				num(picked.number)
			},
			json_finding(found, 0, false),
			list(callers),
			diagram,
		],
	)
	written := encoded(document)
	if written.is_error() { return Explained("", written.err().message.clone()) }

	return Explained(f"{written.get()}\n\n", "")
}

fn render_json(report Report) String! {
	base_checked := if not report.has_base {
		JsonValue.Null
	} else {
		JsonValue.BoolValue(report.base_checked)
	}
	findings := (0..report.findings.length()).map(
		i => json_finding(
			report.findings[i],
			finding_number(report.findings, i),
			true,
		)
	)
	document := object(
		[
			"format", "mode", "input", "result", "base_checked", "sections", "findings",
			"digest"
		],
		[
			num(REPORT_FORMAT),
			text(report.mode),
			text(report.input),
			text(report.result),
			base_checked,
			list(report.sections.map(s => json_section(s))),
			list(findings),
			text(report.digest),
		],
	)
	return ok(f"{encoded(document)?}\n")
}

// `ascii`, `markdown` or `json`, ending in a newline.
export fn report_render(report Report, format String) String! {
	if format == "json" { return render_json(report) }
	return ok(f"{report_text(report, format == "markdown")}\ndigest {report.digest}\n")
}
