// The effects each standard function reaches: the ones it declares
// (`// ms: effect NAME` above it) and those of every function its body calls, as the C
// effects scan follows them (src/compiler/check/effects_scan.c). A function that
// declares effects keeps just those; a closure's body belongs to the function that
// holds it.
import (
	declared_effects_in from "./doc_comment.ms",
	SourceLines, source_lines from "./effect_directives.ms",
	HK_CALL, HK_FN_VALUE, HK_PRINT, HirModule from "@hir/hir.ms",
	ProjectGraph from "@syntax/graph.ms",
)

// The functions of one file that no other function of the file contains, by start.
type Roots {
	starts, ends, funcs List[Int]
}

fn contains(outer, inner Int, hir HirModule) Bool {
	a := hir.funcs[outer].span
	b := hir.funcs[inner].span
	return (
		a.file == b.file
		and a.start <= b.start
		and b.end <= a.end
		and (a.start != b.start or a.end != b.end or outer < inner)
	)
}

// The outermost functions of each file of `hir`.
fn roots_by_file(hir HirModule, files Int) List[Roots] {
	var roots = (0..files).map(_f => Roots([], [], []))
	var order = (0..hir.funcs.length()).map(i => i)
	order.sort(
		(
			a,
			b,
		) => hir.funcs[a].span.start.to_int() - hir.funcs[b].span.start.to_int()
	)

	for i in order {
		span := hir.funcs[i].span
		file := span.file.to_int()
		if file >= files { continue }

		last := roots[file].funcs.length() - 1
		if last >= 0 and contains(roots[file].funcs[last], i, hir) { continue }

		roots[file].starts.append(span.start.to_int())
		roots[file].ends.append(span.end.to_int())
		roots[file].funcs.append(i)
	}

	return roots
}

// The outermost function of `file` that holds `offset`, or -1.
fn root_at(roots List[Roots], file, offset Int) Int {
	if file >= roots.length() { return -1 }

	r := roots[file]
	var lo = 0
	var hi = r.funcs.length()

	while lo < hi {
		mid := (lo + hi) / 2

		if r.starts[mid] <= offset { lo = mid + 1 } else { hi = mid }
	}

	if lo == 0 or offset >= r.ends[lo - 1] { return -1 }

	return r.funcs[lo - 1]
}

// For each function of `hir` by index, the effects it reaches, sorted. Only functions
// of the standard library are followed; a project function's own effects are the map
// facts'.
export fn std_effects(graph ProjectGraph, hir HirModule) List[List[String]] {
	roots := roots_by_file(hir, graph.modules.length())
	var reached = hir.funcs.map(_f => List[String]())
	var edges = hir.funcs.map(_f => List[Int]())
	var declares = hir.funcs.map(_f => false)
	lines := graph.modules.map(
		m => if m.is_stdlib {
			source_lines(m.source)
		} else {
			SourceLines([], [], 0)
		}
	)

	for i in 0..hir.funcs.length() {
		span := hir.funcs[i].span
		file := span.file.to_int()

		if file < graph.modules.length() and graph.modules[file].is_stdlib {
			reached[i] = declared_effects_in(lines[file], span.start.to_int())
			declares[i] = not reached[i].is_empty()
		}
	}

	for n in 1..hir.tags.length() {
		tag := hir.tags[n]
		if tag != HK_CALL and tag != HK_FN_VALUE and tag != HK_PRINT { continue }

		site := hir.spans[n]
		file := site.file.to_int()
		if file >= graph.modules.length() or not graph.modules[file].is_stdlib { continue }

		owner := root_at(roots, file, site.start.to_int())
		if owner < 0 { continue }

		if tag == HK_PRINT {
			if not reached[owner].contains("std.console.write") {
				reached[owner].append("std.console.write")
			}
			continue
		}

		callee := hir.funcs[hir.a[n].to_int()]
		target := root_at(roots, callee.span.file.to_int(), callee.span.start.to_int())
		if target >= 0 and target != owner {
			edges[owner].append(target)
		}
	}

	var changed = true

	while changed {
		changed = false

		for f in 0..edges.length() {
			// A function that declares its effects keeps them: its body is not
			// followed.
			if declares[f] { continue }

			for e in edges[f] {
				for effect in reached[e].clone() {
					if not reached[f].contains(effect) {
						reached[f].append(effect.clone())
						changed = true
					}
				}
			}
		}
	}

	// Instances of one generic function share its source span, so they share its root.
	return hir.funcs.map(
		f => {
			at := root_at(roots, f.span.file.to_int(), f.span.start.to_int())
			return reached[if at < 0 { f.id.to_int() } else { at }].sorted()
		}
	)
}
