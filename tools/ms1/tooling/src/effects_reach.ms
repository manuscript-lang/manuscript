// Which project callables reach an effect no scope permits (MSL116)
// (src/compiler/check/effects_reach.c, effects_paths.c).
//
// Callables are nodes of a graph whose edges are the callables each references. A
// callable that declares effects (`// ms: effect NAME`) shows callers its declared
// names instead of what its body reaches. A project callable other than the entry
// reaches an effect it is not permitted when no `allow_effect` line (on it, then in its
// file header) matches, and a fetched package's manifest caps what its callables may
// reach.
import effect_matches from "./effect_directives.ms"

// A scope of `allow_effect` patterns; `present` is false when no line was written
// (everything is permitted by this scope).
export type ReachScope {
	present Bool = false
	patterns List[String] = []
}

// A reference to the node `callee`, first made at offset `pos` of the caller's file.
export type ReachEdge {
	callee Int
	pos UInt32
}

export type ReachNode {
	label, file String
	// The declaration's position.
	pos UInt32
	// A project callable is checked; a standard-library one only contributes effects.
	project Bool
	// `main` is the boundary: it may perform everything.
	entry Bool
	declared List[String] = []
	allow_fn, allow_file, cap ReachScope = ReachScope()
	edges List[ReachEdge] = []
}

// A project callable that reaches an effect no scope permits.
export type ReachViolation {
	node Int
	// The first reference in the callable that brings the effect in.
	pos UInt32
	// The violating callable's declaration.
	decl_pos UInt32
	effect String
	// Labels from the violating callable down to the one that declares the effect.
	path List[String]
	// The fetched package's cap blocked this effect.
	package_cap Bool
}

fn permitted(scope &ReachScope, effect &String) Bool {
	if not scope.present { return true }

	for pattern in scope.patterns {
		if effect_matches(pattern, effect) { return true }
	}
	return false
}

// Whether the reach of `effect` into `node` is outside every scope that applies to it,
// and whether the package cap is what blocks it.
fn unpermitted(node &ReachNode, effect &String) Int {
	if node.cap.present and not permitted(node.cap, effect) { return 2 }
	if not node.allow_fn.present and not node.allow_file.present { return 1 }
	if permitted(node.allow_fn, effect) and permitted(node.allow_file, effect) {
		return 0
	}

	return 1
}

// The shortest chain of labels from `start` to a node that declares `effect`, through
// callees that show it, ties broken by label; `start` alone when none is found.
fn path_to(
	nodes &List[ReachNode], shown &List[Set[String]], start Int, effect &String
) List[String] {
	var parent = (0..nodes.length().to_int_wrapping()).map(i => -2 + i * 0)
	var queue = [start]
	var head = 0

	while head < queue.length().to_int_wrapping() {
		at := queue[head]
		head += 1

		var next = List[Int]()

		for edge in nodes[at].edges {
			callee := edge.callee
			if (
				callee >= 0 and shown[callee].contains(effect) and callee != start
				and parent[callee] == -2 and not next.contains(callee)
			) {
				next.append(callee)
			}
		}

		for callee in next.sorted_by_key(c => nodes[c].label.clone()) {
			if parent[callee] != -2 { continue }

			parent[callee.to_uint64_wrapping()] = at

			if nodes[callee].declared.contains(effect) {
				var chain = [nodes[callee].label.clone()]
				var back = at

				while back != start {
					chain.append(nodes[back].label.clone())
					back = parent[back]
				}

				chain.append(nodes[start].label.clone())
				return chain.reversed()
			}

			queue.append(callee)
		}
	}

	return [nodes[start].label.clone()]
}

// The violations, in node order, then effect order.
export fn reach_violations(nodes &List[ReachNode]) List[ReachViolation] {
	var names = Set[String]()
	for node in nodes {
		for effect in node.declared {
			names.add(effect.clone())
		}
	}

	all := names.values().map(e => e.clone()).sorted_by_key(e => e.clone())
	var shown = List[Set[String]]()
	var inner = List[Set[String]]()
	var callers = (0..nodes.length().to_int_wrapping()).map(i => List[Int]())

	for i in 0..nodes.length().to_int_wrapping() {
		var own = Set[String]()
		for effect in nodes[i].declared {
			own.add(effect.clone())
		}
		shown.append(own)
		inner.append(Set[String]())
		for edge in nodes[i].edges {
			if edge.callee >= 0 {
				callers[edge.callee].append(i)
			}
		}
	}

	var work = (0..nodes.length().to_int_wrapping()).filter(
		i => (not nodes[i].declared.is_empty())
	)

	while not work.is_empty() {
		callee := work.pop() or 0

		for caller in callers[callee].clone() {
			var grew = false

			for effect in shown[callee].clone().values() {
				if inner[caller].contains(effect) { continue }

				inner[caller].add(effect.clone())

				if nodes[caller].declared.is_empty() {
					shown[caller].add(effect.clone())
					grew = true
				}
			}

			if grew and not work.contains(caller) { work.append(caller) }
		}
	}

	var found = List[ReachViolation]()

	for i in 0..nodes.length().to_int_wrapping() {
		node := nodes[i]
		if not node.project { continue }

		for effect in all {
			if node.entry {
				if effect != "ffi" { continue }

				var direct_ffi = false

				for edge in node.edges {
					if edge.callee >= 0 and nodes[edge.callee].declared.contains(
						"ffi"
					) {
						direct_ffi = true
						break
					}
				}

				if not direct_ffi { continue }
			}

			blocked := if inner[i].contains(effect) { unpermitted(node, effect) } else { 0 }
			if blocked == 0 { continue }

			path := path_to(nodes, shown, i, effect)
			var pos = node.pos

			if path.length() > 1 {
				for edge in node.edges {
					if edge.callee >= 0 and nodes[edge.callee].label == path[1] {
						pos = edge.pos
						break
					}
				}
			}

			found.append(
				ReachViolation(
					i, pos, node.pos, effect.clone(), path, blocked == 2
				)
			)
		}
	}

	return found
}

// The text of one violation as `ms check --only lint` words it, without file position.
export fn reach_message(violation &ReachViolation) String {
	label := violation.path[0]
	var text = f"`{label}` reaches {violation.effect}"

	if violation.path.length() > 1 {
		chain := violation.path.join(" -> ")
		text = f"{text}: {chain}"
	}

	if violation.package_cap {
		return f"{text}; this package's ms.toml does not declare {violation.effect}, so add it under [effects] in the package manifest or remove the call"
	}

	return f"{text}; permit it with `// ms: allow_effect {violation.effect}`, move the call to the caller, or take a capability parameter"
}
