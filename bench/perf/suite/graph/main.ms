// Random graph: adjacency lists, BFS, Dijkstra with a priority queue, union-find.
import (
	Deque from "@std/collections/deque.ms",
	PriorityQueue from "@std/collections/queue.ms",
)

type Edge {
	to, w UInt
}

type Item {
	dist, node UInt
}

fn Item.compare(other &Item) Int {
	if self.dist != other.dist { return if self.dist < other.dist { -1 } else { 1 } }
	if self.node != other.node { return if self.node < other.node { -1 } else { 1 } }

	return 0
}

fn lcg(x UInt) UInt {
	return (x * 1103515245 + 12345) % 2147483648
}

fn build(n, m UInt) List[List[Edge]] {
	var adj List[List[Edge]] = []
	for i in 0..n {
		adj.append([])
	}

	var x UInt = 7

	for i in 0..m {
		x = lcg(x)

		a := x % n
		x = lcg(x)

		b := x % n
		x = lcg(x)

		w := 1 + x % 100
		adj[a].append(Edge(b, w))
		adj[b].append(Edge(a, w))
	}

	return adj
}

fn bfs(adj &List[List[Edge]], start UInt) Int {
	var level = List[Int]()
	for i in 0..adj.length() {
		level.append(-1)
	}

	var queue = Deque[UInt]()
	level[start] = 0
	queue.push_back(start)

	var reached = 0
	var depth_sum = 0

	while true {
		next := queue.pop_front()
		if next == null { break }

		u := next
		reached += 1
		depth_sum += level[u]

		for e in adj[u] {
			if level[e.to] < 0 {
				level[e.to] = level[u] + 1
				queue.push_back(e.to)
			}
		}
	}

	return reached * 1000 + depth_sum % 1000
}

fn dijkstra(adj &List[List[Edge]], start UInt) UInt {
	var dist = List[UInt]()
	for i in 0..adj.length() {
		dist.append(1000000000)
	}

	var pq = PriorityQueue[Item]()
	dist[start] = 0
	pq.enqueue(Item(0, start))

	while true {
		next := pq.dequeue()
		if next == null { break }

		it := next
		if it.dist > dist[it.node] { continue }

		for e in adj[it.node] {
			nd := it.dist + e.w

			if nd < dist[e.to] {
				dist[e.to] = nd
				pq.enqueue(Item(nd, e.to))
			}
		}
	}

	var total UInt = 0
	var far UInt = 0

	for d in dist {
		if d < 1000000000 {
			total += d
			if d > far { far = d }
		}
	}

	return total % 1000003 * 1000 + far
}

fn find(parent &List[UInt], x UInt) UInt {
	var r = x
	while parent[r] != r {
		r = parent[r]
	}
	return r
}

fn components(n, m UInt) UInt {
	var parent = List[UInt]()
	for i in 0..n {
		parent.append(i)
	}

	var x UInt = 99
	var count = n

	for i in 0..m {
		x = lcg(x)

		a := find(parent, x % n)
		x = lcg(x)

		b := find(parent, x % n)

		if a != b {
			parent[a] = b
			count -= 1
		}
	}

	return count
}

fn main() Void {
	n UInt := 200000
	adj := build(n, 800000)
	print(f"bfs {bfs(adj, 0)}")
	print(f"dijkstra {dijkstra(adj, 0)}")
	print(f"components {components(n, 150000)}")
}
