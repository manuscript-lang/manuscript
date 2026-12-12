// Lazy index of public `@std/` module exports (port of
// src/compiler/check/std_exports.c), parsed on demand from the build-time
// generated table in `std_exports_data.ms`.
import STD_EXPORT_ROWS from "./std_exports_data.ms"

export type StdExportIndex {
	loaded Bool
	any_map Map[String, String]
	type_map Map[String, String]
	modules List[String]
	// The names each module exports, by module (`@std/os/env.ms`).
	exported Map[String, Set[String]] = Map[String, Set[String]]()
}

export fn std_export_index_new() StdExportIndex {
	return StdExportIndex(false, Map[String, String](), Map[String, String](), [])
}

export fn ensure_std_exports(var idx &StdExportIndex) Void {
	if idx.loaded { return }

	idx.loaded = true

	for row in STD_EXPORT_ROWS.split("\n") {
		if row.is_empty() { continue }

		parts := row.split("\t")
		spec := parts[0]
		idx.modules.append(spec.clone())

		for i in 1..parts.length().to_int_wrapping() {
			entry := parts[i]
			if entry.length() <= 2 { continue }

			is_ty := entry.starts_with("T:")
			name := entry.slice(2, entry.length())
			if not idx.exported.contains(spec) {
				idx.exported[spec.clone()] = Set[String]()
			}
			idx.exported[spec].add(name.clone())
			if not idx.any_map.contains(name) {
				idx.any_map[name.clone()] = spec.clone()
			}
			if is_ty and not idx.type_map.contains(name) {
				idx.type_map[name.clone()] = spec.clone()
			}
		}
	}
}
