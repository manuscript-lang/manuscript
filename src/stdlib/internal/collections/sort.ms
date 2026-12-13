// Stable adaptive index-permutation merge sort for `List[T].sort` and `List[T].sorted`.

fn sort_small[T](var items &List[T], compare fn(&T, &T) Int) Void {
	n := items.length()
	var i UInt = 1

	while i < n {
		var j = i

		while j > 0 and compare(items[j], items[j - 1]) < 0 {
			items.swap(j - 1, j)
			j -= 1
		}

		i += 1
	}
}

fn sort_runs[T](items &List[T], var src &List[UInt], compare fn(&T, &T) Int) Void {
	n := items.length()
	var start UInt = 0

	while start < n {
		var end = start + 24
		if end > n { end = n }
		sort_run(items, src, start, end, compare)
		start = end
	}
}

fn sort_run[T](
	items &List[T],
	var src &List[UInt],
	start,
	end UInt,
	compare fn(&T, &T) Int
) Void {
	var i = start + 1

	while i < end {
		key := src[i]
		var j = i

		while j > start and compare(items[key], items[src[j - 1]]) < 0 {
			src[j] = src[j - 1]
			j -= 1
		}

		src[j] = key
		i += 1
	}
}

fn sort_copy_range(src &List[UInt], var dst &List[UInt], from, to UInt) Void {
	var k = from

	while k < to {
		dst[k] = src[k]
		k += 1
	}
}

type MergeBounds {
	lo, mid, hi UInt
}

fn sort_merge_pair[T](
	items &List[T],
	src &List[UInt],
	var dst &List[UInt],
	bounds MergeBounds,
	compare fn(&T, &T) Int
) Void {
	if compare(items[src[bounds.mid]], items[src[bounds.mid - 1]]) >= 0 {
		sort_copy_range(src, dst, bounds.lo, bounds.hi)
		return
	}

	var left = bounds.lo
	var right = bounds.mid
	var out = bounds.lo

	while left < bounds.mid and right < bounds.hi {
		if compare(items[src[right]], items[src[left]]) < 0 {
			dst[out] = src[right]
			right += 1
		} else {
			dst[out] = src[left]
			left += 1
		}

		out += 1
	}

	while left < bounds.mid {
		dst[out] = src[left]
		left += 1
		out += 1
	}

	while right < bounds.hi {
		dst[out] = src[right]
		right += 1
		out += 1
	}
}

fn sort_merge_pass[T](
	items &List[T],
	src &List[UInt],
	var dst &List[UInt],
	width UInt,
	compare fn(&T, &T) Int
) Void {
	n := items.length()
	var lo UInt = 0

	while lo < n {
		mid := lo + width

		if mid >= n {
			sort_copy_range(src, dst, lo, n)
			return
		}

		var hi = mid + width
		if hi > n { hi = n }
		sort_merge_pair(items, src, dst, MergeBounds(lo, mid, hi), compare)
		lo = hi
	}
}

fn sort_indices[T](items &List[T], compare fn(&T, &T) Int) List[UInt] {
	n := items.length()
	var src = List[UInt](reserve: n)
	var dst = List[UInt](reserve: n)

	for i in 0..n {
		src.append(i)
		dst.append(i)
	}

	sort_runs(items, src, compare)

	var width UInt = 24

	while width < n {
		sort_merge_pass(items, src, dst, width, compare)

		tmp := src
		src = dst
		dst = tmp
		width += width
	}

	return src
}

fn sort_is_sorted[T](items &List[T], compare fn(&T, &T) Int) Bool {
	n := items.length()
	var i UInt = 1

	while i < n {
		if compare(items[i], items[i - 1]) < 0 { return false }

		i += 1
	}

	return true
}

export fn sort_in_place[T](var items &List[T], compare fn(&T, &T) Int) Void {
	n := items.length()
	if n <= 1 or sort_is_sorted(items, compare) { return }

	if n <= 24 {
		sort_small(items, compare)
		return
	}

	var order = sort_indices(items, compare)

	for i in 0..n {
		if order[i] == i { continue }

		var cur = i

		while order[cur] != i {
			next := order[cur]
			items.swap(cur, next)
			order[cur] = cur
			cur = next
		}

		order[cur] = cur
	}
}

export fn sort_copy[T Clonable](items &List[T], compare fn(&T, &T) Int) List[T] {
	n := items.length()
	if n <= 1 or sort_is_sorted(items, compare) { return items.clone() }

	if n <= 24 {
		var out = items.clone()
		sort_small(out, compare)
		return out
	}

	order := sort_indices(items, compare)
	var out = List[T](reserve: n)
	for i in 0..n {
		out.append(items[order[i]].clone())
	}
	return out
}

export fn group_by_list[T Clonable, K Hashable](
	items &List[T],
	key fn(&T) K
) Map[K, List[T]] {
	var out = Map[K, List[T]]()

	for x in items {
		k := key(x)

		if var bucket = out[k]? {
			bucket.append(x.clone())
		} else {
			out.add(k, [x.clone()])
		}
	}

	return out
}
