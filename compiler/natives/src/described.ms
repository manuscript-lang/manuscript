import NS_SHAPE, NS_VALUE_DESC, native_sigs from "./native_sigs.ms"

// The parameter kinds of each native that takes a type descriptor of a generic value
// (`msrt_promise_put`) or a shape table (`msstd_json_decode`), by name: a call to one
// passes the value's address and the descriptor, which the written operands do not
// carry.
export fn described_natives() Map[String, List[Int]] {
	var out = Map[String, List[Int]]()
	for sig in native_sigs() {
		if sig.kinds.contains(NS_VALUE_DESC) or sig.kinds.contains(NS_SHAPE) {
			out[sig.name.clone()] = sig.kinds.clone()
		}
	}
	return out
}
