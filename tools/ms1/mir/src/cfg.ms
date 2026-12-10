// The control-flow graph of a MIR function: reachable blocks in reverse post-order,
// predecessors and immediate dominators.
import MirFunc, term_targets from "./mir.ms"

export type Cfg {
	// The blocks reachable from block 0, each after the blocks that dominate it.
	order List[Int]
	// The predecessors of each block, counting reachable ones only.
	preds List[List[Int]]
	// The immediate dominator of each reachable block, -1 for an unreachable one;
	// block 0 is its own.
	idom List[Int]
}

// Reverse post-order by depth-first search, then the dominators by Cooper, Harvey and
// Kennedy.
export fn build_cfg(f &MirFunc) Cfg {
	n := f.blocks.length()
	var idom = [-1].repeated(n)
	var rank = [-1].repeated(n)
	var state = [0].repeated(n)
	var next_succ = [0].repeated(n)
	var post = List[Int]()
	var stack = [0]
	state[0] = 1

	while not stack.is_empty() {
		b := stack[stack.length() - 1]
		succ := term_targets(f, f.blocks[b].term)

		if next_succ[b] < succ.length() {
			t := succ[next_succ[b]].to_int()
			next_succ[b] += 1

			if t < n and state[t] == 0 {
				state[t] = 1
				stack.append(t)
			}
		} else {
			post.append(b)
			void stack.pop()
		}
	}

	var order = List[Int]()

	for k in 0..post.length() {
		b := post[post.length() - 1 - k]
		rank[b] = k
		order.append(b)
	}

	var preds = (0..n).map(_i => List[Int]())
	for b in order {
		for t in term_targets(f, f.blocks[b].term) {
			if t.to_int() < n { preds[t.to_int()].append(b) }
		}
	}
	idom[0] = 0

	var changed = true

	while changed {
		changed = false

		for b in order {
			if b == 0 { continue }

			var new_idom = -1

			for p in preds[b] {
				if idom[p] < 0 { continue }

				if new_idom < 0 {
					new_idom = p
					continue
				}

				var x = p
				var y = new_idom

				while x != y {
					while rank[x] > rank[y] { x = idom[x] }
					while rank[y] > rank[x] { y = idom[y] }
				}

				new_idom = x
			}

			if new_idom != idom[b] {
				idom[b] = new_idom
				changed = true
			}
		}
	}

	return Cfg(order, preds, idom)
}

// Every block, each after the blocks that dominate it, then the unreachable ones: the
// order a back end that needs a definition before its uses emits them in.
export fn dominance_order(f &MirFunc) List[Int] {
	var order = build_cfg(f).order
	var seen = [false].repeated(f.blocks.length())
	for b in order { seen[b] = true }
	for b in 0..f.blocks.length() {
		if not seen[b] { order.append(b) }
	}
	return order
}
