// String manipulation: interpolation, case, trim, replace, split and join, search,
// padding, and sorting strings.

fn lcg(x Int) Int {
	return (x * 1103515245 + 12345) % 2147483648
}

fn main() Void {
	var x = 21
	var words List[String] = []
	i_end UInt := 300000

	for i in 0..i_end {
		x = lcg(x)
		words.append(f"  Item-{x % 100000}_{x / 3 % 977} ")
	}

	var upper_len UInt = 0
	var replaced UInt = 0
	var found UInt = 0
	var padded UInt = 0

	for w in words {
		t := w.trim()
		upper_len += t.upper().length()
		replaced += t.replace("_", "--").replace("Item", "I").length()
		if t.contains("77") { found += 1 }

		i := t.index_of("-")
		if i != null { found += i }
		padded += t.pad_start(20, ".").length() + t.lower().pad_end(24, "*").length()
	}

	joined := words.map(w => w.trim().clone()).sorted((a, b) => a.compare(b))
	var sorted_sample = 0
	for i in 0..joined.length() {
		if i % 1000 == 0 {
			sorted_sample += (joined[i].length().to_int() or 0) + joined[i].scalar_at(5)
		}
	}

	var sb = ""
	var size UInt = 0

	for w in joined {
		if size > 200000 { break }

		sb += w
		sb += ","
		size += w.length() + 1
	}

	parts := sb.split(",")
	print(
		f"upper {upper_len} replaced {replaced} found {found} padded {padded} sorted {sorted_sample} parts {parts.length()}"
	)
}
