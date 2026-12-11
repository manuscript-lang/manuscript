// Native parse bounds; `parse` and `json_reader` build them from `JsonOptions`.
export type JsonLimits {
	max_bytes, max_depth, max_values UInt?
}
