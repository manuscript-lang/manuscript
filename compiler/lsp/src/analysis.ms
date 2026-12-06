// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// Checks one open document the way `ms check` checks a file, with every open document's
// text in place of the disk's, and keeps the findings that lie in that document. Port
// of src/lsp/lsp_analysis.c.
import (
	canonicalize from "@std/os/fs.ms",
	normalize from "@std/os/path.ms",

	check_project_hir from "@hir/check_project.ms",
	check_ownership from "@own/check.ms",
	StdParseCache,
	collect_graph_diags,
	load_project_overlay_cached from "@project/loader.ms",
	classify_diag, normalize_diag_phase from "@syntax/diag.ms",
	lex from "@syntax/lexer.ms",
	TK_FSTRING, TK_RSTRING, TK_STRING from "@syntax/token.ms",
	lint_source from "@tooling/lint.ms",
	lint_is_error from "@tooling/lint_rules.ms",
)

// One finding in a document: the byte offsets of the token it names, an error code and
// the message.
export type Finding {
	start, end Int
	code, message String
	severity Int = 1
	source String = "manuscript"
}

// Findings for one open document together with the transitive file paths loaded to
// check it, so unchanged documents whose dependency graph was not touched can skip
// re-analysis.
export type AnalysisResult {
	findings List[Finding]
	deps Set[String]
	has_graph_diags Bool
}

// The path a document is keyed by: what the project loader makes of it.
export fn canonical_path(path String) String {
	return canonicalize(path).get_or(normalize(path))
}

fn is_identifier(b UInt8) Bool {
	return (
		(b >= 48 and b <= 57)
		or (b >= 65 and b <= 90)
		or (b >= 97 and b <= 122)
		or b == 95
	)
}

// Where a finding at `offset` ends: the end of the token holding it. A diagnostic
// inside the interpolation of a text literal covers only the name there, not the rest
// of the literal.
fn finding_end(source String, offset Int) Int {
	tokens := lex(0, source).tokens
	bytes := source.view_bytes()

	for i in 0..tokens.kinds.length() {
		start := tokens.starts[i].to_int()
		end := tokens.ends[i].to_int()
		if offset < start or offset >= end { continue }

		kind := tokens.kinds[i]
		is_text := kind == TK_STRING or kind == TK_FSTRING or kind == TK_RSTRING
		if not is_text or offset == start { return end }

		var name = 0
		while offset + name < end and is_identifier(bytes.get(offset + name)) {
			name += 1
		}
		return if name == 0 { end } else { offset + name }
	}

	// The end of a line has no token of its own: the range covers its newline, as the C
	// server's does.
	if offset < bytes.length() and bytes.get(
		offset
	) == 10 { return offset + 1 }

	return offset
}

// The findings and transitive dependencies of the document at `path`, reusing
// `std_cache` for disk-backed `@std/*` modules.
export fn analyze_cached(
	path String,
	overlay Map[String, String],
	var std_cache StdParseCache,
) AnalysisResult {
	var out = List[Finding]()
	var deps = Set[String]()
	loaded := load_project_overlay_cached(path, overlay, std_cache)
	if loaded.is_error() {
		return AnalysisResult(findings: out, deps: deps, has_graph_diags: true)
	}

	graph := loaded.get()
	for m in graph.modules {
		deps.add(m.path.clone())
	}

	id := graph.path_to_id.get(path)
	if id == null {
		return AnalysisResult(findings: out, deps: deps, has_graph_diags: true)
	}

	var diags = collect_graph_diags(graph)
	has_graph_diags := not diags.is_empty()

	if diags.is_empty() {
		hir := check_project_hir(graph)
		diags = hir.diags.clone()
		if diags.is_empty() {
			diags.append_all(check_ownership(hir).diags.clone())
		}
	}

	source := overlay.get(path) or ""
	var seen = Map[String, Bool]()

	for d in diags {
		if d.span.file != id { continue }

		key := f"{d.span.start}:{d.message}"
		if seen.contains(key) { continue }

		seen[key] = true

		phase := normalize_diag_phase(d.phase)
		code := if d.code != "" {
			d.code.clone()
		} else {
			classify_diag(phase, d.message)
		}
		offset := d.span.start.to_int()
		out.append(
			Finding(
				start: offset,
				end: finding_end(source, offset),
				code: code,
				message: d.message.clone(),
			)
		)
	}

	for item in lint_source(path, source) {
		offset := item.start.to_int()
		out.append(
			Finding(
				start: offset,
				end: finding_end(source, offset),
				code: item.code.clone(),
				message: item.message.clone(),
				severity: if lint_is_error(item.code) { 1 } else { 2 },
				source: "manuscript-lint",
			)
		)
	}

	return AnalysisResult(findings: out, deps: deps, has_graph_diags: has_graph_diags)
}

// The findings of the document at `path` (whose text is `overlay[path]`).
export fn analyze(path String, overlay Map[String, String]) List[Finding] {
	var unused = StdParseCache()
	return analyze_cached(path, overlay, unused).findings
}
