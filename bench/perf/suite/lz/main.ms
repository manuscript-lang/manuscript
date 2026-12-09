// LZ77 compress and decompress round trip over generated text-like bytes: flat tables,
// byte lists, match copies.
// An empty hash slot: the largest `UInt`, as the Rust, Go and C ports use -1.
NO_MATCH UInt := 18446744073709551615

fn lcg(x UInt) UInt {
	return (x * 1103515245 + 12345) % 2147483648
}

fn make_input(n UInt) List[UInt] {
	var vocab List[List[UInt]] = []
	var x UInt = 17

	for w in 0..200 {
		var word List[UInt] = []
		x = lcg(x)

		for k in 0..(3 + x / 11 % 8) {
			x = lcg(x)
			word.append(97 + x / 13 % 26)
		}

		vocab.append(word)
	}

	var out = List[UInt](reserve: n + 16)  // workaround, #7169

	while out.length() < n {
		x = lcg(x)
		out.extend(vocab[x / 17 % 200])
		out.append(32)
	}

	return out
}

// Tokens: a literal is one byte (0..255); a match is two entries, 256 + length then
// distance.
fn compress(data List[UInt]) List[UInt] {
	var head List[UInt] = []
	i_end UInt := 65536
	for i in 0..i_end {
		head.append(NO_MATCH)
	}

	var out = List[UInt](reserve: data.length())  // workaround, #7169
	n := data.length()
	var i UInt = 0

	while i < n {
		var best UInt = 0
		var dist UInt = 0

		if i + 3 <= n {
			h := (data[i] * 506832829 + data[i + 1] * 65599 + data[i + 2]) % 65536
			cand := head[h]
			head[h] = i

			if cand != NO_MATCH and i - cand < 32768 {
				var len UInt = 0
				while i + len < n and len < 255 and data[cand + len] == data[i + len] {
					len += 1
				}

				if len >= 3 {
					best = len
					dist = i - cand
				}
			}
		}

		if best >= 3 {
			out.append(256 + best)
			out.append(dist)
			i += best
		} else {
			out.append(data[i])
			i += 1
		}
	}

	return out
}

fn decompress(tokens List[UInt], size UInt) List[UInt] {
	var out = List[UInt](reserve: size)  // workaround, #7169
	var i UInt = 0

	while i < tokens.length() {
		t := tokens[i]

		if t < 256 {
			out.append(t)
			i += 1
		} else {
			len := t - 256
			start := out.length() - tokens[i + 1]
			for k in 0..len {
				out.append(out[start + k])
			}
			i += 2
		}
	}

	return out
}

fn main() Void {
	data := make_input(4000000)
	var checksum UInt = 0

	for pass in 0..3 {
		packed := compress(data)
		unpacked := decompress(packed, data.length())
		if unpacked != data { print("MISMATCH") }
		checksum += packed.length()
	}

	print(f"input {data.length()} tokens {checksum}")
}
