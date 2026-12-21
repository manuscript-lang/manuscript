import (
	panic from "@std/core.ms",

	check_copy_bounds, reverse_span from "@std/internal/runtime/errors.ms",
)

// Higher-level `List[T]` helpers kept out of `collections.ms` to stay within the
// stdlib file-length limit.

export fn list_copy_within[T Clonable](
	var items &List[T], target, start, end UInt
) Void {
	n := items.length()
	check_copy_bounds(n, target, start, end)
	if start == end or target == n { return }

	wanted := end - start
	rem := n - target
	count := if wanted < rem { wanted } else { rem }
	var snap = List[T](reserve: count)
	for k in 0..count {
		snap.append(items[start + k].clone())
	}
	snap.reverse()

	for k in 0..count {
		item := snap.pop()
		if item != null { items.set(target + k, item) }
	}
}

export fn list_binary_search[T Comparable](items &List[T], value &T) UInt {
	count := items.length()
	var base UInt = 0
	var size = count + 1

	while size > 1 {
		half := size / 2
		middle := base + half
		base = if items[middle - 1].compare(value) < 0 { middle } else { base }
		size -= half
	}

	return base
}

export fn list_extremum_index[T Comparable](items &List[T], want_max Bool) UInt {
	var at UInt = 0

	for i in 1..items.length() {
		cmp := items[i].compare(items[at])
		if (want_max and cmp > 0) or (not want_max and cmp < 0) { at = i }
	}

	return at
}

export fn list_extremum_by_index[T, K Comparable](
	items &List[T],
	key fn(&T) K,
	want_max Bool
) UInt {
	var at UInt = 0
	var best = key(items[0])

	for i in 1..items.length() {
		k := key(items[i])
		cmp := k.compare(best)

		if (want_max and cmp > 0) or (not want_max and cmp < 0) {
			at = i
			best = k
		}
	}

	return at
}

export fn list_retain[T](var items &List[T], keep fn(&T) Bool) Void {
	var kept UInt = 0

	for i in 0..items.length() {
		if keep(items[i]) {
			items.swap(kept, i)
			kept += 1
		}
	}

	items.splice(kept, items.length() - kept, List[T]())
}

export fn list_compact[T](var items &List[T], same fn(&T, &T) Bool) Void {
	if items.length() < 2 { return }

	var kept UInt = 1

	for i in 1..items.length() {
		if not same(items[kept - 1], items[i]) {
			items.swap(kept, i)
			kept += 1
		}
	}

	items.splice(kept, items.length() - kept, List[T]())
}

export fn list_rotate[T](var items &List[T], by Int) Void {
	size := items.length()
	if size < 2 { return }

	n := size.to_int() or 0
	shift := ((by % n + n) % n).to_uint64() or 0
	if shift == 0 { return }

	reverse_span(items, 0, shift)
	reverse_span(items, shift, size)
	reverse_span(items, 0, size)
}

export fn list_repeated[T Clonable](items &List[T], count UInt) List[T] {
	n := items.length()
	if count == 0 or n == 0 { return [] }

	if count > 9223372036854775807 / n { panic("list size overflow") }

	total := n * count
	var out = List[T](reserve: total)
	out.append_all(items.clone())

	while out.length() < total {
		var piece = out.clone()
		piece.truncate(total - out.length())
		out.append_all(piece)
	}

	return out
}

export fn list_join_fallback[T](items &List[T], separator &String) String {
	n := items.length()
	if n == 0 { return "" }

	var out = f"{items[0]}"
	for i in 1..n {
		out += f"{separator}{items[i]}"
	}
	return out
}

export fn list_take[T Clonable](items &List[T], count UInt) List[T] {
	n := items.length()
	if count == 0 or n == 0 { return List[T]() }

	end := if count < n { count } else { n }
	if view := items.slice(0, end) { return view.clone() }

	return List[T]()
}

export fn list_drop[T Clonable](items &List[T], count UInt) List[T] {
	n := items.length()
	if count == 0 { return items.clone() }
	if count >= n { return List[T]() }
	if view := items.slice(count, n) { return view.clone() }

	return List[T]()
}

export fn list_chunks[T Clonable](items &List[T], size UInt) List[List[T]] {
	n := items.length()
	if size == 0 or n == 0 { return List[List[T]]() }

	width := if size > n { n } else { size }
	var out = List[List[T]](reserve: (n - 1) / width + 1)
	var start UInt = 0

	while start < n {
		end := if start + width < n { start + width } else { n }
		if view := items.slice(start, end) { out.append(view.clone()) }
		start += width
	}

	return out
}

export fn list_windows[T Clonable](items &List[T], size UInt) List[List[T]] {
	n := items.length()
	if size == 0 or size > n { return List[List[T]]() }

	var out = List[List[T]](reserve: n - size + 1)
	for start in 0..(n - size + 1) {
		if view := items.slice(start, start + size) { out.append(view.clone()) }
	}
	return out
}

export fn list_fill[T Clonable](var items &List[T], value T, start, end UInt) Void {
	n := items.length()
	if end < start or end > n {
		panic(
			f"List.fill: start/end must satisfy 0 <= start <= end <= {n}; found start {start} and end {end}"
		)
	}
	if start == end { return }

	for i in start..(end - 1) {
		items.set(i, value.clone())
	}
	items.set(end - 1, value)
}

export fn list_counts[T Hashable & Clonable](items &List[T]) Map[T, UInt] {
	var out = Map[T, UInt]()
	for x in items {
		out.update(x, 0, n => n + 1)
	}
	return out
}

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
	var src = 0..n
	var dst = 0..n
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
	for i in 1..items.length() {
		if compare(items[i], items[i - 1]) < 0 { return false }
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
