// Python's `random.Random` (Mersenne Twister) for integer seeds, so the generators
// reproduce the cases CPython's `random` module produced. Covers `randint`,
// `randrange`, `choice`, `random` and `sample`.
import panic from "@std/core.ms"

N UInt := 624
MASK := 0xFFFFFFFF

export type Random {
	state List[Int]
	index UInt
}

fn u32(value Int) Int => (value & MASK)

fn init_genrand(seed Int) List[Int] {
	var mt = List[Int](reserve: N)
	mt.append(u32(seed))

	for i in 1..N {
		prev := mt[i - 1]
		mt.append(u32(1812433253 * (prev ^ (prev >> 30)) + (i.to_int() or 0)))
	}

	return mt
}

// Seeds like `random.Random(seed)` for a non-negative `seed` below 2**32.
export fn seeded(seed Int) Random {
	var mt = init_genrand(19650218)
	var i UInt = 1
	var j = 0
	var k UInt = N

	while k > 0 {
		prev := mt[i - 1]
		mt[i] = u32((mt[i] ^ ((prev ^ (prev >> 30)) * 1664525)) + seed + j)
		i += 1
		j += 1

		if i >= N {
			mt[0] = mt[N - 1]
			i = 1
		}

		if j >= 1 { j = 0 }
		k -= 1
	}

	k = N - 1

	while k > 0 {
		prev := mt[i - 1]
		mt[i] = u32((mt[i] ^ ((prev ^ (prev >> 30)) * 1566083941)) - (i.to_int() or 0))
		i += 1

		if i >= N {
			mt[0] = mt[N - 1]
			i = 1
		}

		k -= 1
	}

	mt[0] = 0x80000000
	return Random(mt, N)
}

fn twist(var mt &List[Int]) Void {
	for kk in 0..N {
		y := (mt[kk] & 0x80000000) + (mt[(kk + 1) % N] & 0x7FFFFFFF)
		var next = mt[(kk + 397) % N] ^ (y >> 1)
		if (y & 1) == 1 { next = (next ^ 0x9908B0DF) }
		mt[kk] = next
	}
}

fn var Random.next_u32() Int {
	if self.index >= N {
		twist(self.state)
		self.index = 0
	}

	word := self.state[self.index]
	self.index += 1

	y1 := word ^ (word >> 11)
	y2 := y1 ^ ((y1 << 7) & 0x9D2C5680)
	y3 := y2 ^ ((y2 << 15) & 0xEFC60000)
	return y3 ^ (y3 >> 18)
}

// A uniform integer in `0..n` by rejection, as CPython's `_randbelow`.
fn var Random.below(n Int) Int {
	if n <= 0 { return 0 }

	var bits = 0
	var m = n

	while m > 0 {
		bits += 1
		m = m >> 1
	}

	var r = self.next_u32() >> (32 - bits)
	while r >= n { r = (self.next_u32() >> (32 - bits)) }
	return r
}

// A uniform index in `0..n`.
fn var Random.below_index(n UInt) UInt => self.below(n.to_int() or 0).to_uint64() or 0

// A uniform integer in `low..=high`.
fn var Random.randint(low, high Int) Int => low + self.below(high - low + 1)

// A uniform integer in `low..high`.
fn var Random.randrange(low, high Int) Int => low + self.below(high - low)

// A uniform float in `0.0..1.0` from 53 random bits.
fn var Random.random() Float {
	a := self.next_u32() >> 5
	b := self.next_u32() >> 6
	return (a.to_float() * 67108864.0 + b.to_float()) / 9007199254740992.0
}

// A uniformly chosen item, as `random.choice`. The index is bound before the
// element is cloned because
// `items[f()].clone()` evaluates `f()` twice (https://github.com/manuscript-lang/manuscript/issues/2161).
fn var Random.choice(items &List[String]) String {
	at := self.below_index(items.length())
	return items[at].clone()
}

// `k` distinct items in random order, as `random.sample` picks them from a population of at most 21 items
// (CPython's pool method; larger populations use a different algorithm that is not
// implemented here).
fn var Random.sample(items &List[String], k UInt) List[String] {
	n := items.length()
	if n > 21 { panic("sample: only the pool method is implemented") }

	var pool = items.clone()
	var out = List[String]()

	for i in 0..k {
		j := self.below_index(n - i)
		out.append(pool[j].clone())
		pool[j] = pool[n - i - 1].clone()
	}

	return out
}
