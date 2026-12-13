// conform: tags=interfaces,tier-core
// conform: phase=run
// User types implementing Indexed[K, V], IndexedSet[K, V], and iterate().

type Pair[T] {
	first, second T
}

fn hold Pair[T].at(key Int) &T {
	if key == 0 { return self.first }
	return self.second
}

fn var Pair[T].set(key Int, value T) Void {
	if key == 0 {
		self.first = value
	} else {
		self.second = value
	}
}

type PairIter[T Clonable] {
	a, b T
	pos Int = 0
}

fn var PairIter[T Clonable].next() T? {
	if self.pos == 0 {
		self.pos = 1
		return self.a.clone()
	}

	if self.pos == 1 {
		self.pos = 2
		return self.b.clone()
	}

	return null
}

fn Pair[T Clonable].iterate() PairIter[T] {
	return PairIter[T](a: self.first.clone(), b: self.second.clone())
}

fn read_at[C Indexed[Int, String]](c &C, i Int) String {
	return c[i].clone()
}

fn write_at[C IndexedSet[Int, Int]](var c &C, i, v Int) Void {
	c[i] = v
}

fn read_dyn(c &Indexed[Int, String], i Int) String {
	return c[i].clone()
}

fn main() Void {
	var nums = Pair[Int](first: 10, second: 20)
	print(nums[0])
	print(nums[1])
	nums[0] = 30
	nums[1] += 5
	print(nums[0])
	print(nums[1])
	write_at(nums, 0, 99)
	print(nums[0])

	var words = Pair[String](first: "alpha", second: "beta")
	print(read_at(words, 0))
	print(read_at(words, 1))
	print(read_dyn(words, 0))
	words[1] = "gamma"
	print(words[1])
	print(read_dyn(words, 1))

	var total = 0
	for n in nums {
		total += n
	}
	print(total)

	var joined = ""
	for w in words {
		joined += w
	}
	print(joined)
}
