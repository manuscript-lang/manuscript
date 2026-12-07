// The findings of `ms check --only lint` for a checked project: each project module's
// source rules, typed rules and effect reach, ordered by position.
import (
	lint_project_effects from "./effects_project.ms",
	lint_source from "./lint.ms",
	LintFinding from "./lint_finding.ms",
	lint_typed from "./lint_typed.ms",
	type_indexes from "./lint_types.ms",
	HirModule from "@hir/hir.ms",
	Package from "@project/attach.ms",
	ProjectGraph from "@syntax/graph.ms",
)

// The findings of one module of the graph.
export type ModuleFindings {
	module Int
	findings List[LintFinding]
}

// The findings of every project (non-standard) module, in module order.
// `packages` are the ones the project attached, whose manifests cap their effects.
export fn lint_project(
	graph ProjectGraph,
	hir HirModule,
	packages List[Package] = [],
) List[ModuleFindings] {
	indexes := type_indexes(hir)
	reached := lint_project_effects(graph, hir, packages)
	var all = List[ModuleFindings]()

	for i in 0..graph.modules.length() {
		module := graph.modules[i]
		if module.is_stdlib { continue }

		var findings = lint_source(module.path, module.source)
		if i < indexes.length() {
			findings.extend(lint_typed(module.source, indexes[i].clone()))
		}
		findings.extend(reached.filter(r => r.module == i).map(r => r.finding.clone()))
		findings.sort(
			(a, b) => if a.start == b.start {
				a.code.compare(b.code)
			} else {
				a.start.to_int() - b.start.to_int()
			}
		)
		all.append(ModuleFindings(i, findings))
	}

	return all
}
