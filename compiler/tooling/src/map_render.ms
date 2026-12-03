// `ms map --view <name>`: builds one view of a project and writes it as an outline,
// Mermaid or JSON (src/cli/diagram_command.c, src/tooling/views_render.c).
import (
	render from "./json_document.ms",
	MapModel from "./map_facts.ms",
	flow_view from "./map_flow.ms",
	PageChanges from "./map_html.ms",
	overview_ascii,
	overview_mermaid,
	overview_modules,
	overview_tree from "./map_overview.ms",
	ownership_ascii, ownership_view from "./map_ownership.ms",
	call_view, types_ascii, types_mermaid, types_view from "./map_views.ms",
	world_view from "./map_world.ms",
	mark_changes from "./view_mark.ms",
	TreeJson,
	ViewResult,
	modules_view,
	view_ascii,
	view_json,
	view_mermaid from "./view_tree.ms",
)

// What each view shows, in a few words for people.
fn view_guide(view String) String {
	if view == "calls" { return "who each function calls; uses: lists standard and built-in calls" }
	if view == "effects" { return "where each function's effects come from" }
	if view == "errors" { return "functions that can fail, and where ? passes errors up" }
	if view == "modules" { return "what each module imports" }
	if view == "world" { return "what the program does outside itself, and which functions do it" }
	if view == "overview" { return "modules, their effects, and how many calls cross between them" }
	if view == "types" { return "types, with the project types their fields and cases hold" }
	if view == "flow" { return "the steps of one function, in order" }
	if view == "scope" { return "where one function closes its resources, and its exits" }
	if view == "tasks" { return "the tasks one function starts, and the work each does" }
	if view == "ownership" { return "how each function takes its parameters (borrow, copy, move or var) and returns its result" }

	return ""
}

// The view an alias names: `class` is `types` and `mutability` is `ownership`.
export fn canonical_view(view String) String {
	if view == "class" { return "types" }
	if view == "mutability" { return "ownership" }

	return view.clone()
}

// The views the self-hosted `ms map` builds so far.
export fn is_built_view(view String) Bool {
	return [
		"calls", "effects", "errors", "modules", "overview", "types", "world",
		"ownership", "flow", "scope", "tasks"
	].contains(view)
}

fn build_view(model MapModel, view, entity String, depth Int) ViewResult {
	if view == "world" { return world_view(model, entity) }
	if view == "overview" {
		return ViewResult(overview_tree(overview_modules(model)), "")
	}
	if view == "modules" { return modules_view(model.imports, entity) }
	if view == "flow" or view == "scope" or view == "tasks" {
		return flow_view(model, view, entity, if depth <= 0 { 1 } else { depth })
	}
	if view == "ownership" {
		return ownership_view(model, entity, if depth <= 0 { 1 } else { depth })
	}
	if view == "types" {
		return types_view(model, entity, if depth <= 0 { 3 } else { depth })
	}

	return call_view(model, view, entity, depth)
}

// The text a view command prints, or the reason it fails.
export type MapOutput {
	ok Bool
	text String
}

// `view` as `ms map` writes it: `format` is `ascii` or `mermaid`; `json` replaces it.
// The document of `ms map --json`.
type MapDocument {
	format Int
	view, entity String
	tree TreeJson
}

export fn map_render(
	model MapModel,
	view,
	entity String,
	depth Int,
	format String,
	json Bool,
	changes PageChanges? = null,
) MapOutput {
	if not is_built_view(view) {
		return MapOutput(false, f"the {view} view is not available yet")
	}

	found := build_view(model, view, entity, depth)
	if not found.error.is_empty() { return MapOutput(false, found.error) }

	// A diff marks the generic tree, so it keeps the generic rendering.
	generic := changes != null
	var built = found.clone()
	if changes != null {
		built = ViewResult(
			mark_changes(found.root, changes.findings, changes.touched),
			"",
		)
	}

	if json {
		document := MapDocument(1, view.clone(), entity.clone(), view_json(built.root))
		return MapOutput(true, f"{render(document)}\n\n")
	}

	types := (view == "types") and not generic

	if format == "mermaid" {
		if view == "overview" and not generic {
			return MapOutput(true, overview_mermaid(overview_modules(model)))
		}

		if types {
			diagram := types_mermaid(model, entity, if depth <= 0 { 3 } else { depth })
			if not diagram.is_empty() { return MapOutput(true, diagram) }
		}

		return MapOutput(true, view_mermaid(built.root))
	}

	guide := view_guide(view)
	if view == "ownership" and not generic {
		return MapOutput(
			true,
			f"{built.root.label}: {guide}\n{ownership_ascii(model, entity, depth)}",
		)
	}

	var head = built.root.clone()
	if not guide.is_empty() { head.label = f"{built.root.label}: {guide}" }
	if view == "overview" and not generic {
		return MapOutput(
			true,
			f"{head.label}\n{overview_ascii(overview_modules(model))}",
		)
	}

	if types {
		boxes := types_ascii(model, entity, depth)
		return MapOutput(true, f"{head.label}\n{boxes}")
	}

	return MapOutput(true, view_ascii(head))
}
