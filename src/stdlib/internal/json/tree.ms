// ms: allow_effect ffi
// Builds the generic JSON tree value (`JsonValue`) from a parsed `JsonDoc`.

import (
	ConstPtr, Ptr from "@std/c.ms",

	msstd_jr_ctor_prim,
	msstd_jr_tree_arr_op,
	msstd_jr_tree_map_op from "@std/internal/abi/data.ms",
	ms_free from "@std/internal/c/memory.ms",
	JsonDoc, JsonNode, doc_child, doc_key from "@std/internal/json/doc.ms",
	KIND_ARRAY,
	KIND_STRING,
	jr_alloc,
	jr_desc_size,
	jr_ptr_field,
	jr_zero from "@std/internal/json/ffi.ms",
)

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
