// The effects each standard function reaches: the ones it declares
// (`// ms: effect NAME` above it) and those of every function its body calls, as the C
// effects scan follows them (src/compiler/check/effects_scan.c). A function that
// declares effects keeps just those; a closure's body belongs to the function that
// holds it.
import (
	declared_effects_in from "./doc_comment.ms",
	SourceLines, source_lines from "./effect_directives.ms",
	root_at, roots_by_file from "@hir/func_roots.ms",
	HK_CALL, HK_FN_VALUE, HK_PRINT, HirModule from "@hir/hir.ms",
	ProjectGraph from "@syntax/graph.ms",
)

// For each function of `hir` by index, the effects it reaches, sorted. Only functions
// of the standard library are followed; a project function's own effects are the map
// facts'.
export fn std_effects(graph &ProjectGraph, hir &HirModule) List[List[String]] {
	roots := roots_by_file(hir, graph.modules.length().to_int_wrapping())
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

	for i in 0..hir.funcs.length().to_int_wrapping() {
		span := hir.funcs[i].span
		file := span.file.to_int()

		if (
			file < graph.modules.length().to_int_wrapping()
			and graph.modules[file].is_stdlib
		) {
			reached[i.to_uint64_wrapping()] = declared_effects_in(
				lines[file], span.start.to_int()
			)
			declares[i.to_uint64_wrapping()] = not reached[i].is_empty()
		}
	}

	for n in 1..hir.tags.length().to_int_wrapping() {
		tag := hir.tags[n]
		if tag != HK_CALL and tag != HK_FN_VALUE and tag != HK_PRINT { continue }

		site := hir.spans[n]
		file := site.file.to_int()
		if (
			file >= graph.modules.length().to_int_wrapping()
			or not graph.modules[file].is_stdlib
		) {
			continue
		}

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

		for f in 0..edges.length().to_int_wrapping() {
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
