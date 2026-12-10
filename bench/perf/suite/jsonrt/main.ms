// JSON round trip on a generic document: build text, parse into a value tree, walk it,
// stringify it back.
import JsonValue, parse, stringify from "@std/data/json.ms"

fn lcg(x Int) Int {
	return (x * 1103515245 + 12345) % 2147483648
}

// Keys are in sorted order so every language writes members the same way.
fn make_text(n Int) String {
	var sb = ""
	var x = 1
	sb += "["

	for i in 0..n {
		x = lcg(x)
		if i > 0 { sb += "," }
		sb += f"\{\"id\":{i},\"name\":\"item-{x % 1000}\",\"score\":{x / 7 % 10000},\"tags\":[\"t{x % 7}\",\"t{x % 11}\"],\"nested\":\{\"a\":{x % 5},\"b\":[{x % 3},{x % 13}]\}\}"
	}

	sb += "]"
	return sb
}

fn walk(v &JsonValue) UInt {
	match v {
		Null => return 1
		BoolValue(_) => return 1
		NumberValue(t) => return (t.parse_int() or 0).to_uint64() or 0
		StringValue(s) => return s.length()
		ArrayValue(items) => {
			var t UInt = 0
			for item in items {
				t += walk(item)
			}
			return t
		}
		ObjectValue(members) => {
			var t UInt = 0
			for e in members.entries() {
				t += e.key.length() + walk(e.value)
			}
			return t
		}
	}
}

fn main() Void {
	text := make_text(120000)
	var total UInt = 0
	var out_len UInt = 0

	for pass in 0..3 {
		doc := parse[JsonValue](text).get()
		total += walk(doc)
		out_len += stringify(doc).get_or("").length()
	}

	print(f"text {text.length()} walk {total} out {out_len}")
}
