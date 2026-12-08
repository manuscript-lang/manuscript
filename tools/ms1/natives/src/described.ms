import (
	NS_ELEM_DESC,
	NS_HAS_RAW,
	NS_KEY_DESC,
	NS_SHAPE,
	NS_VALUE_DESC,
	NS_VAL_DESC from "./native_sig_types.ms",
	native_sigs from "./native_sigs.ms",
)

// The parameter kinds of each native that takes a type descriptor of a generic value
// (`msrt_promise_put`), a shape table (`msstd_json_decode`), or flattened optional
// `(has, value)` parameters (`msstd_archive_unpack`), by name: a call to one passes
// extra descriptors or flattened fields that the written operands alone do not
// describe.
export fn described_natives() Map[String, List[Int]] {
	var out = Map[String, List[Int]]()
	for sig in native_sigs() {
		if (
			sig.kinds.contains(NS_VALUE_DESC)
			or sig.kinds.contains(NS_SHAPE)
			or sig.kinds.contains(NS_ELEM_DESC)
			or sig.kinds.contains(NS_KEY_DESC)
			or sig.kinds.contains(NS_VAL_DESC)
			or sig.kinds.contains(NS_HAS_RAW)
		) {
			out[sig.name.clone()] = sig.kinds.clone()
		}
	}
	return out
}
