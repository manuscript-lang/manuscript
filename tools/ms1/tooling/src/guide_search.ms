// The ranked lookup behind `ms search <words>` over the standard-library snapshot
// (src/tooling/guide_pages.c).
import (
	BytesBuilder from "@std/bytes.ms",

	ApiModule from "./guide.ms",
	first_line, short_name from "./guide_pages.ms",
	edit_distance, is_subsequence, one_spaced, symbol_name_rank from "./search_text.ms",
)

// One ranked lookup result.
export type GuideMatch {
	module, name, kind, signature, doc, path String
	effects List[String]
	score Int
}

type Entry {
	module, name, kind, signature, doc String
	effects List[String]
	words, doc_words, module_words List[String]
}

fn is_lower(c UInt8) Bool => c >= 97 and c <= 122

fn is_upper(c UInt8) Bool => c >= 65 and c <= 90

fn is_word_byte(c UInt8) Bool {
	if c >= 128 { return true }
	return (c >= 48 and c <= 57) or is_lower(c) or is_upper(c)
}

// Lowercases text and splits on punctuation, underscores and camelCase.
export fn split_words(text &String) List[String] {
	var words = List[String]()
	var current = BytesBuilder()
	var length = 0
	var previous UInt8 = 0
	bytes := text.view_bytes()

	for i in 0..bytes.length().to_int_wrapping() {
		c := bytes[i]

		if is_word_byte(c) {
			if is_upper(c) and i > 0 and is_lower(previous) and length > 0 {
				words.append(current.build().decode_utf8() or "")
				current = BytesBuilder()
				length = 0
			}

			current.append(if is_upper(c) { c + 32 } else { c })
			length += 1
		} else if length > 0 {
			words.append(current.build().decode_utf8() or "")
			current = BytesBuilder()
			length = 0
		}

		previous = c
	}

	if length > 0 { words.append(current.build().decode_utf8() or "") }
	return words
}

// Keeps the leading paragraph and at most 3 lines, so a native type with dozens of
// members cannot flood a result.
fn first_block(text &String) String {
	var s = text.clone()
	at := s.index_of("\n\n")
	if at != null { s = s.slice(0, at) }

	var to = s.length()
	bytes := s.view_bytes()
	while to > 0 and bytes[to - 1] == 10 {
		to -= 1
	}
	s = s.slice(0, to)

	lines := s.split("\n")
	if lines.length() <= 3 { return s }

	return lines.take(3).join("\n") + "\n    ..."
}

fn trim_text(text &String) String {
	bytes := text.view_bytes()
	var from = 0
	var to = bytes.length()
	while (
		from < to.to_int_wrapping()
		and (
			bytes[from] == 32 or bytes[from] == 9 or bytes[from] == 10
			or bytes[from] == 13
		)
	) {
		from += 1
	}
	while (
		to.to_int_wrapping() > from
		and (
			bytes[to - 1] == 32 or bytes[to - 1] == 9 or bytes[to - 1] == 10
			or bytes[to - 1] == 13
		)
	) {
		to -= 1
	}
	return text.slice(from.to_uint64_wrapping(), to)
}

fn new_entry(
	path, short_module, name, kind, signature, doc &String, effects &List[String]
) Entry {
	return Entry(
		path.clone(), name.clone(), kind.clone(), signature.clone(), doc.clone(),
		effects.clone(), split_words(name), split_words(doc), split_words(short_module)
	)
}

fn standard_index(modules &List[ApiModule]) List[Entry] {
	var index = List[Entry]()

	for m in modules {
		short := short_name(m.path)

		for d in m.decls {
			index.append(new_entry(
				m.path, short, d.name, d.kind, first_block(trim_text(d.declaration)),
				d.doc, d.effects
			))
			for member in d.members {
				index.append(new_entry(
					m.path, short, f"{d.name}.{member.name}", member.kind,
					member.signature, member.doc, []
				))
			}
		}
	}

	return index
}

STOP_WORDS List[String] := [
	"a", "an", "the", "of", "to", "in", "for", "with", "by", "from", "and", "or", "how",
	"do"
]

// Drops filler so "sort by key" matches on "sort" and "key".
fn significant_words(query &String) List[String] {
	all := split_words(query)
	kept := all.filter(w => not STOP_WORDS.contains(w) and w != "i")
	return if kept.is_empty() { all } else { kept }
}

// Scores one query word against a candidate word; `weight` scales the field.
fn score_word(token, word &String, weight Int) Int {
	if token == word { return weight }
	if word.starts_with(token) and token.length() >= 2 { return weight * 7 / 10 }
	if token.length() >= 3 and word.contains(token) { return weight / 2 }

	// prose matches must be exact words or prefixes
	if weight < 50 { return 0 }

	tb := token.view_bytes()
	wb := word.view_bytes()
	if (
		token.length() >= 3 and not word.is_empty() and tb[0] == wb[0]
		and is_subsequence(token, word)
	) {
		return weight * 3 / 10
	}

	if token.length() >= 5 {
		limit := if token.length() >= 7 { 2 } else { 1 }
		if edit_distance(token, word, 2) <= limit { return weight * 4 / 10 }
	}

	return 0
}

fn best_of(token &String, words &List[String], weight, best Int) Int {
	var top = best

	for w in words {
		score := score_word(token, w, weight)
		if score > top { top = score }
	}

	return top
}

fn score_words(token &String, e &Entry) Int {
	var best = best_of(token, e.words, 100, 0)
	best = best_of(token, e.module_words, 60, best)
	if token.length() >= 4 { best = best_of(token, e.doc_words, 12, best) }
	return best
}

fn synonyms(word &String) List[String] {
	if word == "sort" or word == "order" { return ["sorted"] }
	if word == "uppercase" { return ["upper"] }
	if word == "lowercase" { return ["lower"] }
	if word == "size" { return ["length", "count"] }
	if word == "len" { return ["length"] }
	if word == "delete" { return ["remove"] }
	if word == "push" { return ["append"] }
	if word == "print" { return ["write", "stdout"] }
	if word == "stdin" { return ["read_line"] }
	if word == "concat" { return ["join", "concat"] }
	if word == "split" { return ["split", "lines"] }
	if word == "env" { return ["environment"] }
	if word == "random" { return ["random"] }

	return []
}

fn score_token(token &String, e &Entry) Int {
	var best = score_words(token, e)

	for alias in synonyms(token) {
		score := score_words(alias, e) * 9 / 10
		if score > best { best = score }
	}

	return best
}

// Rewards names whose own words the query spells out and penalizes names with extra
// words it never mentioned.
fn name_coverage(tokens &List[String], e &Entry) Int {
	var covered = 0
	for w in e.words {
		if tokens.contains(w) { covered += 1 }
	}
	return 15 * covered - 10 * (e.words.length().to_int_wrapping() - covered)
}

fn compare_matches(a, b &GuideMatch) Int {
	if a.score != b.score { return if b.score < a.score { -1 } else { 1 } }

	a_user := a.module != "prelude"
	b_user := b.module != "prelude"
	if a_user != b_user { return if a_user { 1 } else { -1 } }

	return f"{a.module}.{a.name}".compare(f"{b.module}.{b.name}")
}

fn bare(name &String) String {
	cut := name.index_of("[")
	if cut == null { return name.clone() }

	return name.slice(0, cut)
}

// Ranks the standard declarations and members against a loose query.
export fn guide_search(
	modules &List[ApiModule], query &String, max_matches Int
) List[GuideMatch] {
	tokens := significant_words(query)
	if tokens.is_empty() { return [] }

	limit := if max_matches == 0 { 5 } else { max_matches }
	index := standard_index(modules)
	var matches = List[GuideMatch]()
	var best = 0

	for e in index {
		var total = 0
		var matched = 0
		var strong = 0

		for token in tokens {
			score := score_token(token, e)

			if score > 0 {
				total += score
				matched += 1
				if score >= 25 { strong += 1 }
			}
		}

		// A partial match must hinge on a name or module word, never on prose alone.
		if (
			matched == 0 or matched < best
			or (matched < tokens.length().to_int_wrapping() and strong == 0)
		) {
			continue
		}

		if matched > best {
			best = matched
			matches = []
		}

		cap := if e.name.length() < 9 { e.name.length() } else { 9 }
		total = total * 10 + name_coverage(tokens, e) - cap.to_int_wrapping()
		matches.append(GuideMatch(
			e.module.clone(), e.name.clone(), e.kind.clone(), e.signature.clone(),
			first_line(e.doc, 120), f"{short_name(e.module)}.{bare(e.name)}",
			e.effects.clone(), total
		))
	}

	matches.sort(compare_matches)

	// Removes repeats of one declaration that several modules expose.
	var kept = List[GuideMatch]()

	for m in matches {
		if kept.length().to_int_wrapping() >= limit { break }

		var seen = false
		for k in kept {
			if k.name == m.name and k.signature == m.signature { seen = true }
		}
		if not seen { kept.append(m.clone()) }
	}

	return kept
}

// A standard-library result as `ms search` lists it.
export type LibraryMatch {
	name, kind, definition, signature, doc, effects String
	rank Int
}

fn library_match(m &GuideMatch, rank Int) LibraryMatch {
	has_effects := m.kind == "fn" and not m.effects.is_empty()
	effects := if has_effects {
		"effects: " + m.effects.join(", ")
	} else {
		""
	}
	return LibraryMatch(
		m.path.clone(), m.kind.clone(), f"std:{m.module}", one_spaced(m.signature),
		m.doc.clone(), effects, rank
	)
}

// The standard-library results for `query` (`words` words long): those whose name
// fits it, then, for a phrase or when nothing else matched, the meaning-based ones. At
// most `limit` come back; `project` counts the project matches already listed.
export fn library_matches(
	modules &List[ApiModule], query &String, words, limit, project Int
) List[LibraryMatch] {
	concept := guide_search(modules, query, 50)
	var library = List[LibraryMatch]()

	for m in concept {
		path := symbol_name_rank(m.path, query)
		own := symbol_name_rank(m.name, query)
		rank := if own >= 0 and (path < 0 or own < path) { own } else { path }
		if rank < 0 { continue }

		library.append(library_match(m, rank))
	}

	if words > 1 or (library.is_empty() and project == 0) {
		named := library.length()

		for m in concept {
			var seen = false
			for k in 0..named {
				if library[k].name == m.path { seen = true }
			}
			if not seen { library.append(library_match(m, 5)) }
		}
	}

	library.sort((a, b) => a.rank - b.rank)
	return if library.length().to_int_wrapping() > limit {
		library.take(limit.to_uint64_wrapping())
	} else {
		library
	}
}
