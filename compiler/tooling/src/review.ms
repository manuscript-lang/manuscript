// Classifies what changed between a base and a head program and ranks it, for
// `ms map --view review` (src/tooling/review.c).

// What review needs to know about one callable or type.
export type ReviewFact {
	key, file, kind, name, ty String
	exported Bool = false
	// The line of the declaration and the lines it spans.
	line, first, last Int = 0
	// The effects it is allowed (`allow_effect`) and the effects it reaches.
	permits, reach List[String] = []
	// The project callables it calls and the standard functions it uses.
	calls, external List[String] = []
	// The type it can fail with (empty when it cannot), its `?` sites and the resources
	// it closes.
	error String = ""
	tries, scopes Int = 0
}

// The facts of a program, sorted by key, and the effects the standard functions they
// use declare.
export type ReviewImports {
	file String
	paths List[String] = []
}

export type ReviewModel {
	facts List[ReviewFact] = []
	// What each file imports, sorted by file.
	imports List[ReviewImports] = []
	library_effects Map[String, List[String]] = Map[String, List[String]]()
}

// A removed line's text and the head line it sat before.
export type RemovedLine {
	at Int
	text String
}

// The head lines a diff changed in one file: every line a hunk adds or sits at a
// removal, the lines it adds, and the lines it removes.
export type TouchedFile {
	file String
	lines List[Int] = []
	added List[Int] = []
	removed List[RemovedLine] = []
}

// The changed-file information a diff review needs.
export type DiffInput {
	// Project-relative files that did not exist before.
	added List[String] = []
	touched List[TouchedFile] = []
	base_checked Bool = false
	// The size of the change, for reports.
	files, sources, insertions, deletions Int = 0
}

// One ranked change. `said` holds each change as a sentence, a line break separating
// was/now lines.
export type Finding {
	id, tier, entity, location String = ""
	changes, said, terms, evidence List[String] = []
	reach, score Int = 0
}

TIERS := ["CONTRACT", "CHECK", "EFFECT+", "ERROR", "RESOURCE", "INTERNAL"]

// Every tier comes from TIERS (the scorer's own names), so the lookup cannot miss.
fn tier_rank(tier String) Int {
	return TIERS.find_index(t => t == tier) or 0
}

type Scorer {
	finding Finding = Finding()
	by_tier List[Int] = [0, 0, 0, 0, 0, 0]
}

fn add(var s Scorer, tier, change, said, term String, weight Int) Void {
	s.finding.changes.append(change.clone())
	s.finding.said.append(said.clone())
	s.finding.terms.append(f"{term} +{weight}")

	rank := tier_rank(tier)
	s.by_tier[rank] += weight
	s.finding.score += weight
}

fn tier_of(s Scorer) String {
	var best = 5
	for i in 0..6 {
		if s.by_tier[i] > 1 and i < best { best = i }
	}
	return TIERS[best].clone()
}

// Entries of `head` that `base` lacks.
fn added_of(head, base List[String]) List[String] {
	return head.filter(item => not base.contains(item))
}

fn or_none(value String) String => if value.is_empty() { "none" } else { value.clone() }

fn visibility(exported Bool) String => if exported { "exported" } else { "private" }

fn was_now(what, before, after String) String => f"{what}\nwas  {before}\nnow  {after}"

// What a documented effect lets code do, as a verb phrase; the name itself for any
// other.
export fn effect_words(effect String) String {
	words := [
		["std.fs.read", "read files"],
		["std.fs.write", "write files"],
		["std.fs.delete", "delete files"],
		["std.net.connect", "use the network"],
		["std.net.listen", "accept connections"],
		["std.process.run", "run programs"],
		["std.process.signal", "signal programs"],
		["std.process.read", "inspect programs"],
		["std.process.write", "control programs"],
		["std.env.read", "read environment variables"],
		["std.env.write", "change environment variables"],
		["std.clock.read", "read the clock"],
		["std.clock.sleep", "wait"],
		["std.random.read", "use randomness"],
		["std.console.read", "read input"],
		["std.console.write", "print"],
		["std.system.read", "read host details"],
	]
	for pair in words {
		if pair[0] == effect { return pair[1].clone() }
	}
	return effect.clone()
}

// Effects said for people: "print and read files (std.console.write, std.fs.read)".
export fn effects_said(effects List[String]) String {
	return f"{effects.map(effect_words).join(" and ")} ({effects.join(", ")})"
}

fn permits_said(permits List[String]) String {
	return f"Now allowed to use {permits.join(", ")} (a new allow_effect line)."
}

fn reaches_said(reach List[String]) String => f"Can now {effects_said(reach)}."

fn plural(count Int) String => if count == 1 { "place" } else { "places" }

fn compare(var s Scorer, h, b ReviewFact) Void {
	if h.exported != b.exported {
		add(
			s,
			"CONTRACT",
			f"visibility: {visibility(b.exported)} -> {visibility(h.exported)}",
			if h.exported {
				"Now exported: other modules can call it."
			} else {
				"No longer exported: other modules lose it."
			},
			"contract",
			8,
		)
	}

	if h.ty != b.ty {
		if h.exported {
			add(
				s,
				"CONTRACT",
				f"type: {b.ty} -> {h.ty}",
				was_now("Public signature changed:", b.ty, h.ty),
				"contract",
				8,
			)
		} else {
			add(
				s,
				"INTERNAL",
				f"private type: {b.ty} -> {h.ty}",
				was_now("Private signature changed:", b.ty, h.ty),
				"signature",
				1,
			)
		}
	}

	permits := added_of(h.permits, b.permits)
	if not permits.is_empty() {
		add(
			s,
			"EFFECT+",
			f"permits: + {permits.join(", ")}",
			permits_said(permits),
			"effect_permit",
			7,
		)
	}

	reach := added_of(h.reach, b.reach)
	if not reach.is_empty() {
		add(
			s,
			"EFFECT+",
			f"reaches: + {reach.join(", ")}",
			reaches_said(reach),
			"effect_reach",
			6,
		)
	}

	if h.error != b.error {
		said := if b.error.is_empty() {
			f"Can now fail with {h.error}."
		} else if h.error.is_empty() {
			f"Can no longer fail (it failed with {b.error})."
		} else {
			f"Now fails with {h.error} instead of {b.error}."
		}
		add(
			s,
			"ERROR",
			f"error type: {or_none(b.error)} -> {or_none(h.error)}",
			said,
			"error_flow",
			5,
		)
	}

	if h.tries != b.tries {
		add(
			s,
			"ERROR",
			f"try sites: {b.tries} -> {h.tries}",
			f"Passes errors up with ? in {h.tries} {plural(h.tries)} (was {b.tries}).",
			"error_flow",
			5,
		)
	}
	if h.scopes != b.scopes {
		add(
			s,
			"RESOURCE",
			f"resource scopes: {b.scopes} -> {h.scopes}",
			f"Resources it closes: {h.scopes}, was {b.scopes}.",
			"resource",
			4,
		)
	}
}

fn find_fact(model ReviewModel, key String) ReviewFact? {
	return model.facts.find(f => f.key == key).clone()
}

fn has_any(have, want List[String]) Bool => want.any(item => have.contains(item))

fn find(model ReviewModel, key String) Int? {
	return model.facts.find_index(f => f.key == key)
}

// Whether `f` reaches `effect` by calling the standard library itself, not only through
// a function of the program.
fn effect_is_own(model ReviewModel, f ReviewFact, effect String) Bool {
	return f.external.any(e => (model.library_effects.get(e) or []).contains(effect))
}

// The call path from `start` to the standard call that brings in a `gained` effect, and
// the sentence saying it: "by calling core.print" when `start` makes that call,
// "through read_text" when a callee does.
type EffectPath {
	path, how String
}

fn effect_path(start ReviewFact, gained List[String], head ReviewModel) EffectPath {
	var path = [start.name.clone()]
	var seen = [start.key.clone()]
	var current = start.clone()

	while true {
		var next Int? = null

		for key in current.calls {
			at := find(head, key)
			if at == null or seen.contains(key) { continue }

			if has_any(head.facts[at].reach, gained) {
				next = at
				break
			}
		}

		reached := next
		if reached == null { break }

		current = head.facts[reached].clone()
		seen.append(current.key.clone())
		path.append(current.name.clone())
	}

	var how = f"through {current.name}"

	for external in current.external {
		if has_any(head.library_effects.get(external) or [], gained) {
			path.append(external.clone())
			if current.key == start.key { how = f"by calling {external}" }
			break
		}
	}

	return EffectPath(path.join(" -> "), how)
}

fn is_check(f ReviewFact) Bool => f.kind == "test" or f.kind == "bench"

// The standard-library calls of `f` that start with `prefix`.
fn library_calls(f ReviewFact, prefix String) List[String] {
	return f.external.filter(name => name.starts_with(prefix))
}

// A test or benchmark that checks less than before: it skips itself, or stops calling
// an expectation.
fn weaker_check(var s Scorer, h, b ReviewFact) Void {
	if (
		not library_calls(h, "test.skip").is_empty()
		and library_calls(b, "test.skip").is_empty()
	) {
		add(
			s,
			"CHECK",
			"skips: + test.skip",
			"Now skips itself, so it no longer checks anything when it runs.",
			"check",
			8,
		)
	}

	var was = library_calls(b, "test.expect")
	was.extend(library_calls(b, "test.fail"))

	var now = library_calls(h, "test.expect")
	now.extend(library_calls(h, "test.fail"))

	dropped := added_of(was, now)
	if not dropped.is_empty() {
		add(
			s,
			"CHECK",
			f"expects: - {dropped.join(", ")}",
			f"No longer calls {dropped.join(" or ")}.",
			"check",
			7,
		)
	}
}

fn classify_added(var s Scorer, h ReviewFact) Void {
	add(s, "INTERNAL", "added", "New.", "added", 1)
	if not h.permits.is_empty() {
		add(
			s,
			"EFFECT+",
			f"permits: + {h.permits.join(", ")}",
			permits_said(h.permits),
			"effect_permit",
			7,
		)
	}
	if not h.reach.is_empty() {
		add(
			s,
			"EFFECT+",
			f"reaches: + {h.reach.join(", ")}",
			reaches_said(h.reach),
			"effect_reach",
			6,
		)
	}
	if h.exported {
		add(
			s,
			"CONTRACT",
			f"added exported {h.kind}",
			"It is exported, so other modules can call it.",
			"contract",
			8,
		)
	}
}

fn classify_removed(var s Scorer, b ReviewFact) Void {
	add(s, "INTERNAL", "removed", "Removed.", "removed", 1)
	if b.exported {
		add(
			s,
			"CONTRACT",
			f"removed exported {b.kind}",
			"It was exported, so callers in other modules break.",
			"contract",
			8,
		)
	}
	if is_check(b) {
		add(
			s,
			"CHECK",
			f"removed {b.kind}",
			"Nothing checks what it checked any more.",
			"check",
			8,
		)
	}
}

fn classify_changed(var s Scorer, h, b ReviewFact, base ReviewModel) Void {
	compare(s, h, b)
	if is_check(h) { weaker_check(s, h, b) }

	// an effect the function used to cause itself and no longer reaches: less risk,
	// still worth a line
	dropped := b.reach.filter(
		e => not h.reach.contains(e) and effect_is_own(base, b, e)
	)
	if not dropped.is_empty() {
		add(
			s,
			"INTERNAL",
			f"reaches: - {dropped.join(", ")}",
			f"Can no longer {effects_said(dropped)}.",
			"effect_drop",
			2,
		)
	}
}

// A classified change and whether it is scored (it has changes and a score above the
// `added` or `removed` base of 1).
type Classified {
	finding Finding
	scored Bool
}

fn classify(
	key String,
	h,
	b ReviewFact?,
	base_checked Bool,
	base,
	head ReviewModel,
) Classified {
	subject := (h or b or ReviewFact("", "", "", "", "")).clone()
	var s = Scorer()
	s.finding.id = key.clone()
	s.finding.entity = subject.name.clone()
	s.finding.location = f"{subject.file}:{subject.line}"

	if h != null and b == null and base_checked {
		classify_added(s, h)
	} else if h == null and b != null {
		classify_removed(s, b)
	} else if h != null and b != null {
		classify_changed(s, h, b, base)
	}

	if h == null {
		s.finding.tier = tier_of(s)
		return Classified(s.finding.clone(), false)
	}

	head_fact := h
	reach := if b != null { added_of(head_fact.reach, (b or subject).reach) } else { head_fact.reach.clone() }

	if not reach.is_empty() and (b != null or base_checked) {
		found := effect_path(head_fact, reach, head)
		s.finding.evidence.append(f"path: {found.path}")
		for i in 0..s.finding.changes.length() {
			if s.finding.changes[i].starts_with("reaches: + ") {
				s.finding.said[i] = f"Can now {effects_said(reach)} {found.how}."
			}
		}
	}

	scored := not s.finding.changes.is_empty() and s.finding.score > 1
	s.finding.tier = tier_of(s)
	return Classified(s.finding.clone(), scored)
}

fn gains_effect(f Finding) Bool => f.changes.any(c => c.starts_with("reaches: + "))

// Whether `name` is a step after the first in an evidence path `path: a -> b -> lib`.
fn path_passes(path, name String) Bool {
	steps := path.split(" -> ")
	for i in 1..steps.length() {
		if steps[i] == name { return true }
	}
	return false
}

// The finding whose new effect finding `i` only passes on (its sole change is a new
// effect that enters through that finding's function), so reports can list it under
// that cause; null when `i` stands on its own.
export fn review_cause(findings List[Finding], i Int) Int? {
	f := findings[i]
	if (
		f.tier != "EFFECT+"
		or f.changes.length() != 1
		or not gains_effect(f)
		or f.evidence.is_empty()
	) {
		return null
	}

	path := f.evidence[0]
	var cause Int? = null
	var cause_at = 0

	for j in 0..findings.length() {
		g := findings[j]
		if j == i or not gains_effect(g) or not path_passes(path, g.entity) { continue }

		at := path.index_of(g.entity)
		if at == null or (cause != null and at <= cause_at) { continue }

		// the changed function nearest where the effect enters
		cause = j
		cause_at = at
	}

	nearest := cause
	if nearest == null { return null }
	if review_cause(findings, nearest) == null { return nearest }

	return null
}

// The number of distinct project entities that transitively call `key`.
fn reach_count(head ReviewModel, key String) Int {
	var seen = [key.clone()]
	var next = 0

	while next < seen.length() {
		for caller in head.facts {
			if caller.calls.contains(seen[next]) and not seen.contains(caller.key) {
				seen.append(caller.key.clone())
			}
		}
		next += 1
	}

	return seen.length() - 1
}

fn compare_findings(a, b Finding) Int {
	if a.score != b.score { return if b.score > a.score { 1 } else { -1 } }

	ra := tier_rank(a.tier)
	rb := tier_rank(b.tier)
	if ra != rb { return if ra < rb { -1 } else { 1 } }

	return if a.id < b.id { -1 } else if a.id > b.id { 1 } else { 0 }
}

// Maps changed head lines to the most specific entity containing them: the smallest
// range, ties by key.
fn touched_keys(head ReviewModel, touched List[TouchedFile]) List[String] {
	var result = List[String]()

	for file in touched {
		for line in file.lines {
			var best = -1

			for i in 0..head.facts.length() {
				f := head.facts[i]
				if (
					f.first == 0
					or f.file != file.file
					or line < f.first
					or line > f.last
				) { continue }

				if best < 0 {
					best = i
					continue
				}

				other := head.facts[best]
				span := f.last - f.first
				best_span := other.last - other.first
				if span < best_span or (span == best_span and f.key < other.key) { best = i }
			}

			if best >= 0 and not result.contains(head.facts[best].key) {
				result.append(head.facts[best].key.clone())
			}
		}
	}

	return result
}

fn bit_length(value Int) Int {
	var bits = 0
	var v = value

	while v > 0 {
		bits += 1
		v /= 2
	}

	return bits
}

// Classifies what changed between base and head, ranked: score, then tier, then id,
// with each cause followed by the changes that only pass its new effect on.
export fn compare_facts(base, head ReviewModel, input DiffInput) List[Finding] {
	var keys = head.facts.map(f => f.key.clone())
	for f in base.facts {
		if not keys.contains(f.key) {
			keys.append(f.key.clone())
		}
	}
	keys.sort(compare_text)

	touched := touched_keys(head, input.touched)
	var findings = List[Finding]()
	var scored_keys = List[String]()

	for key in keys {
		h := find_fact(head, key)
		var b = find_fact(base, key)
		if (
			b != null
			and input.added.contains(
				(b or ReviewFact("", "", "", "", "")).file
			)
		) { b = null }

		result := classify(key, h, b, input.base_checked, base, head)
		var f = result.finding.clone()
		has_callers := head.facts.any(e => e.calls.contains(key))
		exported := h != null and h.exported

		if result.scored and has_callers {
			scored_keys.append(key.clone())
		} else if result.scored and exported {
			f.terms.append("exported +3")
			f.score += 3
		}

		if f.changes.is_empty() and touched.contains(key) {
			f.changes.append("body changed")
			f.said.append("Only its body changed.")
		}

		if f.changes.is_empty() { continue }

		findings.append(f)
	}

	for i in 0..findings.length() {
		if not scored_keys.contains(findings[i].id) { continue }

		r := reach_count(head, findings[i].id)
		findings[i].reach = r

		if r > 0 {
			weight := 2 * bit_length(r)
			findings[i].terms.append(f"reach({r}) +{weight}")
			findings[i].score += weight
		}

		at := find(head, findings[i].id)

		if at != null and head.facts[at].exported {
			findings[i].terms.append("exported +3")
			findings[i].score += 3
		}
	}

	findings.sort(compare_findings)

	// a cause takes the place of its highest-ranked follower, and its followers come
	// right after it, so numbers read in order
	causes := (0..findings.length()).map(i => review_cause(findings, i))
	var placed = findings.map(f => false)
	var grouped = List[Finding]()

	for i in 0..findings.length() {
		root := causes[i] or i
		if placed[root] { continue }

		placed[root] = true
		grouped.append(findings[root].clone())

		for j in 0..findings.length() {
			if causes[j] == root and not placed[j] {
				placed[j] = true
				grouped.append(findings[j].clone())
			}
		}
	}

	return grouped
}

fn compare_text(a, b String) Int => if a < b { -1 } else if a > b { 1 } else { 0 }
