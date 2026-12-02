// The checked type of each identifier of the project's sources, for the interactive
// page (src/tooling/occurrence.c `ms_occurrence_type_hints`).
import (
	Bytes from "@std/bytes.ms",

	TypeIndex, type_at, type_indexes from "./lint_types.ms",
	TypeHint from "./map_html.ms",
	Occurrence, occurrences from "./occurrences.ms",
	HirModule from "@hir/hir.ms",
	ProjectGraph from "@syntax/graph.ms",
)

// The length in UTF-16 units of the UTF-8 text in `bytes[from, to)`.
fn utf16_length(bytes Bytes, from, to Int) Int {
	var units = 0

	for at in from..to {
		b := bytes.get(at).to_int()
		if b >= 128 and b < 192 { continue }

		units += if b >= 240 { 2 } else { 1 }
	}

	return units
}

fn module_hints(
	index TypeIndex,
	source,
	shown String,
	found List[Occurrence],
) List[TypeHint] {
	bytes := source.to_bytes()
	var out = List[TypeHint]()
	var line = 0
	var line_start = 0
	var cursor = 0

	for entry in found {
		ty := type_at(
			index,
			(entry.start.to_uint32() or 0),
			(entry.end.to_uint32() or 0),
		)
		if ty.is_empty() { continue }

		if entry.start < cursor {
			line = 0
			line_start = 0
			cursor = 0
		}

		while cursor < entry.start and cursor < bytes.length() {
			if bytes.get(cursor) == 10 {
				line += 1
				line_start = cursor + 1
			}

			cursor += 1
		}

		out.append(
			TypeHint(
				shown.clone(),
				ty,
				line,
				utf16_length(bytes, line_start, entry.start),
				utf16_length(bytes, entry.start, entry.end),
			)
		)
	}

	return out
}

// The hints of the modules of `graph` under `root`, `paths` giving each module's shown
// path (empty for the standard library).
export fn map_hints(
	graph ProjectGraph,
	hir HirModule,
	paths List[String],
) List[TypeHint] {
	indexes := type_indexes(hir)
	var out = List[TypeHint]()

	for m in graph.modules {
		at := m.id.to_int()
		if m.is_stdlib or paths[at].is_empty() or at >= indexes.length() { continue }

		out.extend(
			module_hints(
				indexes[at],
				m.source,
				paths[at],
				occurrences(m.ast, m.source),
			)
		)
	}

	return out
}
