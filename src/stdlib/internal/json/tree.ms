// ms: allow_effect ffi

import (
	ConstPtr, Ptr from "@std/c.ms",

	msstd_jr_ctor_prim, msstd_jr_tree_arr_op,
	msstd_jr_tree_map_op from "@std/internal/abi/data.ms",
	ms_free from "@std/internal/c/memory.ms",
	JsonDoc, JsonNode, doc_child, doc_key from "@std/internal/json/doc.ms",
	KIND_ARRAY, KIND_BOOL, KIND_NULL, KIND_NUMBER, KIND_OBJECT, KIND_STRING, WHY_KIND,
	WHY_MISSING, WHY_TYPE, WHY_UNKNOWN, jr_alloc, jr_desc_size, jr_ptr_field,
	jr_zero from "@std/internal/json/ffi.ms",
)

// Records where a decode failed and renders the failure as an error message.

type DfsFrame {
	nd, next UInt
}

fn kind_word(k Int) String {
	if k == KIND_NULL { return "null" }
	if k == KIND_BOOL { return "boolean" }
	if k == KIND_NUMBER { return "number" }
	if k == KIND_STRING { return "string" }
	if k == KIND_ARRAY { return "array" }
	if k == KIND_OBJECT { return "object" }

	return "value"
}

export fn mismatch(var d &JsonDoc, id UInt, code Int, txt String) Bool {
	d.has_err = true
	d.err_node = id
	d.err_code = code
	d.err_text = txt
	return false
}

export fn expect_kind(var d &JsonDoc, id UInt, k Int) Bool {
	if d.nodes[id].kind == k { return true }
	return mismatch(d, id, WHY_KIND, kind_word(k))
}

// Fills `stk` with the path from the root to the node that failed; false when that
// node is not in the document.
fn find_err_path(d &JsonDoc, var stk &List[DfsFrame]) Bool {
	if d.root == d.err_node { return true }

	stk.append(DfsFrame(nd: d.root, next: 0))

	while not stk.is_empty() {
		top_i := stk.length() - 1
		top := stk[top_i]
		nd := d.nodes[top.nd]
		cnt := if nd.kind == KIND_ARRAY or nd.kind == KIND_OBJECT { nd.count } else { 0 }

		if top.next >= cnt {
			void stk.pop()
			continue
		}

		child := doc_child(d, top.nd, top.next)
		stk[top_i] = DfsFrame(nd: top.nd, next: top.next + 1)
		stk.append(DfsFrame(nd: child, next: 0))
		if child == d.err_node { return true }
	}

	return false
}

fn path_text(d &JsonDoc, stk &List[DfsFrame]) String {
	var path = "invalid data: at $"
	var lv UInt = 0

	while lv + 1 < stk.length() {
		fr := stk[lv]

		if d.nodes[fr.nd].kind == KIND_ARRAY {
			path += f"[{fr.next - 1}]"
		} else {
			path += f".{doc_key(d, fr.nd, fr.next - 1)}"
		}

		lv += 1
	}

	return path
}

export fn format_mismatch(d &JsonDoc) String {
	var stk List[DfsFrame] = []
	found := find_err_path(d, stk)
	if not d.has_err or not found { return "invalid data" }

	path := path_text(d, stk)
	fnd := kind_word(d.nodes[d.err_node].kind)
	if d.err_code == WHY_TYPE { return f"{path}: {fnd} does not fit {d.err_text}" }
	if d.err_code == WHY_KIND { return f"{path}: expected {d.err_text}, found {fnd}" }
	if d.err_code == WHY_MISSING { return f"{path}: missing field \"{d.err_text}\"" }
	if d.err_code == WHY_UNKNOWN { return f"{path}: unknown field" }

	return f"{path}: {fnd} is not a known variant"
}

type TreeFrame {
	node_id UInt
	is_arr Bool
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	container Ptr[Void]
	count, idx UInt
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	target Ptr[Void]
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	item_slot Ptr[Void]?
}

type TreeEnv {
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	desc, ctor ConstPtr[Void]
	elem_size UInt
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn abort_frame(fr &TreeFrame, desc ConstPtr[Void]) Void {
	if fr.is_arr {
		void msstd_jr_tree_arr_op(2, fr.container, desc, fr.idx, 0, null)
		return
	}

	void msstd_jr_tree_map_op(3, fr.container, desc, "", 0, null)

	slot := fr.item_slot
	if slot != null { ms_free(slot) }
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn abort_tree(var frames &List[TreeFrame], desc ConstPtr[Void]) Void {
	while not frames.is_empty() {
		fr := frames.pop()
		if fr != null { abort_frame(fr, desc) }
	}
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn open_tree_frame(d &JsonDoc, node_id UInt, env &TreeEnv, target Ptr[Void]) TreeFrame {
	nd := d.nodes[node_id]
	if nd.kind == KIND_ARRAY {
		return TreeFrame(
			node_id: node_id,
			is_arr: true,
			container: msstd_jr_tree_arr_op(
				0, null, null, env.elem_size, nd.count, null
			) or target,
			count: nd.count,
			idx: 0,
			target: target,
			item_slot: null,
		)
	}

	return TreeFrame(
		node_id: node_id,
		is_arr: false,
		container: msstd_jr_tree_map_op(
			0, null, env.desc, "", nd.count, null
		) or target,
		count: nd.count,
		idx: 0,
		target: target,
		item_slot: jr_alloc(env.elem_size),
	)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn put_prim(env &TreeEnv, nd &JsonNode, dst Ptr[Void]) Void {
	msstd_jr_ctor_prim(
		env.ctor, nd.kind, if nd.first != 0 { 1 } else { 0 }, nd.text, dst
	)
}

// Inserts the finished value in `val` under the key at `fr.idx` of the object frame
// `fr`.
// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn insert_member(d &JsonDoc, desc ConstPtr[Void], fr &TreeFrame, val Ptr[Void]) Bool {
	k := doc_key(d, fr.node_id, fr.idx)
	return msstd_jr_tree_map_op(1, fr.container, desc, k, 0, val) != null
}

// Handles the next child of the frame at `top_idx`: a scalar is stored at once, a
// container opens a new frame.
fn tree_child(
	d &JsonDoc, env &TreeEnv, var frames &List[TreeFrame], top_idx UInt
) Bool {
	fr := frames[top_idx]
	cid := doc_child(d, fr.node_id, fr.idx)
	cnd := d.nodes[cid]
	dst := if fr.is_arr {
		jr_ptr_field(fr.container, env.elem_size, fr.idx)
	} else {
		fr.item_slot or fr.target
	}
	if not fr.is_arr { jr_zero(dst, env.elem_size) }

	if cnd.kind > KIND_STRING {
		frames.append(open_tree_frame(d, cid, env, dst))
		return true
	}

	msstd_jr_ctor_prim(
		env.ctor, cnd.kind, if cnd.first != 0 { 1 } else { 0 }, cnd.text, dst
	)

	if not fr.is_arr {
		k := doc_key(d, fr.node_id, fr.idx)

		if msstd_jr_tree_map_op(1, fr.container, env.desc, k, 0, dst) == null {
			abort_tree(frames, env.desc)
			return false
		}
	}

	frames[top_idx].idx += 1
	return true
}

fn close_frame(env &TreeEnv, done &TreeFrame) Void {
	if done.is_arr {
		void msstd_jr_tree_arr_op(
			1, done.container, env.ctor, done.count, 0, done.target
		)
		return
	}

	void msstd_jr_tree_map_op(2, done.container, env.ctor, "", 0, done.target)

	sl := done.item_slot
	if sl != null { ms_free(sl) }
}

// Closes the finished top frame and advances its parent past it.
fn tree_finish(d &JsonDoc, env &TreeEnv, var frames &List[TreeFrame]) Bool {
	done := frames.pop()
	if done != null { close_frame(env, done) }
	if frames.is_empty() { return true }

	p_idx := frames.length() - 1
	p := frames[p_idx]

	if not p.is_arr and not insert_member(d, env.desc, p, p.item_slot or p.target) {
		abort_tree(frames, env.desc)
		return false
	}

	frames[p_idx].idx += 1
	return true
}

export fn build_tree(
	d &JsonDoc,
	root_id UInt,
	desc,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	ctor ConstPtr[Void],
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	out Ptr[Void]
) Bool {
	env := TreeEnv(desc: desc, ctor: ctor, elem_size: jr_desc_size(desc))
	root_nd := d.nodes[root_id]

	if root_nd.kind <= KIND_STRING {
		put_prim(env, root_nd, out)
		return true
	}

	var frames List[TreeFrame] = [open_tree_frame(d, root_id, env, out)]

	while not frames.is_empty() {
		top_idx := frames.length() - 1
		fr := frames[top_idx]

		if fr.idx < fr.count {
			if not tree_child(d, env, frames, top_idx) { return false }
		} else if not tree_finish(d, env, frames) {
			return false
		}
	}

	return true
}
