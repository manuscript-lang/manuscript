// MSL116 for a checked project: the effect reach of its callables, read from the call
// edges the checker's HIR records (src/tooling/lint_effects.c).
import (
	Bytes from "@std/bytes.ms",

	declared_effects_in from "./doc_comment.ms",
	Directives,
	SourceLines,
	directives_above,
	directives_header,
	line_of_offset,
	source_lines from "./effect_directives.ms",
	ReachEdge,
	ReachNode,
	ReachScope,
	reach_message,
	reach_violations from "./effects_reach.ms",
	LintFinding, lint_fix from "./lint_finding.ms",
	HK_CALL,
	HK_IFACE_BOX,
	HK_IFACE_CALL,
	HK_INLINE_SCOPE,
	HK_PRINT,
	HirFunc,
	HirModule from "@hir/hir.ms",
	Package from "@project/attach.ms",
	ProjectGraph from "@syntax/graph.ms",
)

// A finding and the module (by index in the graph) it is in.
export type ProjectFinding {
	module Int
	finding LintFinding
}

// Where the instance suffix `__M<ids>` starts in `name`, if it has one: the checker
// writes the type arguments' ids after `__M`, so a name like `parse__Mode` has none.
fn instance_cut(name &String) Int? {
	cut := name.index_of("__M")
	if cut == null { return null }

	bytes := name.view_bytes()
	after := cut + 3
	if after >= bytes.length() or not is_key_byte(bytes, after.to_int_wrapping()) {
		return null
	}

	return cut.to_int_wrapping()
}

fn is_key_byte(bytes &Bytes, at Int) Bool {
	c := bytes.get(at.to_uint64_wrapping()).to_int()
	if c >= 48 and c <= 57 { return true }

	return (
		c == 95 and at + 1 < bytes.length().to_int_wrapping()
		and bytes.get((at + 1).to_uint64_wrapping()).to_int() >= 48
		and bytes.get((at + 1).to_uint64_wrapping()).to_int() <= 57
	)
}

// The name a declaration is written with: the checker prefixes it with its module
// (`m0__area`) and suffixes an instance with its arguments (`__M3`); a method reads
// `Type.name`.
export fn written_name(name &String) String {
	var shown = name.clone()

	if shown.starts_with("m") {
		marker := shown.index_of("__")
		if marker != null and marker > 1 and shown.slice(
			1, marker
		).parse_int() != null {
			shown = shown.slice(marker + 2, shown.length()).clone()
		}
	}

	cut := instance_cut(shown)

	if cut != null {
		// The type arguments' key: ids joined by single underscores. What follows is
		// the method of a generic type's instance (`List__M3__push`), if any.
		bytes := shown.view_bytes()
		var end = cut + 3
		while end < bytes.length().to_int_wrapping() and is_key_byte(bytes, end) {
			end += 1
		}
		shown = (
			shown.slice(0, cut.to_uint64_wrapping())
			+ shown.slice(end.to_uint64_wrapping(), shown.length())
		)
	}

	return shown.replace("__", ".")
}

fn scope_of(found &Directives) ReachScope {
	return ReachScope(found.has_allow, found.allow.clone())
}

// The offset a violation's `--fix` inserts at: the start of the declaration's line,
// with the line's indentation and ending.
fn allow_fix(
	source &String, lines &SourceLines, decl_pos UInt32, effect, code &String,
	pos UInt32, message &String
) LintFinding {
	line := line_of_offset(lines, decl_pos.to_int()) - 1
	at := lines.starts[line]
	text := lines.texts[line]
	indent := text.slice(0, text.length() - text.trim_start().length()).clone()
	eol := if source.contains("\r\n") { "\r\n" } else { "\n" }
	insert := at.to_uint32() or 0
	return lint_fix(
		code, pos, message, insert, insert, f"{indent}// ms: allow_effect {effect}{eol}"
	)
}

fn add_edge(var nodes &List[ReachNode], owner, target Int, pos UInt32) Void {
	for e in nodes[owner].edges {
		if e.callee == target { return }
	}
	nodes[owner].edges.append(ReachEdge(target, pos))
}

type Site {
	node, file Int
	start, end UInt32
}

// The node of the callable whose body made HIR node `n`, or -1 for a node outside every
// project body (a constant, a standard-library body). `bodies` are the functions by the
// first node of their bodies.
fn owner_of(
	hir &HirModule, n Int, bodies &List[HirFunc], by_func &Map[UInt32, Int]
) Int {
	var low = 0
	var high = bodies.length()

	while low < high.to_int_wrapping() {
		mid := (low + high.to_int_wrapping()) / 2

		if bodies[mid].nodes_from.to_int() <= n {
			low = mid + 1
		} else {
			high = mid.to_uint64_wrapping()
		}
	}

	if low == 0 { return -1 }

	f := bodies[low - 1]
	if n >= f.nodes_to.to_int() or hir.spans[n].file != f.span.file { return -1 }

	return by_func.get(f.id) or -1
}

// The callable node `call` (a call, an interface call or a `print`) reaches, added to
// `nodes` for `print`.
fn target_of(
	hir &HirModule, call Int, by_func &Map[UInt32, Int], var nodes &List[ReachNode],
	var print_node &Int
) Int {
	if hir.tags[call] == HK_IFACE_CALL {
		return by_func.get(hir.extra[hir.b[call].to_int() + 1]) or -1
	}
	if hir.tags[call] != HK_PRINT {
		return by_func.get(hir.a[call]) or -1
	}

	if print_node < 0 {
		print_node = nodes.length().to_int_wrapping()
		nodes.append(ReachNode(
			label: "print", file: "", pos: 0, project: false, entry: false,
			declared: ["std.console.write"]
		))
	}

	return print_node
}

// The edges from `owner` for `call`, written at `pos`: the callee, and the calls its
// omitted arguments' defaults make, which run in the caller's frame. `seen` holds the
// defaults already followed, so mutually recursive defaults end.
fn add_call_edges(
	hir &HirModule, call, owner Int, pos UInt32, by_func &Map[UInt32, Int],
	var nodes &List[ReachNode], var print_node &Int, var seen &Set[Int]
) Void {
	target := target_of(hir, call, by_func, nodes, print_node)
	if target < 0 { return }

	add_edge(nodes, owner, target, pos)
	if hir.tags[call] != HK_CALL { return }

	at := hir.b[call].to_int()

	for k in 0..hir.extra[at].to_int() {
		var root = hir.extra[at + 1 + k]
		if hir.tags[root.to_int()] == HK_INLINE_SCOPE { root = hir.b[root.to_int()] }

		first := hir.default_first.get(root)
		if first == null or seen.contains(root.to_int()) { continue }

		seen.add(root.to_int())
		for m in first.to_int()..root.to_int() + 1 {
			if hir.tags[m] == HK_CALL or hir.tags[m] == HK_PRINT {
				add_call_edges(hir, m, owner, pos, by_func, nodes, print_node, seen)
			}
		}
	}
}

// Replaces each edge to a generic's instance, in a callable that is not one, by the
// edges of the instance, written where the call is.
fn splice_instances(var nodes &List[ReachNode], instances &Set[Int]) Void {
	if instances.is_empty() { return }

	for i in 0..nodes.length().to_int_wrapping() {
		if instances.contains(i) { continue }

		var edges = List[ReachEdge]()

		for edge in nodes[i].edges {
			var seen = Set[Int]()
			splice_edge(nodes, instances, edge.callee, edge.pos, seen, edges)
		}

		nodes[i].edges = edges
	}
}

fn splice_edge(
	nodes &List[ReachNode], instances &Set[Int], callee Int, pos UInt32,
	var seen &Set[Int], var out &List[ReachEdge]
) Void {
	if not instances.contains(callee) {
		for e in out {
			if e.callee == callee { return }
		}
		out.append(ReachEdge(callee, pos))
		return
	}

	if seen.contains(callee) { return }

	seen.add(callee)
	for edge in nodes[callee].edges {
		splice_edge(nodes, instances, edge.callee, pos, seen, out)
	}
}

// Every MSL116 finding of the project modules of `graph`.
// The effects the fetched package holding `path` declares, or an absent scope for a
// file of the project itself or of a workspace member.
fn package_cap(packages &List[Package], path &String) ReachScope {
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
	graph &ProjectGraph, hir &HirModule, packages &List[Package] = []
) List[ProjectFinding] {
	var lines = List[SourceLines]()
	var headers = List[Directives]()

	for m in graph.modules {
		lines.append(source_lines(m.source))
		headers.append(directives_header(lines[lines.length() - 1]))
	}

	var nodes = List[ReachNode]()
	var sites = List[Site]()
	var instances = Set[Int]()
	var by_func = Map[UInt32, Int]()

	for f in hir.funcs {
		file := f.span.file.to_int()
		if file >= graph.modules.length().to_int_wrapping() or f.synthetic { continue }

		module := graph.modules[file]
		label := written_name(f.name)

		// A closure is part of the callable that writes it.
		if label.starts_with(".") or label.starts_with("__ms_") { continue }

		if module.is_stdlib {
			declared := declared_effects_in(lines[file], f.span.start.to_int())
			by_func.add(f.id, nodes.length().to_int_wrapping())
			nodes.append(ReachNode(
				label: label.clone(), file: module.path.clone(), pos: f.span.start,
				project: false, entry: false, declared: declared
			))
			continue
		}

		// A generic's instance is part of its callers: they reach what it reaches, and
		// only a call from non-generic code is a finding.
		is_instance := instance_cut(f.name) != null
		cap := package_cap(packages, module.path)
		above := directives_above(
			lines[file], line_of_offset(lines[file], f.span.start.to_int())
		)
		var declared = above.declared.clone()
		if f.is_extern and declared.is_empty() { declared.append("ffi") }
		by_func.add(f.id, nodes.length().to_int_wrapping())
		if is_instance {
			instances.add(nodes.length().to_int_wrapping())
		}
		sites.append(
			Site(
				nodes.length().to_int_wrapping(), file, f.span.start, f.span.end
			)
		)
		nodes.append(ReachNode(
			label: label.clone(), file: module.path.clone(), pos: f.span.start,
			project: not is_instance, entry: label == "main" and not cap.present,
			declared: declared, allow_fn: scope_of(above),
			allow_file: scope_of(headers[file]), cap: cap
		))
	}

	// The nodes of a parameter default's value belong to the calls that omit the
	// argument, not to the callable that declares it.
	var in_default = Set[Int]()
	for root in hir.default_first.keys() {
		for m in (hir.default_first.get(root) or 0).to_int()..root.to_int() + 1 {
			in_default.add(m)
		}
	}

	var bodies = hir.funcs.filter(f => f.nodes_to > f.nodes_from)
	bodies.sort((a, b) => a.nodes_from.to_int() - b.nodes_from.to_int())

	var print_node = -1

	for n in 1..hir.tags.length().to_int_wrapping() {
		tag := hir.tags[n]
		if (
			tag != HK_CALL and tag != HK_PRINT and tag != HK_IFACE_CALL
			and tag != HK_IFACE_BOX
		) {
			continue
		}
		if in_default.contains(n) { continue }

		site := hir.spans[n]
		owner := owner_of(hir, n, bodies, by_func)
		if owner < 0 { continue }

		if tag == HK_IFACE_BOX {
			// Boxing a value makes its methods callable through the interface.
			for method in hir.iface_box_methods.get(n.to_uint32() or 0) or [] {
				target := by_func.get(method) or -1
				if target >= 0 { add_edge(nodes, owner, target, site.start) }
			}

			continue
		}

		var reached = Set[Int]()
		add_call_edges(hir, n, owner, site.start, by_func, nodes, print_node, reached)
	}

	splice_instances(nodes, instances)

	var found = List[ProjectFinding]()

	for v in reach_violations(nodes) {
		file := sites.filter(s => s.node == v.node)[0].file
		message := reach_message(v)
		finding := if v.package_cap {
			LintFinding(code: "MSL116", message: message, start: v.pos, end: v.pos)
		} else {
			allow_fix(
				graph.modules[file].source, lines[file], v.decl_pos, v.effect, "MSL116",
				v.pos, message
			)
		}
		found.append(ProjectFinding(file, finding))
	}

	return found
}
