// Records where a decode failed and renders the failure as an error message.

import (
	JsonDoc, doc_child, doc_key from "@std/internal/json_doc.ms",
	KIND_ARRAY,
	KIND_BOOL,
	KIND_NULL,
	KIND_NUMBER,
	KIND_OBJECT,
	KIND_STRING,
	WHY_KIND,
	WHY_MISSING,
	WHY_TYPE,
	WHY_UNKNOWN from "@std/internal/json_ffi.ms",
)

type DfsFrame {
	nd, next UInt
}

export fn kind_word(k Int) String {
	if k == KIND_NULL { return "null" }
	if k == KIND_BOOL { return "boolean" }
	if k == KIND_NUMBER { return "number" }
	if k == KIND_STRING { return "string" }
	if k == KIND_ARRAY { return "array" }
	if k == KIND_OBJECT { return "object" }

	return "value"
}

export fn mismatch(var d &JsonDoc, id UInt, code Int, txt &String) Bool {
	d.has_err = true
	d.err_node = id
	d.err_code = code
	d.err_text = txt.clone()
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
