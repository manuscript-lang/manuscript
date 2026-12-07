// A loop that builds a list nothing else names, followed by the one loop that reads it
// back, becomes one loop: the reader's body runs where the builder appends, and the
// list never exists (`xs.map(f).filter(g).sum()` without the lists between the stages).
// See design/proposals/self-hosted-list-fusion.md for the conditions and why each
// holds.
import (
	dead_code_sweep from "./dce.ms",
	forward_fold from "./forward.ms",
	successors from "./unwind.ms",
	MIR_NONE,
	MIR_TY_BOOL,
	MIR_TY_FLOAT64,
	MIR_TY_VOID,
	MOP_ADD,
	MOP_ADD_CHK,
	MOP_AND,
	MOP_BCONST,
	MOP_BRIF,
	MOP_CAST,
	MOP_CMP_EQ,
	MOP_CMP_GE,
	MOP_CMP_LT,
	MOP_DIV_CHK,
	MOP_DROP,
	MOP_FCONST,
	MOP_FIELD_GET,
	MOP_ICONST,
	MOP_JMP,
	MOP_LIST_APPEND,
	MOP_LIST_GET,
	MOP_LIST_LEN,
	MOP_LIST_NEW,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MOD_CHK,
	MOP_MUL,
	MOP_MUL_CHK,
	MOP_NEG_CHK,
	MOP_NOT,
	MOP_OR,
	MOP_RET,
	MOP_SUB,
	MOP_SUB_CHK,
	MirEnum,
	MirFunc,
	edge_args_of from "@mir/mir.ms",
	operands_of from "@mir/operands.ms",
	span_none from "@syntax/span.ms",
)

// The operations a fused loop may hold: they read and write locals and this function's
// own lists, or fault by leaving the function; none calls out, parks or stores through
// a pointer, so running the two loops' iterations interleaved has the same effects.
fn is_fusable_op(op UInt8) Bool {
	return (
		op == MOP_ICONST
		or op == MOP_BCONST
		or op == MOP_FCONST
		or op == MOP_LOCAL_LOAD
		or op == MOP_LOCAL_STORE
		or op == MOP_LOCAL_ADDR
		or op == MOP_FIELD_GET
		or op == MOP_ADD
		or op == MOP_SUB
		or op == MOP_MUL
		or op == MOP_ADD_CHK
		or op == MOP_SUB_CHK
		or op == MOP_MUL_CHK
		or op == MOP_DIV_CHK
		or op == MOP_MOD_CHK
		or op == MOP_NEG_CHK
		or op == MOP_NOT
		or op == MOP_AND
		or op == MOP_OR
		or op == MOP_CAST
		or op == MOP_LIST_NEW
		or op == MOP_LIST_LEN
		or op == MOP_LIST_GET
		or op == MOP_LIST_APPEND
		or (op >= MOP_CMP_EQ and op <= MOP_CMP_GE)
	)
}

// Whether a list of this element type holds plain values: no ownership moves through
// the append.
fn is_scalar_ty(ty UInt32) Bool {
	return ty >= MIR_TY_BOOL and ty <= MIR_TY_FLOAT64 and ty != 4 and ty != 14
}

// The operands of the terminator `t`.
fn term_operands(f MirFunc, t UInt32) List[UInt32] {
	if t == MIR_NONE { return [] }

	op := f.ops[t.to_int()]
	var out = edge_args_of(f, t, 0)
	out.extend(edge_args_of(f, t, 1))
	if (op == MOP_BRIF or op == MOP_RET) and f.a[t.to_int()] != MIR_NONE {
		out.append(f.a[t.to_int()])
	}
	return out
}

// What the pass needs to know about one function.
type Facts {
	// For each instruction, the instructions that use its value.
	users List[List[UInt32]]
	// For each local, the instructions that store it, and those that load it.
	stores, loads List[List[UInt32]]
	preds List[List[Int]]
}

fn gather(f MirFunc) Facts {
	var users = f.ops.map(o => List[UInt32]())
	var stores = f.local_types.map(t => List[UInt32]())
	var loads = f.local_types.map(t => List[UInt32]())
	var preds = f.blocks.map(b => List[Int]())

	for b in 0..f.blocks.length() {
		for id in f.blocks[b].insts {
			i := id.to_int()
			for v in operands_of(f, id) {
				if v != MIR_NONE and v.to_int() < users.length() {
					users[v.to_int()].append(id)
				}
			}
			if f.ops[i] == MOP_LOCAL_STORE and f.a[i].to_int() < stores.length() {
				stores[f.a[i].to_int()].append(id)
			}
			if f.ops[i] == MOP_LOCAL_LOAD and f.a[i].to_int() < loads.length() {
				loads[f.a[i].to_int()].append(id)
			}
		}

		term := f.blocks[b].term
		for v in term_operands(f, term) {
			if v.to_int() < users.length() {
				users[v.to_int()].append(term)
			}
		}
		for s in successors(f, b) {
			preds[s].append(b)
		}
	}

	return Facts(users, stores, loads, preds)
}

// The blocks reached from `start` without passing `stop`, or null when one of them
// leaves the set a way other than into `stop` (a return, or a block without a
// terminator).
fn region(f MirFunc, start, stop Int) List[Int]? {
	var seen = f.blocks.map(b => false)
	var order = List[Int]()
	var work = [start]
	seen[start] = true

	while not work.is_empty() {
		b := work.pop() or start
		order.append(b)

		term := f.blocks[b].term
		if term == MIR_NONE or f.ops[term.to_int()] == MOP_RET { return null }

		for s in successors(f, b) {
			if s == stop or seen[s] { continue }

			seen[s] = true
			work.append(s)
		}
	}

	return order
}

fn contains_block(blocks List[Int], b Int) Bool => blocks.contains(b)

// The instruction among `of` that is in block `blk` (by position scan), or -1.
fn pos_in(f MirFunc, blk Int, id UInt32) Int {
	insts := f.blocks[blk].insts
	for k in 0..insts.length() {
		if insts[k] == id { return k }
	}
	return -1
}

// The block that holds instruction `id`, or -1.
fn block_of(f MirFunc, id UInt32) Int {
	for b in 0..f.blocks.length() {
		if pos_in(f, b, id) >= 0 { return b }
	}
	return -1
}

// The locals read and written by the blocks, by their loads, stores and appends.
type Touch {
	reads, writes List[Bool]
}

fn touched(f MirFunc, facts Facts, blocks, skip List[Int]) Touch {
	var reads = f.local_types.map(t => false)
	var writes = f.local_types.map(t => false)

	for b in blocks {
		for id in f.blocks[b].insts {
			i := id.to_int()
			op := f.ops[i]
			loc := f.a[i].to_int()
			if op == MOP_LOCAL_LOAD and loc < reads.length() { reads[loc] = true }
			if op == MOP_LOCAL_STORE and loc < writes.length() { writes[loc] = true }

			if op == MOP_LIST_APPEND {
				target := f.a[f.a[i].to_int()].to_int()

				if target < writes.length() {
					writes[target] = true
					reads[target] = true
				}
			}
		}
	}

	for loc in skip {
		reads[loc] = false
		writes[loc] = false
	}

	return Touch(reads, writes)
}

fn overlap(a, b List[Bool]) Bool {
	for k in 0..a.length() {
		if a[k] and b[k] { return true }
	}
	return false
}

// Whether every instruction of the blocks is one a fused loop may hold, and every
// terminator a jump or a branch.
fn all_fusable(f MirFunc, blocks List[Int]) Bool {
	for b in blocks {
		for id in f.blocks[b].insts {
			if not is_fusable_op(f.ops[id.to_int()]) { return false }
		}

		term := f.blocks[b].term
		if term == MIR_NONE { return false }

		top := f.ops[term.to_int()]
		if top != MOP_JMP and top != MOP_BRIF { return false }
	}

	return true
}

// The instruction of `loc`'s only store, or MIR_NONE when it has none or several.
fn only_store(facts Facts, loc Int) UInt32 {
	if facts.stores[loc].length() != 1 { return MIR_NONE }
	return facts.stores[loc][0]
}

// Tries to fuse the pair whose builder appends to local `target`, via the append
// instruction `app`. Returns whether the function changed.
fn fuse_pair(var f MirFunc, facts Facts, addr_taken List[Bool], app UInt32) Bool {
	ai := app.to_int()
	addr := f.a[ai]
	if f.ops[addr.to_int()] != MOP_LOCAL_ADDR { return false }

	target := f.a[addr.to_int()].to_int()
	if facts.users[addr.to_int()].length() != 1 { return false }
	if target < f.param_count.to_int() { return false }

	// The list is made once, appended in one place and loaded once.
	for b in f.blocks {
		for id in b.insts {
			if (
				f.ops[id.to_int()] == MOP_LOCAL_ADDR
				and f.a[id.to_int()].to_int() == target
				and id != addr
			) { return false }
		}
	}

	init := only_store(facts, target)
	if init == MIR_NONE or f.ops[f.b[init.to_int()].to_int()] != MOP_LIST_NEW { return false }
	if facts.loads[target].length() != 1 { return false }

	loaded := facts.loads[target][0]
	x := block_of(f, loaded)
	s := block_of(f, app)
	if x < 0 or s < 0 { return false }

	// The builder loop: `x` is the exit of its header `hb`.
	if facts.preds[x].length() != 1 { return false }

	hb := facts.preds[x][0]
	hterm := f.blocks[hb].term
	if hterm == MIR_NONE or f.ops[hterm.to_int()] != MOP_BRIF { return false }

	hex := f.b[hterm.to_int()].to_int()
	if f.extra[hex + 1].to_int() != x { return false }

	builder_opt := region(f, f.extra[hex].to_int(), hb)
	if builder_opt == null { return false }

	builder := builder_opt.clone()
	if not contains_block(builder, s) or contains_block(builder, x) { return false }

	for b in builder {
		for sc in successors(f, b) {
			if sc != hb and not contains_block(builder, sc) { return false }
		}
	}

	outside := facts.preds[hb].filter(p => not contains_block(builder, p))
	if outside.length() != 1 { return false }

	pre := outside[0]
	pterm := f.blocks[pre].term
	if pterm == MIR_NONE or f.ops[pterm.to_int()] != MOP_JMP { return false }

	// `x` sets up the reader: it copies the list, takes its length and enters the header.
	xterm := f.blocks[x].term
	if xterm == MIR_NONE or f.ops[xterm.to_int()] != MOP_JMP { return false }

	hr := f.a[xterm.to_int()].to_int()
	if hr == x or hr == hb or contains_block(builder, hr) { return false }

	// The loaded list is measured once and copied into locals (the reader's list, and
	// the copies a call's parameters leave); nothing else uses it.
	var reader_stores = List[UInt32]()
	var aliases = List[Int]()
	var measure = MIR_NONE

	for u in facts.users[loaded.to_int()] {
		ui := u.to_int()

		if f.ops[ui] == MOP_LOCAL_STORE and f.b[ui] == loaded and block_of(f, u) == x {
			loc := f.a[ui].to_int()
			if addr_taken[loc] or facts.stores[loc].length() != 1 { return false }

			reader_stores.append(u)
			aliases.append(loc)
		} else if f.ops[ui] == MOP_LIST_LEN and measure == MIR_NONE {
			measure = u
		} else {
			return false
		}
	}

	if reader_stores.is_empty() or measure == MIR_NONE { return false }

	var rloads = List[UInt32]()
	for loc in aliases {
		rloads.extend(facts.loads[loc])
	}
	if facts.users[measure.to_int()].length() != 1 { return false }

	len_store := facts.users[measure.to_int()][0]
	if f.ops[len_store.to_int()] != MOP_LOCAL_STORE or block_of(f, len_store) != x { return false }
	if block_of(f, measure) != x { return false }

	ll := f.a[len_store.to_int()].to_int()
	if addr_taken[ll] or facts.stores[ll].length() != 1 or facts.loads[ll].length() != 1 { return false }

	// The reader's header: counter < length, then the body or the exit.
	hrins := f.blocks[hr].insts
	if hrins.length() != 3 { return false }

	counter_load := hrins[0]
	length_load := hrins[1]
	compare := hrins[2]
	if f.ops[counter_load.to_int()] != MOP_LOCAL_LOAD { return false }
	if (
		f.ops[length_load.to_int()] != MOP_LOCAL_LOAD
		or f.a[length_load.to_int()].to_int() != ll
	) { return false }
	if (
		f.ops[compare.to_int()] != MOP_CMP_LT
		or f.a[compare.to_int()] != counter_load
		or f.b[compare.to_int()] != length_load
	) {
		return false
	}

	rterm := f.blocks[hr].term
	if (
		rterm == MIR_NONE
		or f.ops[rterm.to_int()] != MOP_BRIF
		or f.a[rterm.to_int()] != compare
	) { return false }

	rex := f.b[rterm.to_int()].to_int()
	body0 := f.extra[rex].to_int()
	exit := f.extra[rex + 1].to_int()
	counter := f.a[counter_load.to_int()].to_int()
	if (
		addr_taken[counter]
		or aliases.contains(counter)
		or counter == ll
		or counter == target
	) { return false }

	// The counter starts in `x` and steps by one in the one latch.
	if facts.stores[counter].length() != 2 { return false }

	var step = MIR_NONE
	var start = MIR_NONE

	for st in facts.stores[counter] {
		if block_of(f, st) == x { start = st } else { step = st }
	}

	if start == MIR_NONE or step == MIR_NONE { return false }

	latch := block_of(f, step)
	if latch < 0 or facts.preds[hr].length() != 2 or not facts.preds[hr].contains(
		latch
	) { return false }

	lterm := f.blocks[latch].term
	if (
		lterm == MIR_NONE
		or f.ops[lterm.to_int()] != MOP_JMP
		or f.a[lterm.to_int()].to_int() != hr
	) { return false }

	bumped := f.b[step.to_int()]
	bi := bumped.to_int()
	if f.ops[bi] != MOP_ADD and f.ops[bi] != MOP_ADD_CHK { return false }

	one := f.b[bi]
	if (
		f.ops[f.a[bi].to_int()] != MOP_LOCAL_LOAD
		or f.a[f.a[bi].to_int()].to_int() != counter
	) { return false }
	if f.ops[one.to_int()] != MOP_ICONST or f.ints[f.a[one.to_int()].to_int()] != 1 { return false }

	// The reader reads its list only by the counter: each load is an element read.
	for ld in rloads {
		if facts.users[ld.to_int()].is_empty() { continue }

		for u in facts.users[ld.to_int()] {
			ui := u.to_int()
			if f.ops[ui] != MOP_LIST_GET or f.a[ui] != ld { return false }

			idx := f.b[ui]
			if (
				f.ops[idx.to_int()] != MOP_LOCAL_LOAD
				or f.a[idx.to_int()].to_int() != counter
			) { return false }
		}
	}

	// The counter is read by the header, the step and element reads, and nothing else;
	// the reader's list and counter are read only inside its body.
	for ld in facts.loads[counter] {
		for u in facts.users[ld.to_int()] {
			ui := u.to_int()
			if u == compare or u == bumped { continue }
			if f.ops[ui] != MOP_LIST_GET { return false }
		}
	}

	body_opt := region(f, body0, hr)
	if body_opt == null { return false }

	body := body_opt.clone()
	for b in body {
		for sc in successors(f, b) {
			if sc != hr and not contains_block(body, sc) { return false }
		}
	}
	if (
		contains_block(body, x)
		or contains_block(body, hb)
		or contains_block(builder, body0)
	) { return false }

	for b in body {
		if contains_block(builder, b) or b == pre { return false }
	}
	if contains_block(body, exit) or exit == hr or exit == x { return false }
	if not contains_block(body, latch) { return false }

	for ld in rloads {
		if not contains_block(body, block_of(f, ld)) { return false }
	}

	for ld in facts.loads[counter] {
		bl := block_of(f, ld)
		if bl != hr and not contains_block(body, bl) { return false }
	}

	// What the fused loop holds must be plain: the builder's loop and the reader's.
	var builder_all = builder.clone()
	builder_all.append(hb)

	var reader_all = body.clone()
	reader_all.append(hr)
	reader_all.append(x)
	if not all_fusable(f, builder_all) or not all_fusable(f, reader_all) { return false }

	// The one append of the builder is this one.
	for b in builder {
		for id in f.blocks[b].insts {
			if f.ops[id.to_int()] == MOP_LIST_APPEND and id != app { return false }
		}
	}

	// Every address taken in these blocks is an append's, and the reader appends only
	// to lists it makes in `x`.
	for b in builder {
		for id in f.blocks[b].insts {
			if f.ops[id.to_int()] == MOP_LOCAL_ADDR and id != addr { return false }
		}
	}

	for b in reader_all {
		for id in f.blocks[b].insts {
			i := id.to_int()

			if f.ops[i] == MOP_LOCAL_ADDR {
				if facts.users[i].length() != 1 { return false }

				user := facts.users[i][0]
				if f.ops[user.to_int()] != MOP_LIST_APPEND or f.a[user.to_int()] != id { return false }

				t := f.a[i].to_int()
				ti := only_store(facts, t)
				if ti == MIR_NONE or block_of(f, ti) != x { return false }
				if f.ops[f.b[ti.to_int()].to_int()] != MOP_LIST_NEW { return false }
			}
		}
	}

	// The two loops share no local that either writes, except the ones the rewrite sets
	// up.
	var own = [target, ll, counter]
	own.extend(aliases)

	mine := touched(f, facts, builder_all, own)
	theirs := touched(f, facts, reader_all, own)
	if overlap(mine.writes, theirs.reads) or overlap(mine.writes, theirs.writes) { return false }
	if overlap(theirs.writes, mine.reads) { return false }

	// The elements are plain values.
	var elem_ty = MIR_NONE
	for ld in rloads {
		for u in facts.users[ld.to_int()] {
			elem_ty = f.tys[u.to_int()]
		}
	}
	if elem_ty == MIR_NONE or not is_scalar_ty(elem_ty) { return false }
	if f.tys[f.b[app.to_int()].to_int()] != elem_ty { return false }

	// ---- the rewrite ----
	elem := f.add_local(elem_ty)

	// `x`'s setup, minus the list, its length and the counter's start, moves above the
	// builder loop.
	var setup = List[UInt32]()

	for id in f.blocks[x].insts {
		if (
			id == loaded
			or reader_stores.contains(id)
			or id == measure
			or id == len_store
		) { continue }

		setup.append(id)
	}

	f.blocks[x].insts = List[UInt32]()
	f.blocks[pre].insts.extend(setup)

	// The builder block splits at the append: the element is stored, the reader's body
	// runs, and its latch goes on with what followed the append.
	sblk := f.blocks[s].clone()
	at := pos_in(f, s, app)
	rest := sblk.insts.slice(at + 1, sblk.insts.length()).get().clone()
	after := f.new_block()
	f.blocks[after.to_int()].insts = rest
	f.blocks[after.to_int()].term = f.blocks[s].term
	f.blocks[after.to_int()].cold = f.blocks[s].cold
	f.blocks[after.to_int()].leaves = f.blocks[s].leaves

	var kept = sblk.insts.take(at).clone()
	kept.append(app)
	f.blocks[s].insts = kept
	f.blocks[s].term = MIR_NONE

	value := f.b[ai]
	f.ops[ai] = MOP_LOCAL_STORE
	f.tys[ai] = MIR_TY_VOID
	f.a[ai] = elem
	f.b[ai] = value
	f.terminate(s.to_uint32() or 0, MOP_JMP, body0.to_uint32() or 0, 0, span_none())
	f.a[lterm.to_int()] = after

	// An element read of the reader is the element stored.
	for ld in rloads {
		for u in facts.users[ld.to_int()] {
			ui := u.to_int()
			f.ops[ui] = MOP_LOCAL_LOAD
			f.a[ui] = elem
			f.b[ui] = 0
		}
	}

	// The builder's exit goes straight to the reader's.
	f.a[xterm.to_int()] = exit.to_uint32() or 0

	// The reader's list no longer exists: the drops of its names go with it.
	for b in 0..f.blocks.length() {
		var left = List[UInt32]()

		for id in f.blocks[b].insts {
			i := id.to_int()
			if f.ops[i] == MOP_DROP and aliases.contains(
				f.a[i].to_int()
			) { continue }

			left.append(id)
		}

		f.blocks[b].insts = left
	}

	return true
}

// Fuses one builder/reader pair in `f`; whether it changed.
fn fuse_once(var f MirFunc) Bool {
	var has_get = false
	var has_append = false

	for op in f.ops {
		if op == MOP_LIST_GET {
			has_get = true
		} else if op == MOP_LIST_APPEND {
			has_append = true
		}

		if has_get and has_append { break }
	}

	if not has_get or not has_append { return false }

	facts := gather(f)
	var addr_taken = f.local_types.map(t => false)

	for b in f.blocks {
		for id in b.insts {
			if f.ops[id.to_int()] == MOP_LOCAL_ADDR {
				loc := f.a[id.to_int()].to_int()
				if loc < addr_taken.length() { addr_taken[loc] = true }
			}
		}
	}

	var appends = List[UInt32]()
	for b in f.blocks {
		for id in b.insts {
			if f.ops[id.to_int()] == MOP_LIST_APPEND {
				appends.append(id)
			}
		}
	}
	for id in appends {
		if fuse_pair(f, facts, addr_taken, id) { return true }
	}
	return false
}

// Fuses every pair it can, one at a time, so a chain fuses from its first stage on.
// Each fusion removes one list, so the loop ends.
export fn fuse_lists(var f MirFunc, enums List[MirEnum]) Bool {
	var changed = false

	while fuse_once(f) {
		changed = true
		forward_fold(f, enums)
		dead_code_sweep(f)
	}

	return changed
}
