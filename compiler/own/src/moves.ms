// Move diagnostics read off the flow graph: a move is an error when the value it hands
// on, or a view of it, is used later on some path, and when what is moved is a view and
// not an owner. This is the whole use-after-move rule; the walk over HIR it replaces
// carried the same state by hand.
import (
	param_span from "./facts.ms",
	type_copies, type_looks from "@flow/copies.ms",
	Facts, NO_USE, back_step, live_out, overlap_use from "@flow/facts.ms",
	ENV_SELF,
	FE_BIND,
	FE_COPY,
	FE_DEF,
	FE_MOVE,
	FE_MUTATE,
	FE_READ,
	FE_SET,
	FE_TEMP,
	FE_UNWIND,
	Flow,
	captures_changed from "@flow/flow.ms",
	NO_PLACE, Places from "@flow/places.ms",
	HIR_NONE,
	HK_BLOCK,
	HK_BYTES_VIEW,
	HK_CALL,
	HK_CAST,
	HK_CLOSURE,
	HK_EXPR_STMT,
	HK_FIELD_GET,
	HK_FOR_LIST,
	HK_FOR_RANGE,
	HK_IF,
	HK_INDIRECT_CALL,
	HK_LIST_APPEND,
	HK_LIST_CLONE,
	HK_LIST_GET,
	HK_LIST_GET_OPT,
	HK_LIST_LIT,
	HK_LOCAL_ADDR,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_LOCAL_SET,
	HK_MAP_GET,
	HK_MAP_KEYS,
	HK_MAP_VALUES,
	HK_MATCH,
	HK_NULLABLE_OR,
	HK_NULLABLE_UNWRAP,
	HK_PROMISE_WAIT,
	HK_RES_UNWRAP_OK,
	HK_RETURN,
	HK_STRUCT_INIT,
	HK_STR_LINES,
	HK_STR_SPLIT,
	HK_STR_TRIM,
	HK_STR_VIEW,
	HK_STR_VIEW_BYTES,
	HK_TRY,
	HK_WHILE,
	HirFunc,
	HirModule from "@hir/hir.ms",
	declared_name from "@hir/type_show.ms",
	TY_STRING,
	is_bytes_repr,
	is_fn_ty,
	is_list_ty,
	is_map_ty,
	is_nullable_ty,
	is_promise_ty,
	is_struct_ty,
	nullable_inner,
	struct_idx from "@hir/types.ms",
	LineTable from "@syntax/diag.ms",
	Diagnostic, Span from "@syntax/span.ms",
)

// `line:column` of `node`, or empty when the module's line table is not at hand.
fn where(hir HirModule, tables List[LineTable], node UInt32) String {
	span := hir.span(node)
	file := span.file.to_int()
	if file >= tables.length() { return "" }

	at := tables[file].line_col(span.start)
	return f"{at.line}:{at.column}"
}

fn where_span(tables List[LineTable], span Span) String {
	file := span.file.to_int()
	if file >= tables.length() { return "" }

	at := tables[file].line_col(span.start)
	return f"{at.line}:{at.column}"
}

// For a bound-method member expression (`xs.pop`), returns the span of the method
// name after `.` so diagnostics point at `pop` rather than `xs`.
fn place_text_name(hir HirModule, func HirFunc, places Places, place UInt32) String {
	var fields = List[UInt32]()
	var cur = place

	while cur.to_int() >= places.locals {
		fields.append(places.field[cur.to_int()])
		cur = places.parent[cur.to_int()]
	}

	root := cur.to_int()
	var out = func.local_names[root].clone()
	var ty = func.local_types[root]
	var i = fields.length() - 1

	while i >= 0 {
		fi := fields[i].to_int()

		if is_struct_ty(ty) {
			st := hir.structs[struct_idx(ty)]
			if fi < st.field_names.length() {
				out = f"{out}.{st.field_names[fi]}"
			}
			if fi < st.field_types.length() {
				ty = st.field_types[fi]
			}
		}

		i -= 1
	}

	return out
}

fn member_name_span(sources List[String], span Span) Span {
	file := span.file.to_int()
	if file >= sources.length() { return span.clone() }

	src := sources[file]
	s := span.start.to_int()
	e := span.end.to_int()
	if s < 0 or e > src.length() or s >= e { return span.clone() }

	dot := src.view(s, e).last_index_of(".")
	if dot != null and s + dot + 1 < e {
		return Span(span.file, (s + dot + 1).to_uint32() or span.start, span.end)
	}

	return span.clone()
}

// `line:column` of a binding, advancing past `var ` on `HK_LOCAL_DEF` so mutable
// borrow positions point at the binding name.
fn where_binding(
	hir HirModule,
	tables List[LineTable],
	sources List[String],
	node UInt32,
	is_mut Bool,
) String {
	span := hir.span(node)
	file := span.file.to_int()
	if file >= tables.length() { return "" }

	var start = span.start

	if is_mut and hir.tag(node) == HK_LOCAL_DEF and file < sources.length() {
		src := sources[file]
		s := start.to_int()
		if s >= 0 and s + 4 <= src.length() and src.view(s, s + 4) == "var " {
			start += 4
		}
	}

	at := tables[file].line_col(start)
	return f"{at.line}:{at.column}"
}

fn where_local_span(
	hir HirModule,
	func HirFunc,
	tables List[LineTable],
	sources List[String],
	local Int,
	node UInt32,
	is_mut Bool,
) String {
	vsp := func.local_spans.get(local.to_uint32() or 0)

	if vsp != null and vsp.file.to_int() < tables.length() {
		lc := tables[vsp.file.to_int()].line_col(vsp.start)
		return f"{lc.line}:{lc.column}"
	}

	return where_binding(hir, tables, sources, node, is_mut)
}

// Walks field/index/unwrap accesses down to the base local expression for clearer
// use-after-move positions (`gate` in `gate.name`).
fn base_use_node(hir HirModule, node UInt32) UInt32 {
	var cur = node

	while cur != HIR_NONE {
		tag := hir.tag(cur)

		if (
			tag == HK_FIELD_GET
			or tag == HK_LIST_GET
			or tag == HK_MAP_GET
			or tag == HK_NULLABLE_UNWRAP
		) {
			cur = hir.lhs(cur)
			continue
		}

		break
	}

	return cur
}

// Whether nothing reads the value after this point except through `local`: the owner
// and every other view of it are finished, so the last name may take the value.
fn last_name(flow Flow, facts Facts, row List[UInt32], owner, local UInt32) Bool {
	if overlap_use(flow, row, owner) != NO_USE { return false }

	places := flow.places.count()

	for view in 0..flow.places.locals {
		if view == local.to_int() or facts.alias[view] != owner { continue }
		if row[places + view] != NO_USE { return false }
	}

	return true
}

fn is_iface_ty(hir HirModule, ty UInt32) Bool {
	return is_struct_ty(ty) and hir.structs[struct_idx(ty)].is_iface
}

fn is_resource_ty(hir HirModule, resources List[Bool], ty UInt32) Bool {
	var cur = ty
	while is_nullable_ty(cur) {
		cur = nullable_inner(cur)
	}
	return (
		is_struct_ty(cur)
		and struct_idx(cur) < resources.length()
		and resources[struct_idx(cur)]
	)
}

fn is_slice_call(hir HirModule, node UInt32) Bool {
	if node == HIR_NONE or hir.tag(
		node
	) != HK_CALL { return false }

	callee := hir.lhs(node).to_int()
	if callee >= hir.funcs.length() { return false }

	name := declared_name(hir.funcs[callee].name)
	ex := hir.rhs(node).to_int()
	argc := hir.extra[ex].to_int()

	if name == "slice" and argc > 0 {
		recv := hir.extra[ex + 1]
		return hir.funcs[callee].ret_borrow or is_list_ty(hir.ty(recv))
	}

	if name == "chars" and argc > 0 {
		recv := hir.extra[ex + 1]
		return hir.funcs[callee].ret_borrow or hir.ty(recv) == TY_STRING
	}

	return false
}

fn is_unwrap_method_call(hir HirModule, node UInt32) Bool {
	if node == HIR_NONE or hir.tag(
		node
	) != HK_CALL { return false }

	callee := hir.lhs(node).to_int()
	if callee >= hir.funcs.length() { return false }

	name := declared_name(hir.funcs[callee].name)
	return name == "get_or" or name == "or_else" or name == "get"
}

fn is_cloned_node(cloned List[Bool], node UInt32) Bool {
	idx := node.to_int()
	return idx < cloned.length() and cloned[idx]
}

// Source local borrowed by a native view initializer (`text.view(...)`,
// `xs.slice(...).get_or(...)`, `var entry = m.get(k) or ...`), or -1.
fn block_first_temp_init(
	hir HirModule,
	func HirFunc,
	node UInt32,
	prefix String,
) UInt32 {
	if node == HIR_NONE or hir.tag(
		node
	) != HK_BLOCK { return HIR_NONE }
	if hir.rhs(node) == 0 { return HIR_NONE }

	first := hir.extra[hir.lhs(node).to_int()]
	if hir.tag(first) != HK_LOCAL_DEF { return HIR_NONE }

	lid := hir.lhs(first).to_int()
	if (
		lid >= func.local_names.length()
		or not func.local_names[lid].starts_with(prefix)
	) {
		return HIR_NONE
	}

	return hir.rhs(first)
}

fn view_source_local(
	hir HirModule,
	func HirFunc,
	cloned List[Bool],
	node UInt32,
	is_mut Bool,
) Int {
	if node == HIR_NONE or is_cloned_node(cloned, node) { return -1 }

	var cur = node
	var via_or = false

	while cur != HIR_NONE {
		if is_cloned_node(cloned, cur) { return -1 }

		tag := hir.tag(cur)

		if (
			tag == HK_NULLABLE_OR
			or tag == HK_TRY
			or tag == HK_NULLABLE_UNWRAP
			or tag == HK_RES_UNWRAP_OK
		) {
			if tag == HK_NULLABLE_OR { via_or = true }
			cur = hir.lhs(cur)
			continue
		}

		if tag == HK_BLOCK {
			var inner = block_first_temp_init(hir, func, cur, "__rg_r_")
			if inner == HIR_NONE {
				inner = block_first_temp_init(hir, func, cur, "__roe_")
			}
			if inner == HIR_NONE {
				inner = block_first_temp_init(hir, func, cur, "__rge_")
			}
			if inner == HIR_NONE {
				inner = block_first_temp_init(hir, func, cur, "__ro_")
			}
			if inner == HIR_NONE {
				inner = block_first_temp_init(hir, func, cur, "__rgo_r_")
			}

			if inner != HIR_NONE {
				cur = inner
				continue
			}
		}

		if is_unwrap_method_call(hir, cur) {
			ex := hir.rhs(cur).to_int()

			if hir.extra[ex].to_int() > 0 {
				cur = hir.extra[ex + 1]
				continue
			}
		}

		break
	}

	if cur == HIR_NONE or is_cloned_node(cloned, cur) { return -1 }

	tag := hir.tag(cur)
	if (
		tag == HK_STR_VIEW
		or tag == HK_BYTES_VIEW
		or tag == HK_STR_TRIM
		or tag == HK_STR_VIEW_BYTES
		or tag == HK_STR_SPLIT
		or tag == HK_STR_LINES
		or (tag == HK_MAP_KEYS and is_map_ty(hir.ty(hir.lhs(cur))))
		or tag == HK_MAP_VALUES
	) {
		return unwrap_local(hir, hir.lhs(cur))
	}
	if (
		not type_copies(hir, hir.ty(node))
		and (
			(
				is_mut
				and via_or
				and (tag == HK_MAP_GET or tag == HK_LIST_GET_OPT)
			)
			or (not is_mut and tag == HK_MAP_GET)
		)
	) {
		return unwrap_local(hir, hir.lhs(cur))
	}

	if tag == HK_BLOCK {
		sl_src := block_first_temp_init(hir, func, cur, "__lsl_s_")
		if sl_src != HIR_NONE and is_list_ty(hir.ty(sl_src)) {
			return unwrap_local(hir, sl_src)
		}
	}

	if tag == HK_CALL {
		callee := hir.lhs(cur).to_int()

		if callee < hir.funcs.length() {
			cname := declared_name(hir.funcs[callee].name)
			ex := hir.rhs(cur).to_int()
			if (
				(
					cname == "msrt_string_chars"
					or cname == "msrt_string_lines"
				)
				and hir.extra[ex].to_int() > 0
			) {
				return unwrap_local(hir, hir.extra[ex + 1])
			}
		}
	}

	if is_slice_call(hir, cur) {
		ex := hir.rhs(cur).to_int()
		if hir.extra[ex].to_int() > 0 {
			return unwrap_local(hir, hir.extra[ex + 1])
		}
	}

	return -1
}

fn add_view_borrow(var viewed_by Map[Int, List[Int]], src_root, lo Int) Void {
	var vlist = if viewed_by.contains(src_root) {
		viewed_by[src_root].clone()
	} else {
		List[Int]()
	}
	if not vlist.contains(lo) { vlist.append(lo) }
	viewed_by[src_root] = vlist
}

export fn is_bound_method(hir HirModule, closure_node UInt32) Bool {
	if closure_node == HIR_NONE or hir.tag(
		closure_node
	) != HK_CLOSURE { return false }

	fid := hir.lhs(closure_node).to_int()
	return fid < hir.funcs.length() and hir.funcs[fid].name.starts_with("__bm_")
}

fn is_promise_type(hir HirModule, ty UInt32) Bool {
	if is_promise_ty(ty) { return true }
	if not is_struct_ty(ty) { return false }

	dn := declared_name(hir.structs[struct_idx(ty)].name)
	return dn == "Promise" or dn.starts_with("Promise[") or dn.starts_with("Promise__")
}

export fn is_promise_call(hir HirModule, node UInt32) Bool {
	if node == HIR_NONE or hir.tag(
		node
	) != HK_CALL { return false }
	return is_promise_type(hir, hir.ty(node))
}

// Peels desugaring wrappers (`HK_BLOCK` from named/default args, `HK_PROMISE_WAIT`,
// `HK_TRY`, `HK_EXPR_STMT`) around a `promise(...)` call, returning the `HK_CALL` node
// or `HIR_NONE`.
fn collect_nested_promise_args(
	hir HirModule,
	node UInt32,
	var local_inits Map[UInt32, UInt32],
	var out Set[UInt32],
) Void {
	if node == HIR_NONE { return }

	if is_promise_call(hir, node) {
		ex := hir.rhs(node).to_int()
		argc := hir.extra[ex].to_int()
		for i in 0..argc {
			collect_nested_promise_args(hir, hir.extra[ex + 1 + i], local_inits, out)
		}

		if argc > 0 {
			arg0 := hir.extra[ex + 1]
			var cur = unwrap_block_tail(hir, arg0)
			out.add(arg0)
			out.add(cur)

			var steps = 0

			while hir.tag(cur) == HK_LOCAL_GET and steps < 8 {
				steps += 1

				init_n := local_inits.get(hir.lhs(cur))
				if init_n == null { break }

				out.add(init_n)
				cur = unwrap_block_tail(hir, init_n)
				out.add(cur)
			}
		}

		return
	}

	tag := hir.tag(node)

	if tag == HK_BLOCK {
		ex := hir.lhs(node).to_int()
		cnt := hir.rhs(node).to_int()
		for i in 0..cnt {
			collect_nested_promise_args(hir, hir.extra[ex + i], local_inits, out)
		}
		return
	}

	if tag == HK_LOCAL_DEF or tag == HK_LOCAL_SET {
		if tag == HK_LOCAL_DEF {
			local_inits[hir.lhs(node)] = hir.rhs(node)
		}
		collect_nested_promise_args(hir, hir.rhs(node), local_inits, out)
		return
	}

	if (
		tag == HK_EXPR_STMT
		or tag == HK_RETURN
		or tag == HK_PROMISE_WAIT
		or tag == HK_TRY
	) {
		collect_nested_promise_args(hir, hir.lhs(node), local_inits, out)
		return
	}

	if tag == HK_CALL or tag == HK_STRUCT_INIT {
		ex := hir.rhs(node).to_int()
		cnt := hir.extra[ex].to_int()
		for i in 0..cnt {
			collect_nested_promise_args(hir, hir.extra[ex + 1 + i], local_inits, out)
		}
		return
	}

	if tag == HK_LIST_LIT {
		ex := hir.lhs(node).to_int()
		cnt := hir.extra[ex].to_int()
		for i in 0..cnt {
			collect_nested_promise_args(hir, hir.extra[ex + 1 + i], local_inits, out)
		}
		return
	}

	if tag == HK_LIST_APPEND {
		collect_nested_promise_args(hir, hir.rhs(node), local_inits, out)
		return
	}

	if tag == HK_WHILE or tag == HK_NULLABLE_OR {
		collect_nested_promise_args(hir, hir.lhs(node), local_inits, out)
		collect_nested_promise_args(hir, hir.rhs(node), local_inits, out)
		return
	}

	if tag == HK_IF {
		collect_nested_promise_args(hir, hir.lhs(node), local_inits, out)

		ex := hir.rhs(node).to_int()
		collect_nested_promise_args(hir, hir.extra[ex], local_inits, out)
		collect_nested_promise_args(hir, hir.extra[ex + 1], local_inits, out)
		return
	}

	if tag == HK_FOR_LIST {
		ex := hir.rhs(node).to_int()
		collect_nested_promise_args(hir, hir.extra[ex], local_inits, out)
		collect_nested_promise_args(hir, hir.extra[ex + 1], local_inits, out)
		return
	}

	if tag == HK_FOR_RANGE {
		ex := hir.rhs(node).to_int()
		collect_nested_promise_args(hir, hir.extra[ex + 2], local_inits, out)
		return
	}

	if tag == HK_MATCH {
		collect_nested_promise_args(hir, hir.lhs(node), local_inits, out)

		ex := hir.rhs(node).to_int()
		ac := hir.extra[ex].to_int()
		for i in 0..ac {
			collect_nested_promise_args(
				hir,
				hir.extra[ex + 1 + i * 3 + 2],
				local_inits,
				out,
			)
		}
	}
}

fn unwrap_promise_call(hir HirModule, node UInt32) UInt32 {
	var cur = node
	var steps = 0

	while cur != HIR_NONE and steps < 16 {
		steps += 1
		if is_promise_call(hir, cur) { return cur }

		tag := hir.tag(cur)

		if tag == HK_EXPR_STMT or tag == HK_PROMISE_WAIT or tag == HK_TRY {
			cur = hir.lhs(cur)
			continue
		}

		if tag == HK_BLOCK {
			cnt := hir.rhs(cur).to_int()
			if cnt <= 0 { return HIR_NONE }

			cur = hir.extra[hir.lhs(cur).to_int() + cnt - 1]
			continue
		}

		if tag == HK_CALL {
			ex := hir.rhs(cur).to_int()

			if hir.extra[ex].to_int() > 0 {
				a0 := hir.extra[ex + 1]

				if is_promise_type(hir, hir.ty(a0)) {
					cur = a0
					continue
				}
			}
		}

		break
	}

	return HIR_NONE
}

// If `node` is a `Promise.wait()` (or `HK_PROMISE_WAIT`), returns the receiver
// expression whose `FE_MOVE` consumes the promise in place rather than escaping it.
fn promise_wait_receiver(hir HirModule, node UInt32) UInt32 {
	var cur = node
	var steps = 0

	while cur != HIR_NONE and steps < 16 {
		steps += 1

		tag := hir.tag(cur)
		if tag == HK_PROMISE_WAIT {
			return hir.lhs(cur)
		}

		if tag == HK_EXPR_STMT or tag == HK_TRY {
			cur = hir.lhs(cur)
			continue
		}

		if tag == HK_BLOCK {
			cnt := hir.rhs(cur).to_int()
			if cnt <= 0 { return HIR_NONE }

			cur = hir.extra[hir.lhs(cur).to_int() + cnt - 1]
			continue
		}

		if tag == HK_CALL and not is_promise_type(hir, hir.ty(cur)) {
			ex := hir.rhs(cur).to_int()

			if hir.extra[ex].to_int() > 0 {
				a0 := hir.extra[ex + 1]
				if is_promise_type(hir, hir.ty(a0)) { return a0 }
			}
		}

		break
	}

	return HIR_NONE
}

// Peels `HK_BLOCK` / `HK_EXPR_STMT` wrappers (such as default-argument binding blocks
// around an argument) to reach the inner value expression (`HK_LOCAL_GET` /
// `HK_CLOSURE`).
fn unwrap_block_tail(hir HirModule, node UInt32) UInt32 {
	var cur = node
	var steps = 0

	while cur != HIR_NONE and steps < 16 {
		steps += 1

		tag := hir.tag(cur)

		if tag == HK_EXPR_STMT {
			cur = hir.lhs(cur)
			continue
		}

		if tag == HK_BLOCK {
			cnt := hir.rhs(cur).to_int()
			if cnt <= 0 { break }

			cur = hir.extra[hir.lhs(cur).to_int() + cnt - 1]
			continue
		}

		break
	}

	return cur
}

export fn unwrap_local(hir HirModule, node UInt32) Int {
	var cur = node

	while cur != HIR_NONE {
		tag := hir.tag(cur)
		if tag == HK_LOCAL_GET or tag == HK_LOCAL_ADDR {
			return hir.lhs(cur).to_int()
		}

		if tag == HK_NULLABLE_UNWRAP or tag == HK_CAST {
			cur = hir.lhs(cur)
			continue
		}

		break
	}

	return -1
}

export fn closure_captures(hir HirModule, closure_node UInt32) List[UInt32] {
	if closure_node == HIR_NONE or hir.tag(
		closure_node
	) != HK_CLOSURE { return [] }

	env := hir.rhs(closure_node)
	if env == HIR_NONE { return [] }

	tag := hir.tag(env)
	if tag == HK_LOCAL_ADDR or tag == HK_LOCAL_GET { return [env] }
	if tag != HK_STRUCT_INIT { return [] }

	ex := hir.rhs(env).to_int()
	argc := hir.extra[ex].to_int()
	bm := is_bound_method(hir, closure_node)
	var out = List[UInt32]()

	for i in 0..argc {
		var cap = hir.extra[ex + 1 + i]

		if bm and i == 0 {
			ctag := hir.tag(cap)
			if ctag == HK_LIST_CLONE and not hir.cloned_nodes.any(cn => cn == cap) {
				cap = hir.lhs(cap)
			}
		}

		out.append(cap)
	}

	return out
}

export type ClosureChange {
	env_field, node UInt32
}

export fn capture_changes(flow Flow) List[ClosureChange] {
	var out = List[ClosureChange]()

	for block in flow.blocks {
		for event in block.events {
			if event.kind != FE_MUTATE { continue }

			local := flow.places.root(event.place).to_int()
			var field = ENV_SELF

			if flow.env_fields[local] >= 0 {
				field = flow.env_fields[local].to_uint32() or 0
			} else if local != 0 {
				continue
			}

			out.append(ClosureChange(field, event.node))
		}
	}

	return out
}

export fn captures_called(hir HirModule, flow Flow) List[UInt32] {
	var out = List[UInt32]()

	for block in flow.blocks {
		for event in block.events {
			if event.kind != FE_UNWIND or event.node == HIR_NONE { continue }
			if hir.tag(event.node) != HK_INDIRECT_CALL { continue }

			callee := hir.lhs(event.node)
			lo := unwrap_local(hir, callee)
			if lo < 0 or lo >= flow.env_fields.length() { continue }
			if flow.env_fields[lo] < 0 { continue }

			field := flow.env_fields[lo].to_uint32() or 0
			if not out.contains(field) { out.append(field) }
		}
	}

	return out
}

export fn closure_mutated_locals(
	hir HirModule,
	closure_of Map[Int, UInt32],
	mutates,
	calls_env Map[UInt32, List[UInt32]],
	cl_node UInt32,
	var visited Set[UInt32],
) List[Int] {
	var out = List[Int]()
	if cl_node == HIR_NONE or hir.tag(
		cl_node
	) != HK_CLOSURE { return out }
	if visited.contains(cl_node) { return out }

	visited.add(cl_node)

	fid := hir.lhs(cl_node)
	env := hir.rhs(cl_node)
	caps := closure_captures(hir, cl_node)

	if env != HIR_NONE and hir.tag(env) == HK_LOCAL_ADDR {
		lo := hir.lhs(env).to_int()
		if not out.contains(lo) { out.append(lo) }
	}

	if mutates.contains(fid) {
		for field in mutates[fid] {
			var cap = HIR_NONE

			if field == ENV_SELF {
				if not caps.is_empty() { cap = caps[0] }
			} else if field.to_int() < caps.length() {
				cap = caps[field.to_int()]
			}

			lo := unwrap_local(hir, cap)
			if lo >= 0 and not out.contains(
				lo
			) { out.append(lo) }
		}
	}

	if calls_env.contains(fid) {
		for field in calls_env[fid] {
			if field.to_int() >= caps.length() { continue }

			lo := unwrap_local(hir, caps[field.to_int()])
			if lo < 0 or not closure_of.contains(
				lo
			) { continue }

			sub := closure_mutated_locals(
				hir,
				closure_of,
				mutates,
				calls_env,
				closure_of[lo],
				visited,
			)
			for s in sub {
				if not out.contains(s) { out.append(s) }
			}
		}
	}

	return out
}

fn report_capture_conflict(
	hir HirModule,
	func HirFunc,
	tables List[LineTable],
	sources List[String],
	bound_node Map[Int, UInt32],
	is_method_val Set[Int],
	facts Facts,
	var reported Set[String],
	var diags List[Diagnostic],
	borrower,
	local Int,
	node UInt32,
	verb String,
) Void {
	key := f"{borrower}:{local}"
	if reported.contains(key) { return }

	reported.add(key)

	name := func.local_names[local]
	alias := func.local_names[borrower]
	bnode := bound_node.get(borrower) or facts.bound[borrower]
	at := if is_method_val.contains(borrower) {
		where_span(tables, member_name_span(sources, hir.span(bnode)))
	} else {
		where(hir, tables, bnode)
	}
	msg := if is_method_val.contains(borrower) {
		f"cannot {verb} `{name}` while `{alias}` borrows it (method value, at {at}); finish using `{alias}` before this, or build `{alias}` from a clone: bind `.clone()` of the captured value first and capture that binding"
	} else {
		f"cannot {verb} `{name}` while `{alias}` captures it (closure, at {at}); finish using `{alias}` before this, or capture a clone: bind `.clone()` of the value first and capture that binding"
	}
	diags.append(Diagnostic("ownership", hir.span(node).clone(), msg, code: "MS3000"))
}

export type Moves {
	diags List[Diagnostic]
	// For a closure body: the environment fields running it changes.
	changed List[UInt32]
	// For a closure body: the mutation sites of captured environment fields.
	changes List[ClosureChange] = []
	// For a closure body: the environment fields it calls as closures.
	calls_env List[UInt32] = []
}

export fn check_moves(
	hir HirModule,
	func HirFunc,
	flow Flow,
	facts Facts,
	tables List[LineTable],
	closure_at UInt32,
	reported_try,
	reported_held Set[UInt32] = Set[UInt32](),
	mutates,
	calls_env Map[UInt32, List[UInt32]] = Map[UInt32, List[UInt32]](),
	captured_vars Set[UInt32] = Set[UInt32](),
	cloned,
	resources List[Bool] = [],
	sources List[String] = [],
	reported_loop_mut Set[UInt32] = Set[UInt32](),
) Moves {
	var diags = List[Diagnostic]()
	locals := flow.places.locals
	places := flow.places.count()

	// Collect closure/bound-method bindings, escaped locals, and capture relationships.
	var closure_of = Map[Int, UInt32]()
	var bound_node = Map[Int, UInt32]()
	var is_method_val = Set[Int]()
	var is_promise_local = Set[Int]()
	var escaped_locals = Set[Int]()
	var escaping_closures = Set[UInt32]()
	var viewed_by = Map[Int, List[Int]]()
	var view_bound = Map[Int, UInt32]()
	var kept_params = Set[Int]()
	for cl in flow.owned_closures {
		escaping_closures.add(cl)
	}

	var promise_arg_nodes = Set[UInt32]()
	var returned_promise_args = List[UInt32]()
	var promise_local_inits = Map[UInt32, UInt32]()
	collect_nested_promise_args(hir, func.body, promise_local_inits, promise_arg_nodes)

	for block in flow.blocks {
		for event in block.events {
			var cand = HIR_NONE
			var wait_recv = HIR_NONE

			if event.kind == FE_UNWIND or event.kind == FE_TEMP {
				cand = unwrap_promise_call(hir, event.node)
				wait_recv = promise_wait_receiver(hir, event.node)
			} else if (
				event.kind == FE_DEF
				and event.node != HIR_NONE
				and hir.tag(event.node) == HK_LOCAL_DEF
			) {
				rhs := hir.rhs(event.node)
				cand = unwrap_promise_call(hir, rhs)
				wait_recv = promise_wait_receiver(hir, rhs)
			}

			if wait_recv != HIR_NONE {
				promise_arg_nodes.add(wait_recv)
				promise_arg_nodes.add(unwrap_block_tail(hir, wait_recv))
			}

			if cand != HIR_NONE {
				ex := hir.rhs(cand).to_int()

				if hir.extra[ex].to_int() > 0 {
					arg0 := hir.extra[ex + 1]
					inner := unwrap_block_tail(hir, arg0)
					promise_arg_nodes.add(arg0)
					promise_arg_nodes.add(inner)

					if (
						flow.returned.contains(event.node)
						or flow.returned.contains(cand)
					) {
						returned_promise_args.append(inner)

						if hir.tag(inner) == HK_LOCAL_GET {
							init_n := promise_local_inits.get(hir.lhs(inner))

							if init_n != null {
								returned_promise_args.append(init_n)
								returned_promise_args.append(
									unwrap_block_tail(
										hir,
										init_n,
									)
								)
							}
						}
					}
				}
			}
		}
	}

	for ret_node in flow.returned {
		cand := unwrap_promise_call(hir, ret_node)

		if cand != HIR_NONE {
			ex := hir.rhs(cand).to_int()

			if hir.extra[ex].to_int() > 0 {
				arg0 := hir.extra[ex + 1]
				inner := unwrap_block_tail(hir, arg0)
				promise_arg_nodes.add(arg0)
				promise_arg_nodes.add(inner)
				returned_promise_args.append(inner)

				if hir.tag(inner) == HK_LOCAL_GET {
					init_n := promise_local_inits.get(hir.lhs(inner))

					if init_n != null {
						returned_promise_args.append(init_n)
						returned_promise_args.append(unwrap_block_tail(hir, init_n))
					}
				}
			}
		}
	}

	for block in flow.blocks {
		for event in block.events {
			if event.kind == FE_MOVE and not promise_arg_nodes.contains(event.node) {
				escaped_locals.add(flow.places.root(event.place).to_int())
			}
			if (
				event.kind != FE_DEF
				or event.node == HIR_NONE
				or hir.tag(event.node) != HK_LOCAL_DEF
			) {
				continue
			}

			lo := flow.places.root(event.place).to_int()
			rhs := hir.rhs(event.node)
			if rhs == HIR_NONE { continue }

			pcall := if is_promise_type(hir, hir.ty(rhs)) {
				unwrap_promise_call(hir, rhs)
			} else {
				HIR_NONE
			}

			if hir.tag(rhs) == HK_CLOSURE {
				closure_of[lo] = rhs

				if is_bound_method(hir, rhs) {
					is_method_val.add(lo)
					bound_node[lo] = rhs
				} else {
					bound_node[lo] = event.node
				}
			} else if pcall != HIR_NONE {
				ex := hir.rhs(pcall).to_int()

				if hir.extra[ex].to_int() > 0 {
					arg0 := unwrap_block_tail(hir, hir.extra[ex + 1])

					if hir.tag(arg0) == HK_CLOSURE {
						closure_of[lo] = arg0
						bound_node[lo] = event.node
						is_promise_local.add(lo)
					} else if hir.tag(arg0) == HK_LOCAL_GET {
						src := hir.lhs(arg0).to_int()

						if closure_of.contains(src) {
							closure_of[lo] = closure_of[src]
							bound_node[lo] = event.node
							is_promise_local.add(lo)
						}
					}
				}
			} else if hir.tag(rhs) == HK_LOCAL_GET {
				src := hir.lhs(rhs).to_int()

				if closure_of.contains(src) {
					closure_of[lo] = closure_of[src]
					bound_node[lo] = bound_node.get(src) or event.node
					if is_method_val.contains(src) {
						is_method_val.add(lo)
					}
					if is_promise_local.contains(src) {
						is_promise_local.add(lo)
					}
				}
			} else if not flow.temps[lo] {
				if facts.alias[lo].to_int() == lo {
					src := view_source_local(hir, func, cloned, rhs, flow.mutable[lo])

					if src >= 0 and src < locals and src != lo {
						src_root := facts.alias[src].to_int()
						add_view_borrow(viewed_by, src_root, lo)
						view_bound[lo] = event.node
					}
				}

				if hir.tag(rhs) == HK_CALL {
					cfid := hir.lhs(rhs).to_int()

					if (
						cfid >= 0
						and cfid < hir.funcs.length()
						and hir.funcs[cfid].ret_borrow
					) {
						cex := hir.rhs(rhs).to_int()
						cargc := hir.extra[cex].to_int()
						cf := hir.funcs[cfid]
						primary := facts.alias[lo].to_int()

						for ai in 0..cargc {
							if ai >= cf.param_modes.length() or cf.param_modes[ai] != 2 {
								continue
							}

							asrc := view_source_local(
								hir,
								func,
								cloned,
								hir.extra[cex + 1 + ai],
								false,
							)

							if asrc >= 0 and asrc < locals and asrc != lo {
								aroot := facts.alias[asrc].to_int()
								if aroot == primary { continue }

								add_view_borrow(viewed_by, aroot, lo)
								view_bound[lo] = event.node
							}
						}
					}
				}
			}
		}
	}

	for cl in flow.escaping_closures {
		if not promise_arg_nodes.contains(cl) {
			escaping_closures.add(cl)
		}
	}

	for arg0 in returned_promise_args {
		if hir.tag(arg0) == HK_CLOSURE {
			escaping_closures.add(arg0)
		} else if hir.tag(arg0) == HK_LOCAL_GET {
			src := hir.lhs(arg0).to_int()
			if closure_of.contains(src) {
				escaping_closures.add(closure_of[src])
			}
		}
	}

	for lo in escaped_locals {
		if closure_of.contains(lo) {
			escaping_closures.add(closure_of[lo])
		}
	}

	// Track non-`move` function-typed (or non-copy `or`-unwrapped) parameters kept by
	// return or escaping closure.
	if closure_at == HIR_NONE {
		for ret_node in flow.returned {
			rlo := if hir.tag(ret_node) == HK_NULLABLE_OR {
				unwrap_local(hir, hir.lhs(ret_node))
			} else {
				unwrap_local(hir, ret_node)
			}

			if (
				rlo >= 0
				and rlo < func.param_names.length()
				and (
					is_fn_ty(func.param_types[rlo])
					or (
						hir.tag(ret_node) == HK_NULLABLE_OR
						and hir.tag(
							hir.lhs(ret_node)
						) == HK_LOCAL_GET
						and not flow.copies[rlo]
						and (
							(
								rlo < func.param_has_typevar.length()
								and func.param_has_typevar[
									rlo
								]
							)
							or is_resource_ty(
								hir,
								resources,
								func.param_types[rlo],
							)
						)
					)
				)
			) {
				is_var := rlo < func.param_is_var.length() and func.param_is_var[rlo]
				mode := if rlo < func.param_modes.length() { func.param_modes[rlo] } else { 0 }
				if not is_var and mode != 1 {
					kept_params.add(rlo)
				}
			}
		}

		// A function returning Promise[T] lets its caller's promise-escape analysis
		// govern the closure's captures rather than requiring `move` on the callback.
		if not is_promise_type(hir, func.ret_type) {
			for cl in escaping_closures {
				for cap in closure_captures(hir, cl) {
					clo := unwrap_local(hir, cap)

					if (
						clo >= 0
						and clo < func.param_names.length()
						and is_fn_ty(func.param_types[clo])
					) {
						is_var := (
							clo < func.param_is_var.length()
							and func.param_is_var[clo]
						)
						mode := if clo < func.param_modes.length() {
							func.param_modes[clo]
						} else {
							0
						}
						if not is_var and mode != 1 { kept_params.add(clo) }
					}
				}
			}
		}
	}

	// Report mutating bound method values that escape.
	var reported_mut_bm = Set[UInt32]()

	for cl in escaping_closures {
		if not is_bound_method(hir, cl) or reported_mut_bm.contains(
			cl
		) { continue }

		var visited = Set[UInt32]()
		mut_locals := closure_mutated_locals(
			hir,
			closure_of,
			mutates,
			calls_env,
			cl,
			visited,
		)
		if mut_locals.is_empty() { continue }

		reported_mut_bm.add(cl)

		recv_lo := mut_locals[0]
		recv_name := if recv_lo < func.local_names.length() {
			func.local_names[recv_lo].clone()
		} else {
			""
		}
		if recv_name.is_empty() { continue }

		diags.append(
			Diagnostic(
				"ownership",
				member_name_span(sources, hir.span(cl)),
				f"this method value changes `{recv_name}`, so it cannot be returned, stored or passed to a moving parameter; keep it local, or write a closure that returns a new value instead of changing `{recv_name}`",
				code: "MS3000",
			)
		)
	}

	// Map each captured local to the closure/bound-method bindings that capture it.
	// Escaping closures own their captures rather than borrowing them (promises and
	// local closures borrow).
	var captured_by = Map[Int, List[Int]]()

	for lo in 0..locals {
		if flow.temps[lo] or not closure_of.contains(lo) { continue }
		if (
			escaping_closures.contains(closure_of[lo])
			and not is_promise_local.contains(lo)
			and not is_method_val.contains(lo)
		) {
			continue
		}

		caps := closure_captures(hir, closure_of[lo])

		for cap in caps {
			cap_lo := unwrap_local(hir, cap)
			if cap_lo < 0 or cap_lo == lo { continue }

			var list = if captured_by.contains(cap_lo) {
				captured_by[cap_lo].clone()
			} else {
				List[Int]()
			}

			if not list.contains(lo) {
				list.append(lo)
				captured_by[cap_lo] = list
			}
		}
	}

	// Map capture expressions of escaping closures to their closure node.
	var escaping_cap_closure = Map[UInt32, UInt32]()

	for cl in escaping_closures {
		if is_bound_method(hir, cl) { continue }

		for cap in closure_captures(hir, cl) {
			escaping_cap_closure[cap] = cl
			if hir.tag(cap) == HK_NULLABLE_UNWRAP {
				escaping_cap_closure[hir.lhs(cap)] = cl
			}
		}
	}

	var reported_cap_borrow = Set[String]()
	var reported_esc_cap = Set[String]()
	var reported_view_borrow = Set[String]()

	// Precompute owner -> non-temp view locals once so each move/mutate event only
	// checks actual views of `local` instead of scanning `0..locals`.
	var views_of = Map[Int, List[Int]]()

	for view in 0..locals {
		if flow.temps[view] { continue }

		primary := facts.alias[view].to_int()
		if primary != view { add_view_borrow(views_of, primary, view) }

		if facts.extra_aliases.contains(view) {
			for o in facts.extra_aliases[view] {
				oi := o.to_int()
				if oi != view { add_view_borrow(views_of, oi, view) }
			}
		}
	}

	has_cap_unwind := not captured_by.is_empty() and not closure_of.is_empty()
	has_esc_method := not escaped_locals.is_empty() and not is_method_val.is_empty()
	has_esc_cap := not escaping_cap_closure.is_empty()

	for b in 0..flow.blocks.length() {
		if not facts.reachable[b] { continue }

		events := flow.blocks[b].events
		if events.is_empty() { continue }

		var needs_check = false

		for ev in events {
			if (
				ev.kind == FE_MOVE
				or ev.kind == FE_MUTATE
				or ev.kind == FE_SET
				or ev.kind == FE_BIND
				or (ev.kind == FE_UNWIND and has_cap_unwind)
				or (ev.kind == FE_DEF and has_esc_method)
				or (ev.kind == FE_READ and has_esc_cap)
			) {
				needs_check = true
				break
			}
		}

		if not needs_check { continue }

		var row = live_out(flow, facts.live_in, b)
		var e = events.length()

		while e > 0 {
			e -= 1

			event := events[e]

			if event.kind == FE_UNWIND {
				if event.node != HIR_NONE and hir.tag(event.node) == HK_INDIRECT_CALL {
					callee := hir.lhs(event.node)
					callee_lo := unwrap_local(hir, callee)

					if callee_lo >= 0 and closure_of.contains(callee_lo) {
						var visited = Set[UInt32]()
						mut_locals := closure_mutated_locals(
							hir,
							closure_of,
							mutates,
							calls_env,
							closure_of[callee_lo],
							visited,
						)

						for mut_lo in mut_locals {
							if not captured_by.contains(
								mut_lo
							) { continue }

							for borrower in captured_by[mut_lo] {
								if borrower == callee_lo or flow.temps[borrower] { continue }
								if (
									overlap_use(
										flow,
										row,
										borrower.to_uint32() or 0,
									) == NO_USE
								) { continue }

								report_capture_conflict(
									hir,
									func,
									tables,
									sources,
									bound_node,
									is_method_val,
									facts,
									reported_cap_borrow,
									diags,
									borrower,
									mut_lo,
									callee,
									"change",
								)
							}
						}
					}
				}

				continue
			}

			if event.kind == FE_TEMP or event.kind == FE_COPY { continue }

			whole := flow.places.root(event.place)
			local := whole.to_int()
			owner := facts.alias[local]

			// Escaping bound method value moves its receiver at the binding site.
			if (
				event.kind == FE_DEF
				and escaped_locals.contains(local)
				and is_method_val.contains(local)
				and closure_of.contains(local)
			) {
				cl := closure_of[local]
				caps := closure_captures(hir, cl)

				if not caps.is_empty() and not reported_mut_bm.contains(cl) {
					cap := caps[0]
					cap_lo := unwrap_local(hir, cap)

					if cap_lo >= 0 and not flow.copies[cap_lo] {
						used := overlap_use(flow, row, cap_lo.to_uint32() or 0)

						if used != NO_USE and used != cap and used != cl {
							pos := where(hir, tables, used)
							later := if pos.is_empty() { "" } else { f" at {pos}" }
							cap_name := func.local_names[cap_lo]
							diags.append(
								Diagnostic(
									"ownership",
									hir.span(
										cap
									).clone(),
									f"`{cap_name}` is moved here but used again{later}; a value has one owner, so move it only at its last use, or pass `{cap_name}.clone()` if the original is still needed",
									code: "MS3000",
								)
							)
						}
					}
				}
			}

			// Escaping closure capturing a copy `var` (stale value) or a borrowed value
			// that flow emitted as FE_READ (e.g., unwrapped view or escaping promise).
			if event.kind == FE_READ and escaping_cap_closure.contains(event.node) {
				cl := escaping_cap_closure[event.node]
				esc_key := f"{cl}:{local}"

				if not reported_esc_cap.contains(esc_key) {
					name := func.local_names[local]
					is_captured_var := (
						flow.env_fields[local] >= 0
						and captured_vars.contains(
							flow.env_fields[
								local
							].to_uint32() or 0
						)
					)

					if flow.copies[local] and (func.local_mut[local] or is_captured_var) {
						used := overlap_use(flow, row, whole)
						again := (
							used != NO_USE
							or (
								closure_at != HIR_NONE
								and flow.env_fields[
									local
								] >= 0
							)
						)

						if again {
							reported_esc_cap.add(esc_key)

							later_node := if used != NO_USE { used } else { closure_at }
							pos := where(hir, tables, later_node)
							later := if pos.is_empty() { "" } else { f" at {pos}" }
							diags.append(
								Diagnostic(
									"ownership",
									hir.span(
										cl
									).clone(),
									f"this closure outlives the statement but captures the `var` `{name}`, which is used again{later}; the closure would keep a stale value, so bind an immutable snapshot with `snapshot := {name}` before the closure and capture `snapshot`",
									code: "MS3000",
								)
							)
						}
					} else if (
						not flow.copies[local]
						and not is_fn_ty(
							func.local_types[local]
						)
						and (
							owner != whole
							or flow.kept[local]
							or (
								closure_at != HIR_NONE
								and flow.env_fields[
									local
								] >= 0
							)
						)
					) {
						reported_esc_cap.add(esc_key)
						diags.append(
							Diagnostic(
								"ownership",
								hir.span(cl).clone(),
								f"this closure outlives the statement but captures `{name}`, which is borrowed, not owned; bind `own := {name}.clone()` before the closure and capture `own` instead",
								code: "MS3000",
							)
						)
					}
				}
			}

			taking := (
				event.kind == FE_MOVE
				or (
					event.kind == FE_BIND
					and (facts.taken.get(event.node) or false)
				)
			)
			changing := event.kind == FE_MUTATE or event.kind == FE_SET

			// Changing, reassigning, or moving a local captured by a live closure or
			// bound method (including copy scalars like `var n = 1; read := () => n`).
			if (taking or changing) and captured_by.contains(local) {
				verb := if event.kind == FE_SET {
					"reassign"
				} else if taking {
					"move"
				} else {
					"change"
				}

				for borrower in captured_by[local] {
					if borrower == local or flow.temps[borrower] { continue }
					if overlap_use(flow, row, borrower.to_uint32() or 0) == NO_USE { continue }
					if (
						hir.tag(event.node) == HK_LOCAL_GET
						and hir.lhs(
							event.node
						).to_int() == borrower
					) {
						continue
					}

					report_capture_conflict(
						hir,
						func,
						tables,
						sources,
						bound_node,
						is_method_val,
						facts,
						reported_cap_borrow,
						diags,
						borrower,
						local,
						event.node,
						verb,
					)
				}
			}

			// Changing, reassigning, or moving a local borrowed by a live native view
			// (`text.view(...)`, `xs.slice(...).get_or(...)`,
			// `var entry = m.get(k) or ...`).
			if (taking or changing) and viewed_by.contains(local) {
				verb := if event.kind == FE_SET {
					"reassign"
				} else if taking {
					"move"
				} else {
					"change"
				}
				name := func.local_names[local]

				for viewer in viewed_by[local] {
					if viewer == local or flow.temps[viewer] { continue }
					if overlap_use(flow, row, viewer.to_uint32() or 0) == NO_USE { continue }
					if reported_loop_mut.contains(
						hir.span(event.node).start
					) { continue }

					vkey := f"{viewer}:{local}"
					if reported_view_borrow.contains(
						vkey
					) { continue }

					reported_view_borrow.add(vkey)

					alias := func.local_names[viewer]
					bnode := view_bound.get(viewer) or facts.bound[viewer]
					at := where_local_span(
						hir,
						func,
						tables,
						sources,
						viewer,
						bnode,
						flow.mutable[viewer],
					)
					how := if flow.mutable[viewer] { "mutable borrow" } else { "binding of a part of it" }
					diags.append(
						Diagnostic(
							"ownership",
							hir.span(event.node).clone(),
							f"cannot {verb} `{name}` while `{alias}` borrows it ({how}, at {at}); finish using `{alias}` before this, or give `{alias}` its own value by ending its initializer with `.clone()`",
							code: "MS3000",
						)
					)
				}
			}

			is_record_destruct := (
				event.kind == FE_BIND
				and hir.tag(event.node) == HK_LOCAL_DEF
				and is_struct_ty(func.local_types[local])
				and event.into.to_int() < func.local_names.length()
				and func.local_names[event.into.to_int()].starts_with(
					"__ds_"
				)
			)

			if (taking or changing or is_record_destruct) and not flow.copies[local] {
				name := func.local_names[local]

				if (
					(taking or is_record_destruct)
					and event.place == whole
					and closure_at == HIR_NONE
					and local < func.param_is_var.length()
					and func.param_is_var[local]
					and not is_fn_ty(func.local_types[local])
					and not flow.self_assign_moves.contains(
						event.node
					)
				) {
					rep_node := if (
						event.kind == FE_BIND
						and hir.tag(event.node) == HK_LOCAL_DEF
					) {
						hir.rhs(event.node)
					} else {
						event.node
					}
					msg := if is_resource_ty(hir, resources, func.local_types[local]) {
						f"cannot move `{name}` out of the function: the caller keeps ownership of a var parameter and closes it; a resource cannot be cloned, so change it in place"
					} else {
						f"cannot move `{name}` out of the function: the caller keeps ownership of a var parameter; return `{name}.clone()` or change the value in place"
					}
					diags.append(
						Diagnostic(
							"ownership",
							hir.span(rep_node).clone(),
							msg,
							code: "MS3000",
						)
					)
				} else if (
					taking
					and event.place == whole
					and closure_at == HIR_NONE
					and local < func.param_names.length()
					and not (
						local < func.param_is_var.length()
						and func.param_is_var[local]
					)
					and not (
						local < func.param_modes.length()
						and func.param_modes[local] == 1
					)
					and is_resource_ty(
						hir,
						resources,
						func.param_types[local],
					)
				) {
					kept_params.add(local)
					diags.append(
						Diagnostic(
							"ownership",
							hir.span(event.node).clone(),
							f"cannot pass `{name}` as a `move` receiver: it is not declared `move`, so the caller keeps it; write `move {name} <Type>` in the signature",
							code: "MS3000",
						)
					)
				} else if (
					taking
					and closure_at != HIR_NONE
					and event.place == whole
					and owner.to_int() == 0
					and local != 0
				) {
					if hir.tag(event.node) == HK_CLOSURE {
						esc_key := f"{event.node}:{local}"

						if not reported_esc_cap.contains(esc_key) {
							reported_esc_cap.add(esc_key)
							diags.append(
								Diagnostic(
									"ownership",
									hir.span(
										event.node
									).clone(),
									f"this closure outlives the statement but captures `{name}`, which is borrowed, not owned; bind `own := {name}.clone()` before the closure and capture `own` instead",
									code: "MS3000",
								)
							)
						}
					} else {
						diags.append(
							Diagnostic(
								"ownership",
								hir.span(
									event.node
								).clone(),
								f"`{name}` is moved here but used again when the closure at {where(hir, tables, closure_at)} that captures it runs again; a value has one owner, so move it only at its last use, or pass `{name}.clone()` if the original is still needed",
								code: "MS3000",
							)
						)
					}
				} else if (
					taking
					and event.place == whole
					and hir.tag(event.node) == HK_CLOSURE
					and type_looks(hir, func.local_types[local])
				) {
					diags.append(
						Diagnostic(
							"ownership",
							hir.span(event.node).clone(),
							f"this closure outlives the statement but captures `{name}`, which looks at a value another binding owns; capture a `.clone()` of the part it needs, or keep the closure local",
							code: "MS3000",
						)
					)
				} else if (
					taking
					and event.place == whole
					// A temporary the compiler made reads its value in place.
					and not (flow.temps[local] and owner != whole)
					and (owner != whole or flow.kept[local])
					// A record that holds a `&` field is its own value: it can move,
					// but not outlive what it looks at.
					and (
						flow.kept[local]
						or not type_looks(
							hir,
							func.local_types[local],
						)
					)
					and not (
						flow.kept[local]
						and func.param_modes[local] == 2
						and flow.returned.contains(event.node)
						and hir.tag(
							event.node
						) != HK_NULLABLE_OR
					)
					and not (
						(
							facts.soft[local]
							or (
								flow.temps[
									owner.to_int()
								]
								and not is_list_ty(
									func.local_types[
										owner.to_int()
									]
								)
							)
						)
						and not flow.kept[local]
						and not flow.kept[owner.to_int()]
						and not flow.mutable[local]
						and last_name(
							flow,
							facts,
							row,
							owner,
							whole,
						)
					)
					and not (
						owner == whole
						and flow.kept[local]
						and local < func.param_has_typevar.length()
						and func.param_has_typevar[local]
						and not is_resource_ty(
							hir,
							resources,
							func.local_types[local],
						)
					)
					and not reported_try.contains(event.node)
					and not reported_held.contains(event.node)
					and not (
						hir.tag(event.node) == HK_CLOSURE
						and reported_esc_cap.contains(
							f"{event.node}:{local}"
						)
					)
					and not (
						flow.returned.contains(event.node)
						and owner.to_int() < func.param_modes.length()
						and func.param_modes[
							owner.to_int()
						] == 2
						and is_iface_ty(hir, hir.ty(event.node))
					)
					and not (
						hir.tag(event.node) != HK_CLOSURE
						and is_bytes_repr(hir.ty(event.node))
					)
					and not (
						hir.tag(event.node) == HK_CLOSURE
						and is_fn_ty(func.local_types[local])
					)
				) {
					if hir.tag(event.node) == HK_CLOSURE {
						reported_esc_cap.add(f"{event.node}:{local}")
					}

					message := if hir.tag(event.node) == HK_CLOSURE {
						f"this closure outlives the statement but captures `{name}`, which is borrowed, not owned; bind `own := {name}.clone()` before the closure and capture `own` instead"
					} else {
						f"`{name}` is a view of another value, not an owner, and cannot be moved here; take the owner with `move`, or pass `{name}.clone()`"
					}
					diags.append(
						Diagnostic(
							"ownership",
							hir.span(event.node).clone(),
							message,
							code: "MS3000",
						)
					)
				} else if owner == whole and not flow.temps[local] {
					// A view of this value read later: the value cannot move or change.
					if views_of.contains(local) {
						for view in views_of[local] {
							if row[places + view] == NO_USE { continue }

							// A view of one field survives a change of another.
							at := facts.source[view]
							if (
								at != NO_PLACE
								and flow.places.root(
									at
								) == whole
								and not flow.places.within(
									at,
									event.place,
								)
								and not flow.places.within(
									event.place,
									at,
								)
							) { continue }
							if reported_loop_mut.contains(
								hir.span(
									event.node
								).start
							) { continue }

							is_field_set := (
								event.kind == FE_SET
								and event.place != whole
							)
							verb := if is_field_set {
								"change"
							} else if event.kind == FE_SET {
								"reassign"
							} else if taking {
								"move"
							} else {
								"change"
							}
							target_name := if event.place != whole {
								place_text_name(hir, func, flow.places, event.place)
							} else {
								name.clone()
							}
							diag_span := if is_field_set {
								member_name_span(sources, hir.span(event.node))
							} else {
								hir.span(event.node).clone()
							}
							alias := func.local_names[view]
							at := where_local_span(
								hir,
								func,
								tables,
								sources,
								view,
								facts.bound[view],
								flow.mutable[view],
							)
							how := if flow.mutable[view] {
								"mutable borrow"
							} else {
								"binding of a part of it"
							}
							diags.append(
								Diagnostic(
									"ownership",
									diag_span,
									f"cannot {verb} `{target_name}` while `{alias}` borrows it ({how}, at {at}); finish using `{alias}` before this, or give `{alias}` its own value by ending its initializer with `.clone()`",
									code: "MS3000",
								)
							)
						}
					}

					if taking and event.place == whole {
						used := overlap_use(flow, row, event.place)

						if used != NO_USE {
							is_bm := (
								hir.tag(
									event.node
								) == HK_CLOSURE
								and hir.lhs(
									event.node
								).to_int() < hir.funcs.length()
								and hir.funcs[
									hir.lhs(
										event.node
									).to_int()
								].name.starts_with("__bm_")
							)
							is_local_promise_arg := (
								promise_arg_nodes.contains(
									event.node
								)
								and not returned_promise_args.contains(
									event.node
								)
							)

							if is_bm or is_local_promise_arg {
								back_step(flow, facts.alias, row, event)
								continue
							}

							pos := where(hir, tables, base_use_node(hir, used))
							later := if used == event.node {
								" on the next loop iteration"
							} else if pos.is_empty() {
								""
							} else {
								f" at {pos}"
							}
							message := if hir.tag(event.node) == HK_CLOSURE {
								f"this closure outlives the statement, so it takes `{name}` with it, but `{name}` is used again{later}; capture `{name}.clone()` to keep the original"
							} else if is_resource_ty(
								hir,
								resources,
								func.local_types[local],
							) {
								f"`{name}` is moved here but used again{later}; a resource has one owner and cannot be cloned, so move it only at its last use, or pass it where it is only read"
							} else {
								f"`{name}` is moved here but used again{later}; a value has one owner, so move it only at its last use, or pass `{name}.clone()` if the original is still needed"
							}
							diags.append(
								Diagnostic(
									"ownership",
									hir.span(
										event.node
									).clone(),
									message,
									code: "MS3000",
								)
							)
						}
					}
				}
			}

			back_step(flow, facts.alias, row, event)
		}
	}

	if closure_at == HIR_NONE and not kept_params.is_empty() {
		var sig_diags = List[Diagnostic]()

		for i in 0..func.param_names.length() {
			if not kept_params.contains(i) { continue }
			if (
				is_fn_ty(func.param_types[i])
				and func.name.contains("__M")
				and i < func.param_modes.length()
				and func.param_modes[i] == 2
			) {
				continue
			}

			pname := func.param_names[i]
			msg := if is_fn_ty(func.param_types[i]) {
				f"the body keeps `{pname}`, so the signature must say so: write `move {pname} fn(...) Type`"
			} else {
				f"the body keeps `{pname}`, so the signature must say so: write `move {pname} Type`, or keep `.clone()` of it"
			}
			sig_diags.append(
				Diagnostic(
					"ownership",
					param_span(sources, func.span, pname),
					msg,
					code: "MS3000",
				)
			)
		}

		if not sig_diags.is_empty() {
			sig_diags.extend(diags)
			diags = sig_diags
		}
	}

	for at in flow.held_borrows {
		if reported_held.contains(
			at
		) { continue }

		diags.append(
			Diagnostic(
				"ownership",
				hir.span(at).clone(),
				"a `var` or field owns its value and cannot hold a borrow of another one; take the owner with `move`, or write `.clone()`",
				code: "MS3000",
			)
		)
	}

	return Moves(
		diags: diags,
		changed: captures_changed(flow),
		changes: capture_changes(flow),
		calls_env: captures_called(hir, flow),
	)
}
