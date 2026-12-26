import panic from "@std/core.ms"

/*
A disjoint-set (union-find) structure over dense `0..length()` indices with path
halving and union by rank.
Use it for type unification, equivalence classes, and connected components in
near-constant amortized time per operation. Example:
`var uf = union_find(4); uf.union(0, 1)`.
*/
export type UnionFind {
	// Parent pointer per node (`parent[i] == i` for roots). Internal state.
	parent List[UInt32] = []
	// Approximate tree height per root. Internal state.
	rank List[UInt8] = []
}

// Adds a new singleton set and returns its index.
fn var UnionFind.add() UInt32 {
	raw := self.parent.length().to_uint32()
	if raw == null { panic("UnionFind: exceeded UInt32 capacity") }
	self.parent.append(raw)
	self.rank.append(0)
	return raw
}

// Returns the representative root of `node`, compressing the path in place.
fn var UnionFind.find(node UInt32) UInt32 {
	var x = node

	while self.parent[x.to_uint64()] != x {
		p := self.parent[x.to_uint64()]
		gp := self.parent[p.to_uint64()]
		self.parent.set(x.to_uint64(), gp)
		x = gp
	}

	return x
}

// Merges the sets containing `a` and `b`. Returns `true` when two distinct sets were
// merged and `false` when they were already in the same set.
fn var UnionFind.union(a, b UInt32) Bool {
	ra := self.find(a)
	rb := self.find(b)
	if ra == rb { return false }

	rank_a := self.rank[ra.to_uint64()]
	rank_b := self.rank[rb.to_uint64()]

	if rank_a < rank_b {
		self.parent.set(ra.to_uint64(), rb)
	} else if rank_a > rank_b {
		self.parent.set(rb.to_uint64(), ra)
	} else {
		self.parent.set(rb.to_uint64(), ra)
		self.rank.set(ra.to_uint64(), rank_a + 1)
	}

	return true
}

// Reports whether `a` and `b` belong to the same set, compressing both paths.
fn var UnionFind.same(a, b UInt32) Bool {
	return self.find(a) == self.find(b)
}

// Returns the number of elements tracked.
fn UnionFind.length() UInt {
	return self.parent.length()
}

// Reports whether no elements have been added.
fn UnionFind.is_empty() Bool {
	return self.parent.is_empty()
}

// Creates a `UnionFind` pre-populated with `count` singleton sets `0..count`.
export fn union_find(count UInt) UnionFind {
	var parent = List[UInt32](reserve: count)
	var rank = List[UInt8](reserve: count)

	for i in 0..count {
		raw := i.to_uint32()
		if raw == null { panic("UnionFind: exceeded UInt32 capacity") }
		parent.append(raw)
		rank.append(0)
	}

	return UnionFind(parent: parent, rank: rank)
}
