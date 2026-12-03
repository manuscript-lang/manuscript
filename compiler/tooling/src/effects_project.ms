// MSL116 for a checked project: the effect reach of its callables, read from the call
// edges the checker's HIR records (src/tooling/lint_effects.c).
import (
	declared_effects from "./doc_comment.ms",
	Directives,
	SourceLines,
	directives_above,
	directives_header,
	source_lines from "./effect_directives.ms",
	ReachEdge,
	ReachNode,
	ReachScope,
	reach_message,
	reach_violations from "./effects_reach.ms",
	line_of_offset from "./lint_effects.ms",
	LintFinding, lint_fix from "./lint_finding.ms",
	HK_CALL, HK_PRINT, HirModule from "@hir/hir.ms",
	Package from "@project/attach.ms",
	ProjectGraph from "@syntax/graph.ms",
)

// A finding and the module (by index in the graph) it is in.
export type ProjectFinding {
	module Int
	finding LintFinding
}

// The name a declaration is written with: the checker prefixes it with its module
// (`m0__area`) and suffixes an instance with its arguments (`__M3`); a method reads
// `Type.name`.
fn written_name(name String) String {
	var shown = name.clone()

	if shown.starts_with("m") {
		marker := shown.index_of("__")
		if marker != null and marker > 1 and shown.slice(
			1,
			marker,
		).parse_int() != null {
			shown = shown.slice(marker + 2, shown.length()).clone()
		}
	}

	cut := shown.index_of("__M")
	if cut != null { shown = shown.slice(0, cut).clone() }
	return shown.replace("__", ".")
}

fn scope_of(found Directives) ReachScope {
	return ReachScope(found.has_allow, found.allow.clone())
}

// The offset a violation's `--fix` inserts at: the start of the declaration's line,
// with the line's indentation and ending.
fn allow_fix(
	source String,
	lines SourceLines,
	decl_pos UInt32,
	effect,
	code String,
	pos UInt32,
	message String,
) LintFinding {
	line := line_of_offset(lines, decl_pos.to_int()) - 1
	at := lines.starts[line]
	text := lines.texts[line]
	indent := text.slice(0, text.length() - text.trim_start().length()).clone()
	eol := if source.contains(
		"\r\n"
	) { "\r\n" } else { "\n" }
	insert := at.to_uint32() or 0
	return lint_fix(
		code,
		pos,
		message,
		insert,
		insert,
		f"{indent}// ms: allow_effect {effect}{eol}",
	)
}

// A call written in a parameter default of the callable `owner`.
type DefaultUse {
	owner, target, file Int
	start UInt32
}

fn add_edge(var nodes List[ReachNode], owner, target Int, pos UInt32) Void {
	for e in nodes[owner].edges {
		if e.callee == target { return }
	}
	nodes[owner].edges.append(ReachEdge(target, pos))
}

type Site {
	node, file Int
	start, end UInt32
}

// Every MSL116 finding of the project modules of `graph`.
// The effects the fetched package holding `path` declares, or an absent scope for a
// file of the project itself or of a workspace member.
fn package_cap(packages List[Package], path String) ReachScope {
	for package in packages {
		if not package.member and path.starts_with(f"{package.root}/") {
			return ReachScope(true, package.manifest.effects.clone())
		}
	}
	return ReachScope()
}

// `packages` are the ones the project attached: a callable of a fetched package may
// reach only the effects that package's manifest declares.
export fn lint_project_effects(
	graph ProjectGraph,
	hir HirModule,
	packages List[Package] = [],
) List[ProjectFinding] {
	var lines = List[SourceLines]()
	var headers = List[Directives]()

	for m in graph.modules {
		lines.append(source_lines(m.source))
		headers.append(directives_header(lines[lines.length() - 1]))
	}

	var nodes = List[ReachNode]()
	var sites = List[Site]()
	var by_func = Map[UInt32, Int]()

	for f in hir.funcs {
		file := f.span.file.to_int()
		if file >= graph.modules.length() or f.synthetic { continue }
		if f.name.starts_with(
			"."
		) or f.name.starts_with("__ms_") { continue }

		module := graph.modules[file]
		label := written_name(f.name)

		if module.is_stdlib {
			declared := declared_effects(module.source, f.span.start.to_int())
			by_func.add(f.id, nodes.length())
			nodes.append(
				ReachNode(
					label: label.clone(),
					file: module.path.clone(),
					pos: f.span.start,
					project: false,
					entry: false,
					declared: declared,
				)
			)
			continue
		}

		cap := package_cap(packages, module.path)
		above := directives_above(
			lines[file],
			line_of_offset(lines[file], f.span.start.to_int()),
		)
		var declared = above.declared.clone()
		if f.is_extern and declared.is_empty() { declared.append("ffi") }
		by_func.add(f.id, nodes.length())
		sites.append(Site(nodes.length(), file, f.span.start, f.span.end))
		nodes.append(
			ReachNode(
				label: label.clone(),
				file: module.path.clone(),
				pos: f.span.start,
				project: true,
				entry: label == "main" and not cap.present,
				declared: declared,
				allow_fn: scope_of(above),
				allow_file: scope_of(headers[file]),
				cap: cap,
			)
		)
	}

	// Where each project callable's body starts: a call written before it sits in a
	// parameter default, which belongs to the callers that omit the argument.
	var body_starts = Map[Int, UInt32]()
	for f in hir.funcs {
		if f.body != 0 and by_func.get(f.id) != null {
			body_starts.add(by_func.get(f.id) or 0, hir.spans[f.body.to_int()].start)
		}
	}

	var print_node = -1
	var defaults = List[DefaultUse]()

	for n in 1..hir.tags.length() {
		site := hir.spans[n]
		if hir.tags[n] != HK_CALL and hir.tags[n] != HK_PRINT { continue }

		var owner = -1
		var best = -1

		for s in sites {
			if (
				s.file == site.file.to_int()
				and s.start <= site.start
				and site.start < s.end
				and s.start.to_int() >= best
			) {
				owner = s.node
				best = s.start.to_int()
			}
		}

		if owner < 0 { continue }

		var target = -1

		if hir.tags[n] == HK_PRINT {
			if print_node < 0 {
				print_node = nodes.length()
				nodes.append(
					ReachNode(
						label: "print",
						file: "",
						pos: 0,
						project: false,
						entry: false,
						declared: ["std.console.write"],
					)
				)
			}

			target = print_node
		} else {
			target = by_func.get(hir.a[n]) or -1
		}

		if target < 0 { continue }

		if site.start < (body_starts.get(owner) or 0) {
			defaults.append(DefaultUse(owner, target, site.file.to_int(), site.start))
			continue
		}

		add_edge(nodes, owner, target, site.start)

		if hir.tags[n] == HK_CALL and nodes[target].project {
			at := hir.b[n].to_int()

			for k in 0..hir.extra[at].to_int() {
				arg := hir.extra[at + 1 + k].to_int()
				for d in defaults {
					if (
						d.owner == target
						and hir.spans[
							arg
						].file.to_int() == d.file
						and hir.spans[arg].start <= d.start
						and d.start < hir.spans[arg].end
					) {
						add_edge(nodes, owner, d.target, site.start)
					}
				}
			}
		}
	}

	var found = List[ProjectFinding]()

	for v in reach_violations(nodes) {
		file := sites.filter(s => s.node == v.node)[0].file
		message := reach_message(v)
		finding := if v.package_cap {
			LintFinding(code: "MSL116", message: message, start: v.pos, end: v.pos)
		} else {
			allow_fix(
				graph.modules[file].source,
				lines[file],
				v.decl_pos,
				v.effect,
				"MSL116",
				v.pos,
				message,
			)
		}
		found.append(ProjectFinding(file, finding))
	}

	return found
}
