// The steps of one callable, in order: its calls, branches, loops, matches, closures,
// scopes that close a resource, and exits (src/tooling/flow.c).
import (
	TypeIndex,
	callee_at,
	closer_types,
	tag_at,
	type_at,
	type_indexes from "./lint_types.ms",
	children from "./lint_walk.ms",
	MapModel, fact_at, written_name from "./map_facts.ms",
	find_entity, head_node from "./map_views.ms",
	NODE_CAP, ViewNode, ViewResult, view_leaf from "./view_tree.ms",
	HK_INDIRECT_CALL, HirModule from "@hir/hir.ms",
	Ast,
	NK_ASSIGN,
	NK_ASSIGN_TARGET,
	NK_BLOCK,
	NK_BREAK,
	NK_CALL,
	NK_CALL_EXPR,
	NK_CONTINUE,
	NK_EXPR_STMT,
	NK_FOR,
	NK_IF,
	NK_LAMBDA,
	NK_LET,
	NK_MATCH,
	NK_MEMBER,
	NK_RETURN,
	NK_TRY,
	NK_TYPED_BIND,
	NK_VAR,
	NK_WHILE from "@syntax/ast.ms",
	ProjectGraph from "@syntax/graph.ms",
)

// What building the steps of one callable reads.
type Flow {
	ast Ast
	source, file String
	index TypeIndex
	hir HirModule
	paths List[String]
	closers Set[String]
	keys Map[String, String]
	// The written result type of each project callable, by key.
	results Map[String, String]
}

// A `?` seen and not yet written onto the call it applies to.
type Seen {
	pending_try Bool = false
}

// `@std/core.ms` read as `core`.
fn module_stem(path String) String {
	cut := path.last_index_of("/") or -1
	stem := path.slice(cut + 1, path.length())
	return if stem.ends_with(".ms") {
		stem.slice(0, stem.length() - 3).clone()
	} else {
		stem.clone()
	}
}

fn name_of(flow Flow, id UInt32) String => flow.ast.strings.get(id).clone()

fn line_number(flow Flow, offset UInt32) Int {
	var line = 1
	bytes := flow.source.view_bytes()
	for i in 0..offset.to_int() {
		if bytes[i] == 10 { line += 1 }
	}
	return line
}

// The trimmed source line holding `offset`, without a trailing `:`.
fn source_line(flow Flow, offset UInt32) String {
	bytes := flow.source.view_bytes()
	var from = offset.to_int()
	var to = from
	while from > 0 and bytes[from - 1] != 10 {
		from -= 1
	}
	while to < bytes.length() and bytes[to] != 10 {
		to += 1
	}

	text := flow.source.slice(from, to).trim().clone()
	return if text.ends_with(":") {
		text.slice(0, text.length() - 1).trim().clone()
	} else {
		text
	}
}

fn step(flow Flow, kind, label String, at UInt32) ViewNode {
	return ViewNode(
		label: label.clone(),
		kind: kind.clone(),
		file: flow.file.clone(),
		line: line_number(flow, at),
	)
}

fn base_name(ty String) String {
	cut := ty.index_of("[") or ty.length()
	return ty.slice(0, cut).clone()
}

fn type_of(flow Flow, id UInt32) String {
	span := flow.ast.span(id)
	return type_at(flow.index, span.start, span.end)
}

// The type of a method's receiver as written: a Result keeps the error type its
// project callee declares.
fn receiver_type(flow Flow, id UInt32) String {
	shown := type_of(flow, id)
	if not shown.ends_with("!") { return shown }

	span := flow.ast.span(id)
	target := callee_at(flow.index, span.start, span.end)
	if target == null { return shown }

	func := flow.hir.funcs[target.to_int()]
	cfile := func.span.file.to_int()
	if cfile >= flow.paths.length() or flow.paths[cfile].is_empty() { return shown }

	key := flow.keys.get(f"{flow.paths[cfile]}:{func.span.start}") or ""
	return (flow.results.get(key) or shown).clone()
}

// The step of call node `id`, or none for a constructor.
fn call_step(flow Flow, id UInt32) ViewNode? {
	ast := flow.ast
	tag := ast.tag(id)
	span := ast.span(id)
	callee := ast.lhs(id)
	member := tag == NK_CALL_EXPR and ast.tag(callee) == NK_MEMBER
	method := if member { name_of(flow, ast.rhs(callee)) } else { "" }
	target := callee_at(flow.index, span.start, span.end)

	if target != null {
		func := flow.hir.funcs[target.to_int()]
		cfile := func.span.file.to_int()

		if cfile < flow.paths.length() and not flow.paths[cfile].is_empty() {
			key := flow.keys.get(f"{flow.paths[cfile]}:{func.span.start}")

			if key != null {
				cut := (key.last_index_of("#") or -1) + 1
				label := key.slice(cut, key.length())
				return ViewNode(
					label: f"call {label}",
					kind: "call",
					reference: key.clone(),
				)
			}
		}

		if member {
			owner := receiver_type(flow, ast.lhs(callee))
			return ViewNode(label: f"call {owner}.{method}", kind: "native")
		}

		pieces := written_name(func.name)
		stem := module_stem(flow.hir.source_files[cfile])
		return ViewNode(label: f"call {stem}.{pieces}", kind: "native")
	}

	if member {
		owner := receiver_type(flow, ast.lhs(callee))
		if owner.is_empty() { return null }

		return ViewNode(label: f"call {owner}.{method}", kind: "native")
	}

	name := if tag == NK_CALL { name_of(flow, callee) } else { "" }
	if name == "print" { return ViewNode(label: "call core.print", kind: "native") }
	if name.is_empty() or name.to_bytes()[0] < 97 { return null }

	// A name that holds a function value.
	if tag_at(flow.index, span.start, span.end) != HK_INDIRECT_CALL { return null }

	return ViewNode(label: "call indirect", kind: "native")
}

fn push_kids(var node ViewNode, nodes List[ViewNode]) Void {
	node.kids.extend(nodes.clone())
}

// The steps of the calls and closures inside expression `id`: arguments come before the
// call they belong to, and a closure argument hangs under that call.
fn events(flow Flow, var seen Seen, id UInt32, var out List[ViewNode]) Void {
	if id == 0 { return }

	ast := flow.ast
	tag := ast.tag(id)

	if tag == NK_TRY {
		seen.pending_try = true
		events(flow, seen, ast.lhs(id), out)
		return
	}

	if tag == NK_MATCH {
		events(flow, seen, ast.lhs(id), out)

		at := ast.rhs(id).to_int()
		for arm in 0..ast.extra[at].to_int() {
			events(flow, seen, ast.extra[at + 2 + arm * 2], out)
		}
		return
	}

	if tag == NK_LAMBDA {
		var node = step(
			flow,
			"closure",
			f"closure {source_line(flow, ast.span(id).start)}",
			ast.span(id).start,
		)
		var inside = List[ViewNode]()
		events(flow, seen, ast.rhs(id), inside)
		push_kids(node, inside)
		out.append(node)
		return
	}

	if tag != NK_CALL and tag != NK_CALL_EXPR {
		for child in children(ast, id) {
			if child != 0 { events(flow, seen, child, out) }
		}
		return
	}

	built := call_step(flow, id)

	if built == null {
		for child in children(ast, id) {
			if child != 0 { events(flow, seen, child, out) }
		}
		return
	}

	var node = built.clone()
	node.file = flow.file.clone()
	node.line = line_number(flow, ast.span(id).start)

	if seen.pending_try {
		node.label = f"try {node.label}"
		node.kind = "try"
		seen.pending_try = false
	}

	var inside = List[ViewNode]()
	for child in children(ast, id) {
		if child != 0 { events(flow, seen, child, inside) }
	}

	var closures = List[ViewNode]()

	for n in inside {
		if n.kind == "closure" {
			closures.append(n.clone())
		} else {
			out.append(n.clone())
		}
	}

	push_kids(node, closures)
	out.append(node)
}

fn events_of(flow Flow, var seen Seen, id UInt32, var out List[ViewNode]) Void {
	events(flow, seen, id, out)

	if seen.pending_try {
		out.append(step(flow, "try", "try", flow.ast.span(id).start))
		seen.pending_try = false
	}
}

fn statements(flow Flow, block UInt32) List[UInt32] {
	if block == 0 { return [] }
	if flow.ast.tag(block) == NK_BLOCK { return children(flow.ast, block) }

	return [block]
}

fn suffix_exit(node, child ViewNode) Bool {
	return child.kind == "exit" and node.label.ends_with(child.label)
}

fn match_node(flow Flow, var seen Seen, id, at UInt32) ViewNode {
	ast := flow.ast
	var node = step(flow, "match", source_line(flow, at), at)
	table := ast.rhs(id).to_int()

	for arm in 0..ast.extra[table].to_int() {
		pattern := ast.extra[table + 1 + arm * 2]
		body := ast.extra[table + 2 + arm * 2]
		start := ast.span(pattern).start
		var child = step(flow, "arm", source_line(flow, start), start)
		var steps = List[ViewNode]()

		if ast.tag(body) == NK_BLOCK {
			body_steps(flow, seen, statements(flow, body), steps)
		} else {
			events_of(flow, seen, body, steps)
		}

		for s in steps {
			if not suffix_exit(child, s) {
				child.kids.append(s.clone())
			}
		}
		node.kids.append(child)
	}

	return node
}

// The steps of statement `id`.
fn statement(flow Flow, var seen Seen, id UInt32, var out List[ViewNode]) Void {
	ast := flow.ast
	tag := ast.tag(id)
	at := ast.span(id).start

	if tag == NK_EXPR_STMT {
		inner := ast.lhs(id)
		inner_tag := ast.tag(inner)

		if inner_tag == NK_IF or inner_tag == NK_MATCH {
			statement(flow, seen, inner, out)
			return
		}

		events_of(flow, seen, inner, out)
		return
	}

	if tag == NK_IF or tag == NK_WHILE or tag == NK_FOR {
		is_loop := tag != NK_IF
		var value = ast.lhs(id)
		if tag == NK_FOR { value = ast.extra[ast.rhs(id).to_int()] }
		events_of(flow, seen, value, out)

		var node = step(
			flow,
			if is_loop { "loop" } else { "branch" },
			source_line(flow, at),
			at,
		)
		var then_block = ast.rhs(id)
		var other UInt32 = 0

		if tag == NK_IF {
			then_block = ast.extra[ast.rhs(id).to_int()]
			other = ast.extra[ast.rhs(id).to_int() + 1]
		}

		if tag == NK_FOR { then_block = ast.extra[ast.rhs(id).to_int() + 1] }

		var body = List[ViewNode]()
		body_steps(flow, seen, statements(flow, then_block), body)
		for s in body {
			if not suffix_exit(node, s) {
				node.kids.append(s.clone())
			}
		}
		out.append(node)

		if other != 0 {
			var else_node = ViewNode(label: "else", kind: "branch")
			var rest = List[ViewNode]()
			body_steps(flow, seen, statements(flow, other), rest)
			push_kids(else_node, rest)
			out.append(else_node)
		}

		return
	}

	if tag == NK_BREAK or tag == NK_CONTINUE {
		out.append(
			step(
				flow,
				"exit",
				if tag == NK_CONTINUE { "continue" } else { "break" },
				at,
			)
		)
		return
	}

	var value UInt32 = 0
	if tag == NK_RETURN {
		value = ast.lhs(id)
	}
	if tag == NK_LET or tag == NK_VAR or tag == NK_ASSIGN {
		value = ast.rhs(id)
	}

	if tag == NK_ASSIGN_TARGET {
		events_of(flow, seen, ast.lhs(id), out)
		value = ast.rhs(id)
	}

	if tag == NK_TYPED_BIND { value = ast.extra[ast.rhs(id).to_int() + 2] }

	if value != 0 and ast.tag(value) == NK_MATCH {
		events_of(flow, seen, ast.lhs(value), out)
		out.append(match_node(flow, seen, value, at))
	} else {
		events_of(flow, seen, value, out)
	}

	if tag == NK_RETURN {
		out.append(step(flow, "exit", source_line(flow, at), at))
	}
}

fn is_scoped(flow Flow, id UInt32) Bool {
	ast := flow.ast
	tag := ast.tag(id)
	if tag != NK_LET and tag != NK_VAR and tag != NK_TYPED_BIND { return false }

	value := if tag == NK_TYPED_BIND {
		ast.extra[ast.rhs(id).to_int() + 2]
	} else {
		ast.rhs(id)
	}
	return value != 0 and flow.closers.contains(base_name(type_of(flow, value)))
}

fn body_steps(
	flow Flow,
	var seen Seen,
	list List[UInt32],
	var out List[ViewNode],
) Void {
	for i in 0..list.length() {
		if not is_scoped(flow, list[i]) {
			statement(flow, seen, list[i], out)
			continue
		}

		at := flow.ast.span(list[i]).start
		var node = step(flow, "scope", f"{source_line(flow, at)}  [closed on exit]", at)
		var inside = List[ViewNode]()
		statement(flow, seen, list[i], inside)
		body_steps(flow, seen, (i + 1..list.length()).map(k => list[k]), inside)
		push_kids(node, inside)
		out.append(node)
		return
	}
}

// Gives each callable of `model` its steps. `paths` names each module of the checked
// project as the facts do (empty for one outside the project).
export fn attach_flow(
	var model MapModel,
	graph ProjectGraph,
	hir HirModule,
	paths List[String],
) Void {
	indexes := type_indexes(hir)
	closers := closer_types(hir)
	var keys = Map[String, String]()
	var results = Map[String, String]()

	for f in model.facts {
		keys.add(f"{f.file}:{f.from}", f.key.clone())
		results.add(f.key.clone(), f.result.ty.clone())
	}

	if graph.modules.is_empty() { return }

	var flow = Flow(
		graph.modules[0].ast.clone(),
		"",
		"",
		TypeIndex(Map[Int, String]()),
		hir.clone(),
		paths.clone(),
		closers.clone(),
		keys.clone(),
		results.clone(),
	)

	for m in 0..graph.modules.length() {
		if paths[m].is_empty() or m >= indexes.length() { continue }

		module := graph.modules[m]
		flow.ast = module.ast.clone()
		flow.source = module.source.clone()
		flow.file = paths[m].clone()
		flow.index = indexes[m].clone()

		for i in 0..model.facts.length() {
			if (
				model.facts[i].file != paths[m]
				or (
					model.facts[i].kind != "fn"
					and model.facts[i].kind != "method"
					and model.facts[i].kind != "test"
				)
			) { continue }

			for decl in module.ast.decls {
				if module.ast.span(
					decl
				).start.to_int() != model.facts[i].from { continue }

				var seen = Seen()
				var out = List[ViewNode]()
				body := children(module.ast, decl)
				body_steps(flow, seen, statements(flow, body.first() or 0), out)
				model.facts[i].flow = out
			}
		}
	}
}

type Expander {
	depth Int
	count, skipped Int = 0
}

fn fact_flow(model MapModel, key String) List[ViewNode] {
	at := fact_at(model, key)
	if at == null { return [] }

	return model.facts[at].flow.clone()
}

fn expand(
	model MapModel,
	nodes List[ViewNode],
	level Int,
	var path List[String],
	var x Expander,
	var out List[ViewNode],
) Void {
	for n in nodes {
		if x.count >= NODE_CAP {
			x.skipped += 1
			continue
		}

		x.count += 1

		var copy = ViewNode(
			label: n.label.clone(),
			kind: n.kind.clone(),
			reference: n.reference.clone(),
			file: n.file.clone(),
			line: n.line,
		)
		expand(model, n.kids, level, path, x, copy.kids)

		if not n.reference.is_empty() and level < x.depth {
			if path.contains(n.reference) {
				copy.kids.append(view_leaf("(cycle)"))
			} else {
				path.append(n.reference.clone())
				expand(
					model,
					fact_flow(model, n.reference),
					level + 1,
					path,
					x,
					copy.kids,
				)
				path.pop()
			}
		}

		out.append(copy)
	}
}

fn plain(n ViewNode, kids List[ViewNode]) ViewNode {
	return ViewNode(
		label: n.label.clone(),
		kind: n.kind.clone(),
		file: n.file.clone(),
		line: n.line,
		kids: kids.clone(),
	)
}

// Keeps the scopes, and the exits and `?` inside them.
fn prune_scopes(nodes List[ViewNode], in_scope Bool) List[ViewNode] {
	var out = List[ViewNode]()

	for n in nodes {
		kids := prune_scopes(n.kids, in_scope or n.kind == "scope")
		exit := in_scope and (n.kind == "exit" or n.kind == "try")
		if n.kind == "scope" or exit or not kids.is_empty() {
			out.append(plain(n, kids))
		}
	}

	return out
}

// Keeps the spawned tasks and the steps that lead to them.
fn prune_tasks(nodes List[ViewNode]) List[ViewNode] {
	var out = List[ViewNode]()

	for n in nodes {
		if n.kind == "spawn" {
			out.append(n.clone())
			continue
		}

		kids := prune_tasks(n.kids)
		if not kids.is_empty() { out.append(plain(n, kids)) }
	}

	return out
}

// `flow`, `scope` or `tasks`: the steps of one callable, `depth` levels down its calls.
export fn flow_view(model MapModel, view, entity String, depth Int) ViewResult {
	if entity.is_empty() {
		return ViewResult(
			view_leaf(""),
			f"{view} needs --entity; name a function or method (ms map --view review lists the public surface)",
		)
	}

	found := find_entity(model, entity)
	if found.index < 0 { return ViewResult(view_leaf(""), found.error) }

	f := model.facts[found.index]
	var x = Expander(depth)
	var root = view_leaf(f"{view.upper()} VIEW")
	var body = List[ViewNode]()
	expand(model, f.flow, 1, [f.key.clone()], x, body)
	if view == "scope" { body = prune_scopes(body, false) }
	if view == "tasks" { body = prune_tasks(body) }

	var header = head_node(f)
	header.kids = body
	if header.kids.is_empty() {
		header.kids.append(view_leaf("none"))
	}
	root.kids.append(header)

	if x.skipped > 0 {
		root.omitted = x.skipped
		root.kids.append(
			view_leaf(
				f"+{x.skipped} more (output capped at {NODE_CAP} nodes)"
			)
		)
	}

	return ViewResult(root, "")
}
