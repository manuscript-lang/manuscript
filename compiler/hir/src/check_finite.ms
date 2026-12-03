// Finite generic applications of type declarations.
//
// A type, enum or interface may mention a generic declaration of the program, itself
// included, only with the type arguments of the application being followed, or the
// instances it asks for would never end: `type Grow[T] { next Grow[List[T]] }` needs
// `Grow[List[T]]`, then `Grow[List[List[T]]]`, and so on. This is the pass of C's
// `check/recursion.c` for declarations.
//
// The graph has one node per declaration and an edge for every mention of a declaration
// in a field, a case field or an operation, with the arguments written there as shapes
// over the owner's parameters. Only nodes that lie on a path to a cycle are walked. The
// walk follows each application from the declaration's own parameters; a mention of a
// declaration that is already being followed must carry the arguments that application
// has, else the mention is reported.
//
// The declarations on the cycle of a reported mention are returned too: instantiating
// them would not end, so the checker leaves them uninstantiated.
import (
	read_fn_param_type_node, read_fn_ret_node from "./check_helpers.ms",
	Checker, NameScope from "./check_state.ms",
	AST_NONE,
	Ast,
	NK_ENUM_DECL,
	NK_FN_DECL,
	NK_INTERFACE_DECL,
	NK_TYPE_DECL,
	NK_TYPE_FN,
	NK_TYPE_REF from "@syntax/ast.ms",
	Span from "@syntax/span.ms",
)

// A written type over a declaration's parameters: `List[Node[T]]` inside `Node[T]` is
// `List` of `S0` of `param:T`. The head names a parameter, a declaration (`S` for a
// record or interface, `E` for an enum, then its id) or a built-in type.
type Shape {
	head String
	args List[Shape]
}

// The declaration a type is written in: its key and parameters. A parameter belongs to
// its declaration, so `T` of one is not `T` of another.
type Owner {
	key String
	params List[String]
}

// One mention of a declaration inside another: the declaration, the arguments written
// there, where, and the member it sits in for the message (`.next`, `.Pair.left`).
type Mention {
	target Int
	args List[Shape]
	pos Span
	member String
}

type Node {
	key, name String
	params List[String]
	mentions List[Mention] = []
	// Whether the node can reach a cycle.
	recursive Bool = false
	// The arguments of the application being followed, shown; empty when none is.
	active List[String] = []
	following Bool = false
	// The record or interface id, when it is one.
	struct_id Int = -1
}

export type FiniteFinding {
	span Span
	message String
}

export type FiniteReport {
	findings List[FiniteFinding] = []
	// The records and interfaces whose instances would never end.
	unbounded List[UInt32] = []
}

type Walk {
	nodes List[Node]
	visited Set[String] = Set[String]()
	// The nodes being followed, outermost first.
	stack List[Int] = []
	reported Set[String] = Set[String]()
	report FiniteReport = FiniteReport()
}

fn shape_of(ast Ast, node UInt32, scope NameScope, owner Owner) Shape {
	if node == AST_NONE { return Shape("", []) }

	if ast.tag(node) == NK_TYPE_FN {
		ex := ast.lhs(node).to_int()
		count := ast.extra[ex].to_int()
		var parts = (0..count).map(
			k => shape_of(ast, ast.extra[ex + 1 + k], scope, owner)
		)
		parts.append(shape_of(ast, ast.rhs(node), scope, owner))
		return Shape("fn", parts)
	}

	if ast.tag(node) != NK_TYPE_REF { return Shape("", []) }

	return reference_shape(ast, node, scope, owner)
}

// A written `Name`, `Name[Args]`, `T?`, `T!` or `A | B`.
fn reference_shape(ast Ast, node UInt32, scope NameScope, owner Owner) Shape {
	name_id := ast.lhs(node)
	ex := ast.rhs(node).to_int()
	has_extra := ex + 1 < ast.extra.length()
	if name_id == 0 and ast.is_union_type(node) {
		return Shape(
			"|",
			[
				shape_of(ast, ast.extra[ex], scope, owner),
				shape_of(ast, ast.extra[ex + 1], scope, owner),
			],
		)
	}
	if name_id == 0 and has_extra and ast.extra[ex] == 2 {
		return Shape("?", [shape_of(ast, ast.extra[ex + 1], scope, owner)])
	}

	if name_id == 0 and has_extra and ast.extra[ex] == 3 {
		var parts = [shape_of(ast, ast.extra[ex + 1], scope, owner)]
		if ex + 2 < ast.extra.length() and ast.extra[ex + 2] != AST_NONE {
			parts.append(shape_of(ast, ast.extra[ex + 2], scope, owner))
		}
		return Shape("!", parts)
	}

	if name_id == 0 { return Shape("", []) }

	name := ast.strings.get(name_id).clone()
	count := if has_extra { ast.extra[ex + 1].to_int() } else { 0 }
	args := (0..count).map(k => shape_of(ast, ast.extra[ex + 2 + k], scope, owner))
	return Shape(head_of(name, scope, owner), args)
}

fn head_of(name String, scope NameScope, owner Owner) String {
	if owner.params.contains(
		name
	) { return f"param:{owner.key}.{name}" }

	sid := scope.structs.get(name)
	if sid != null { return f"S{sid}" }

	eid := scope.enums.get(name)
	if eid != null { return f"E{eid}" }

	return name.clone()
}

fn shown(shape Shape) String {
	if shape.args.is_empty() { return shape.head.clone() }
	return f"{shape.head}[{shape.args.map(a => shown(a)).join(",")}]"
}

// `shape` with each parameter of `params` replaced by the argument in its position.
fn substitute(shape Shape, owner Owner, with List[Shape]) Shape {
	prefix := f"param:{owner.key}."

	if shape.head.starts_with(prefix) {
		at := owner.params.index_of(
			shape.head.slice(prefix.length(), shape.head.length())
		)
		if at != null and at < with.length() { return with[at].clone() }

		return shape.clone()
	}

	return Shape(shape.head.clone(), shape.args.map(a => substitute(a, owner, with)))
}

// A mention for every declaration `shape` names, nested arguments included.
fn collect(
	var walk Walk,
	owner Int,
	shape Shape,
	pos Span,
	member String,
	by_key Map[String, Int],
) Void {
	at := by_key.get(shape.head)
	if at != null {
		walk.nodes[owner].mentions.append(
			Mention(at, shape.args.clone(), pos.clone(), member.clone())
		)
	}
	for arg in shape.args {
		collect(walk, owner, arg, pos, member, by_key)
	}
}

// Where the name of a member starts: its offset in the file, as the parser kept it.
fn name_span(file, start UInt32, name String) Span {
	return Span(file, start, start + (name.length().to_uint32() or 0))
}

fn collect_fields(
	var walk Walk,
	owner Int,
	ast Ast,
	decl UInt32,
	scope NameScope,
	file UInt32,
	by_key Map[String, Int],
) Void {
	ex := ast.rhs(decl).to_int()
	count := ast.extra[ex + 1].to_int()
	written_in := Owner(walk.nodes[owner].key.clone(), walk.nodes[owner].params.clone())

	for i in 0..count {
		name := ast.strings.get(ast.extra[ex + 2 + i * 3]).clone()
		written := shape_of(ast, ast.extra[ex + 3 + i * 3], scope, written_in)
		starts := ex + 2 + count * 3 + i
		pos := name_span(file, ast.extra[starts], name)
		collect(walk, owner, written, pos, f".{name}", by_key)
	}
}

fn collect_cases(
	var walk Walk,
	owner Int,
	ast Ast,
	decl UInt32,
	scope NameScope,
	file UInt32,
	by_key Map[String, Int],
) Void {
	ex := ast.rhs(decl).to_int()
	cases := ast.extra[ex + 1].to_int()
	written_in := Owner(walk.nodes[owner].key.clone(), walk.nodes[owner].params.clone())

	// The offsets follow every case: for each its own, then those of its fields.
	var cursor = ex + 2
	for _c in 0..cases {
		cursor += 2 + ast.extra[cursor + 1].to_int() * 2
	}

	var at = cursor
	cursor = ex + 2

	for _c in 0..cases {
		case_name := ast.strings.get(ast.extra[cursor]).clone()
		count := ast.extra[cursor + 1].to_int()
		at += 1

		for f in 0..count {
			name := ast.strings.get(ast.extra[cursor + 2 + f * 2]).clone()
			written := shape_of(ast, ast.extra[cursor + 3 + f * 2], scope, written_in)
			pos := name_span(file, ast.extra[at + f], name)
			collect(walk, owner, written, pos, f".{case_name}.{name}", by_key)
		}

		at += count
		cursor += 2 + count * 2
	}
}

fn collect_operations(
	var walk Walk,
	owner Int,
	ast Ast,
	decl UInt32,
	scope NameScope,
	by_key Map[String, Int],
) Void {
	ex := ast.rhs(decl).to_int()
	count := ast.extra[ex + 1].to_int()
	written_in := Owner(walk.nodes[owner].key.clone(), walk.nodes[owner].params.clone())

	for i in 0..count {
		method := ast.extra[ex + 2 + i]
		if ast.tag(method) != NK_FN_DECL { continue }

		name := ast.strings.get(ast.lhs(method)).clone()
		mex := ast.rhs(method).to_int()
		pcount := ast.extra[mex + 2].to_int()
		pos := ast.name_span(method).clone()
		member := f".{name}"

		for p in 0..pcount {
			written := shape_of(
				ast,
				read_fn_param_type_node(ast, mex, pcount, p),
				scope,
				written_in,
			)
			collect(walk, owner, written, pos.clone(), member, by_key)
		}

		result := shape_of(ast, read_fn_ret_node(ast, mex, pcount), scope, written_in)
		collect(walk, owner, result, pos, member, by_key)
	}
}

// Marks the nodes that can reach a cycle: removing nodes without outgoing mentions, and
// the mentions of them, leaves exactly those.
fn mark_recursive(var walk Walk) Void {
	for n in 0..walk.nodes.length() { walk.nodes[n].recursive = true }

	var changed = true

	while changed {
		changed = false

		for n in 0..walk.nodes.length() {
			if not walk.nodes[n].recursive { continue }

			live := walk.nodes[n].mentions.filter(m => walk.nodes[m.target].recursive)

			if live.is_empty() {
				walk.nodes[n].recursive = false
				changed = true
			}
		}
	}
}

fn report_mention(var walk Walk, owner Int, mention Mention, target Int) Void {
	site := f"{mention.pos.file}:{mention.pos.start}"
	if walk.reported.contains(site) { return }

	walk.reported.add(site)

	name := walk.nodes[owner].name.clone()
	walk.report.findings.append(
		FiniteFinding(
			mention.pos.clone(),
			f"recursive generic applications must preserve their parameters in {name}{mention.member}; keep the same type arguments in the same positions along a recursive cycle",
		)
	)

	// The cycle is the part of the walk from the declaration mentioned back to here.
	var from = 0
	for s in 0..walk.stack.length() {
		if walk.stack[s] == target { from = s }
	}

	for s in from..walk.stack.length() {
		id := walk.nodes[walk.stack[s]].struct_id
		if id >= 0 { walk.report.unbounded.append(id.to_uint32() or 0) }
	}
}

// Follows the application of node `id` to `args`, comparing every mention of a
// declaration that is being followed with the application followed for it.
fn visit(var walk Walk, id Int, args List[Shape]) Void {
	shown_args := args.map(a => shown(a))
	application := f"{walk.nodes[id].key}[{shown_args.join(",")}]"
	if walk.visited.contains(application) { return }

	walk.visited.add(application)
	walk.nodes[id].following = true
	walk.nodes[id].active = shown_args.clone()
	walk.stack.append(id)

	written_in := Owner(walk.nodes[id].key.clone(), walk.nodes[id].params.clone())
	mentions := walk.nodes[id].mentions.clone()

	for mention in mentions {
		if not walk.nodes[mention.target].recursive { continue }

		next := mention.args.map(a => substitute(a, written_in, args))
		target := mention.target

		if walk.nodes[target].following {
			next_shown := next.map(a => shown(a))
			if next_shown != walk.nodes[target].active {
				report_mention(walk, id, mention, target)
			}
			continue
		}

		visit(walk, target, next)
	}

	void walk.stack.pop()
	walk.nodes[id].following = false
	walk.nodes[id].active = []
}

fn key_of(ast Ast, decl UInt32, scope NameScope) String {
	name := ast.strings.get(ast.lhs(decl)).clone()
	if ast.tag(
		decl
	) == NK_ENUM_DECL { return f"E{scope.enums.get(name) or 0}" }

	return f"S{scope.structs.get(name) or 0}"
}

// Checks the declarations of the user modules (`user[m]`) `asts[m]`, whose names
// `scopes[m]` give, and reports each mention that makes a recursive application grow.
export fn check_finite_types(
	asts List[Ast],
	scopes List[NameScope],
	user List[Bool],
) FiniteReport {
	var walk = Walk(nodes: [])
	var by_key = Map[String, Int]()

	for m in 0..asts.length() {
		if not user[m] { continue }

		ast := asts[m].clone()

		for decl in ast.decls {
			tag := ast.tag(decl)
			if tag != NK_TYPE_DECL and tag != NK_ENUM_DECL and tag != NK_INTERFACE_DECL {
				continue
			}

			key := key_of(ast, decl, scopes[m])
			if by_key.get(key) != null { continue }

			by_key[key.clone()] = walk.nodes.length()

			sid := scopes[m].structs.get(ast.strings.get(ast.lhs(decl))) or 0
			walk.nodes.append(
				Node(
					key.clone(),
					ast.strings.get(ast.lhs(decl)).clone(),
					ast.type_params(decl),
					struct_id: if tag == NK_ENUM_DECL { -1 } else { sid.to_int() },
				)
			)
		}
	}

	for m in 0..asts.length() {
		if not user[m] { continue }

		ast := asts[m].clone()

		for decl in ast.decls {
			tag := ast.tag(decl)
			if tag != NK_TYPE_DECL and tag != NK_ENUM_DECL and tag != NK_INTERFACE_DECL {
				continue
			}

			owner := by_key.get(key_of(ast, decl, scopes[m])) or 0
			file := ast.span(decl).file

			if tag == NK_TYPE_DECL {
				collect_fields(walk, owner, ast, decl, scopes[m], file, by_key)
			} else if tag == NK_ENUM_DECL {
				collect_cases(walk, owner, ast, decl, scopes[m], file, by_key)
			} else {
				collect_operations(walk, owner, ast, decl, scopes[m], by_key)
			}
		}
	}

	mark_recursive(walk)

	for id in 0..walk.nodes.length() {
		if not walk.nodes[id].recursive { continue }

		key := walk.nodes[id].key.clone()
		own := walk.nodes[id].params.map(p => Shape(f"param:{key}.{p}", []))
		visit(walk, id, own)
	}

	return walk.report
}

// Reports each growing mention in the user modules (`user[m]`) of the checker, and
// keeps the declarations on its cycle from being instantiated. The names of each module
// are the scopes the checker holds.
export fn report_finite_types(var cx Checker, user List[Bool]) Void {
	scopes := (0..cx.mod_asts.length()).map(
		m => NameScope(
			cx.mod_struct_scopes[m].clone(),
			cx.mod_enum_scopes[m].clone(),
			Map[String, UInt32](),
		)
	)
	found := check_finite_types(cx.mod_asts, scopes, user)
	for f in found.findings {
		cx.report(f.span.clone(), "MS3040", f.message.clone())
	}
	for id in found.unbounded { cx.unbounded_structs.add(id) }
}
