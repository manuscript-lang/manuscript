import (
	BitSet from "@std/collections/bitset.ms",
	Deque from "@std/collections/deque.ms",
)

/*
Outcome of a topological sort over dense node indices `0..count`: either a valid
dependency order (`Order`) or one directed cycle (`Cycle`) witnessing why no order
exists.
*/
export enum TopoResult {
	// Valid topological order containing every node index `0..count` with each
	// dependency appearing before its dependents.
	Order(
		// Node indices in valid topological order.
		nodes List[UInt32]
	)
	// Directed cycle found when no topological order exists.
	Cycle(
		// Node indices forming one directed cycle in traversal order.
		nodes List[UInt32]
	)
}

/*
A deduplicated FIFO worklist over dense node indices `0..count`, backed by a `BitSet`
and a `Deque[UInt32]`.
Pushing a node that is already queued is an O(1) no-op; once popped, the node may be
queued again when its inputs change. Example:
`var wl = Worklist(); wl.push(0)`.
*/
export type Worklist {
	// Queued nodes in FIFO order. Internal state.
	queue Deque[UInt32] = Deque[UInt32]()
	// Membership bitmap for O(1) deduplication. Internal state.
	queued BitSet = BitSet()
}

// Adds `node` to the back of the worklist if it is not already queued. Returns `true`
// when enqueued, `false` when already present.
fn var Worklist.push(node UInt32) Bool {
	idx := node.to_uint64()
	if self.queued.contains(idx) { return false }

	if _ := self.queued.add(idx) {
		self.queue.push_back(node)
		return true
	}

	return false
}

// Removes and returns the next queued node, or `null` when the worklist is empty.
fn var Worklist.pop() UInt32? {
	node := self.queue.pop_front()
	if node == null { return null }

	self.queued.remove(node.to_uint64())
	return node
}

// Reports whether no nodes remain in the worklist.
fn Worklist.is_empty() Bool {
	return self.queue.is_empty()
}

// Returns the number of currently queued nodes.
fn Worklist.length() UInt {
	return self.queue.length()
}

// Computes a topological ordering of `count` nodes where `edges(u)` returns the list
// of nodes `v` that must come *after* `u` (`u -> v`). Returns `TopoResult.Order` when
// acyclic, or `TopoResult.Cycle` listing a directed cycle when cyclic.
export fn topo_sort(count UInt, edges fn(UInt32) List[UInt32]) TopoResult {
	adj := build_adj(count, edges)
	var indegree = compute_indegrees(count, adj)
	var ready = zero_indegree_queue(count, indegree)
	order := drain_topo(count, adj, indegree, ready)
	if order.length() == count {
		return TopoResult.Order(order)
	}

	return TopoResult.Cycle(find_cycle(count, adj, indegree))
}

// Computes strongly connected components of `count` nodes using iterative Tarjan's
// algorithm (no recursion depth limit). Components are returned in reverse topological
// order (sinks first).
export fn strongly_connected(
	count UInt,
	edges fn(UInt32) List[UInt32]
) List[List[UInt32]] {
	adj := build_adj(count, edges)
	var state = new_tarjan(count)
	for start in 0..count {
		if state.disc[start] == UNVISITED {
			tarjan_visit(state, adj, count, start)
		}
	}
	return state.components
}

// Runs a deduplicated FIFO fixed-point loop starting from `seeds`. `step(node, wl)`
// processes `node` and calls `wl.push(dep)` for any dependents that need recomputation.
export fn run_worklist(seeds &List[UInt32], step fn(UInt32, var &Worklist) Void) Void {
	var wl = Worklist()
	for s in seeds {
		void wl.push(s)
	}

	while true {
		node := wl.pop()
		if node == null { break }

		step(node, wl)
	}
}

UNVISITED UInt32 := 4294967295

type TarjanState {
	disc List[UInt32]
	low List[UInt32]
	on_stack List[Bool]
	edge_at List[UInt]
	timer UInt32
	stack List[UInt32]
	call_stack List[UInt32]
	components List[List[UInt32]]
}

fn build_adj(count UInt, edges fn(UInt32) List[UInt32]) List[List[UInt32]] {
	var adj = List[List[UInt32]](reserve: count)
	for i in 0..count {
		adj.append(edges(i.to_uint32() or 0))
	}
	return adj
}

fn compute_indegrees(count UInt, adj &List[List[UInt32]]) List[UInt32] {
	var indegree = List[UInt32](reserve: count)
	for _i in 0..count {
		indegree.append(0)
	}

	for ns in adj {
		for v in ns {
			vi := v.to_uint64()
			if vi < count { indegree.set(vi, indegree[vi] + 1) }
		}
	}

	return indegree
}

fn zero_indegree_queue(count UInt, indegree &List[UInt32]) Deque[UInt32] {
	var ready = Deque[UInt32]()
	for i in 0..count {
		if indegree[i] == 0 { ready.push_back(i.to_uint32() or 0) }
	}
	return ready
}

fn release_neighbors(
	count UInt, neighbors &List[UInt32], var indegree &List[UInt32],
	var ready &Deque[UInt32]
) Void {
	for v in neighbors {
		vi := v.to_uint64()
		if vi >= count or indegree[vi] == 0 { continue }

		next_deg := indegree[vi] - 1
		indegree.set(vi, next_deg)
		if next_deg == 0 { ready.push_back(v) }
	}
}

fn drain_topo(
	count UInt, adj &List[List[UInt32]], var indegree &List[UInt32],
	var ready &Deque[UInt32]
) List[UInt32] {
	var order = List[UInt32](reserve: count)

	while true {
		u := ready.pop_front()
		if u == null { break }

		order.append(u)
		release_neighbors(count, adj[u.to_uint64()], indegree, ready)
	}

	return order
}

fn new_tarjan(count UInt) TarjanState {
	var disc = List[UInt32](reserve: count)
	var low = List[UInt32](reserve: count)
	var on_stack = List[Bool](reserve: count)
	var edge_at = List[UInt](reserve: count)

	for _i in 0..count {
		disc.append(UNVISITED)
		low.append(UNVISITED)
		on_stack.append(false)
		edge_at.append(0)
	}

	return TarjanState(
		disc: disc, low: low, on_stack: on_stack, edge_at: edge_at, timer: 0, stack: [],
		call_stack: [], components: []
	)
}

fn tarjan_push(var state &TarjanState, idx UInt, node UInt32) Void {
	state.disc.set(idx, state.timer)
	state.low.set(idx, state.timer)
	state.timer += 1
	state.stack.append(node)
	state.on_stack.set(idx, true)
	state.call_stack.append(node)
}

fn tarjan_pop_component(var state &TarjanState, root UInt32) Void {
	var comp = List[UInt32]()

	while true {
		w := state.stack.pop()
		if w == null { break }

		state.on_stack.set(w.to_uint64(), false)
		comp.append(w)
		if w == root { break }
	}

	state.components.append(comp)
}

fn tarjan_finish_node(var state &TarjanState, top UInt32, ui UInt) Void {
	void state.call_stack.pop()
	if state.low[ui] == state.disc[ui] {
		tarjan_pop_component(state, top)
	}

	parent := state.call_stack.last()
	if parent == null { return }

	pi := parent.to_uint64()
	if state.low[ui] < state.low[pi] {
		state.low.set(pi, state.low[ui])
	}
}

fn tarjan_visit(
	var state &TarjanState, adj &List[List[UInt32]], count, start UInt
) Void {
	tarjan_push(state, start, start.to_uint32() or 0)

	while true {
		top := state.call_stack.last()
		if top == null { break }

		ui := top.to_uint64()
		ei := state.edge_at[ui]

		if ei >= adj[ui].length() {
			tarjan_finish_node(state, top, ui)
			continue
		}

		state.edge_at.set(ui, ei + 1)

		v := adj[ui][ei]
		vi := v.to_uint64()
		if vi >= count { continue }

		if state.disc[vi] == UNVISITED {
			tarjan_push(state, vi, v)
		} else if state.on_stack[vi] and state.disc[vi] < state.low[ui] {
			state.low.set(ui, state.disc[vi])
		}
	}
}

fn slice_cycle(path &List[UInt32], start UInt32) List[UInt32] {
	var cycle = List[UInt32]()
	var copying = false

	for node in path {
		if node == start { copying = true }
		if copying { cycle.append(node) }
	}

	return cycle
}

type CycleState {
	color List[UInt8]
	edge_at List[UInt]
}

fn search_cycle_from(
	count UInt, adj &List[List[UInt32]], indegree &List[UInt32], var state &CycleState,
	start UInt
) List[UInt32]? {
	var path = List[UInt32]()
	state.color.set(start, 1)
	path.append(start.to_uint32() or 0)

	while true {
		top := path.last()
		if top == null { return null }

		ui := top.to_uint64()
		ei := state.edge_at[ui]

		if ei >= adj[ui].length() {
			state.color.set(ui, 2)
			void path.pop()
			continue
		}

		state.edge_at.set(ui, ei + 1)

		v := adj[ui][ei]
		vi := v.to_uint64()
		if vi >= count or indegree[vi] == 0 { continue }
		if state.color[vi] == 1 { return slice_cycle(path, v) }

		if state.color[vi] == 0 {
			state.color.set(vi, 1)
			path.append(v)
		}
	}
}

// Extracts one directed cycle among nodes that remained with non-zero indegree.
fn find_cycle(
	count UInt, adj &List[List[UInt32]], indegree &List[UInt32]
) List[UInt32] {
	var color = List[UInt8](reserve: count)
	var edge_at = List[UInt](reserve: count)

	for _i in 0..count {
		color.append(0)
		edge_at.append(0)
	}

	var state = CycleState(color: color, edge_at: edge_at)

	for start in 0..count {
		if indegree[start] == 0 or state.color[start] != 0 { continue }

		found := search_cycle_from(count, adj, indegree, state, start)
		if found != null { return found }
	}

	return []
}
