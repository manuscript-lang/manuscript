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

export fn build_cfg(f &MirFunc) Cfg {
	nb := f.blocks.length()
	succ := (0..nb).map(
		b => successors(f, b.to_int_wrapping()).filter(
			s => (s < nb.to_int_wrapping())
		)
	)
	var pred = (0..nb).map(_i => List[Int]())
	for b in 0..nb {
		for s in succ[b] {
			pred[s].append(b.to_int_wrapping())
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
		top := stack_block.length().to_int_wrapping() - 1
		b := stack_block[top]
		i := stack_next[top]

		if i < succ[b].length().to_int_wrapping() {
			stack_next[top.to_uint64_wrapping()] = i + 1

			s := succ[b][i]

			if color[s] == 0 {
				color[s.to_uint64_wrapping()] = 1
				stack_block.append(s)
				stack_next.append(0)
			} else if color[s] == 1 {
				header[s.to_uint64_wrapping()] = true
			}
		} else {
			color[b.to_uint64_wrapping()] = 2
			post.append(b)
			void stack_block.pop()
			void stack_next.pop()
		}
	}

	rpo := (0..post.length().to_int_wrapping()).map(
		i => post[(post.length() - 1).to_int_wrapping() - i]
	)
	var rpo_index = (0..nb).map(_i => -1)
	for i in 0..rpo.length().to_int_wrapping() {
		rpo_index[rpo[i].to_uint64_wrapping()] = i
	}
	return Cfg(succ, pred, rpo, rpo_index, header)
}

// The blocks of the loop headed by `h`: `h` and every block that reaches a retreating
// edge into `h` without passing through `h`. Empty when the loop has another way in
// (a predecessor of a body block outside the loop), which structured code never has.
export fn loop_body(cfg &Cfg, h Int) List[Bool] {
	nb := cfg.succ.length()
	var body = (0..nb).map(_i => false)
	body[h.to_uint64_wrapping()] = true

	var work = List[Int]()

	for p in cfg.pred[h] {
		if cfg.rpo_index[p] >= cfg.rpo_index[h] and cfg.rpo_index[p] >= 0 {
			if not body[p] {
				body[p.to_uint64_wrapping()] = true
				work.append(p)
			}
		}
	}

	while not work.is_empty() {
		b := work.pop() or 0

		for p in cfg.pred[b] {
			if not body[p] and cfg.rpo_index[p] >= 0 {
				body[p.to_uint64_wrapping()] = true
				work.append(p)
			}
		}
	}

	for b in 0..nb {
		if not body[b] or b.to_int_wrapping() == h { continue }

		for p in cfg.pred[b] {
			if not body[p] and cfg.rpo_index[p] >= 0 { return [] }
		}
	}

	return body
}

// Whether the edge from `b` to `s` goes back to a block no later in reverse post order.
export fn retreats(cfg &Cfg, b, s Int) Bool => cfg.rpo_index[b] >= cfg.rpo_index[s]
