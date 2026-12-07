// The control-flow graph of a function as the range analysis needs it: successors,
// predecessors, reverse post order, the loop heads (targets of retreating edges), and
// the body of each loop.
import (
	successors from "./unwind.ms",
	MirFunc from "@mir/mir.ms",
)

export type Cfg {
	succ, pred List[List[Int]]
	rpo List[Int]
	rpo_index List[Int]
	header List[Bool]
}

export fn build_cfg(f MirFunc) Cfg {
	nb := f.blocks.length()
	succ := (0..nb).map(b => successors(f, b).filter(s => s < nb))
	var pred = (0..nb).map(_i => List[Int]())
	for b in 0..nb {
		for s in succ[b] {
			pred[s].append(b)
		}
	}

	// Depth-first from the entry; an edge to a block still on the stack retreats.
	var color = (0..nb).map(_i => 0)
	var header = (0..nb).map(_i => false)
	var post = List[Int]()
	var stack_block = [0]
	var stack_next = [0]
	color[0] = 1

	while not stack_block.is_empty() {
		top := stack_block.length() - 1
		b := stack_block[top]
		i := stack_next[top]

		if i < succ[b].length() {
			stack_next[top] = i + 1

			s := succ[b][i]

			if color[s] == 0 {
				color[s] = 1
				stack_block.append(s)
				stack_next.append(0)
			} else if color[s] == 1 {
				header[s] = true
			}
		} else {
			color[b] = 2
			post.append(b)

			_gone_block := stack_block.pop()
			_gone_next := stack_next.pop()
		}
	}

	rpo := (0..post.length()).map(i => post[post.length() - 1 - i])
	var rpo_index = (0..nb).map(_i => -1)
	for i in 0..rpo.length() {
		rpo_index[rpo[i]] = i
	}
	return Cfg(succ, pred, rpo, rpo_index, header)
}

// The blocks of the loop headed by `h`: `h` and every block that reaches a retreating
// edge into `h` without passing through `h`. Empty when the loop has another way in
// (a predecessor of a body block outside the loop), which structured code never has.
export fn loop_body(cfg Cfg, h Int) List[Bool] {
	nb := cfg.succ.length()
	var body = (0..nb).map(_i => false)
	body[h] = true

	var work = List[Int]()

	for p in cfg.pred[h] {
		if cfg.rpo_index[p] >= cfg.rpo_index[h] and cfg.rpo_index[p] >= 0 {
			if not body[p] {
				body[p] = true
				work.append(p)
			}
		}
	}

	while not work.is_empty() {
		b := work.pop() or 0

		for p in cfg.pred[b] {
			if not body[p] and cfg.rpo_index[p] >= 0 {
				body[p] = true
				work.append(p)
			}
		}
	}

	for b in 0..nb {
		if not body[b] or b == h { continue }

		for p in cfg.pred[b] {
			if not body[p] and cfg.rpo_index[p] >= 0 { return [] }
		}
	}

	return body
}

// Whether the edge from `b` to `s` goes back to a block no later in reverse post order.
export fn retreats(cfg Cfg, b, s Int) Bool => cfg.rpo_index[b] >= cfg.rpo_index[s]
