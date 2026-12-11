// ms: allow_effect ffi
// Heap nodes the nghttp2 callbacks fill: header fields, body chunks, events and
// per-stream output queues.

import (
	Bytes from "@std/bytes.ms",
	CInt, ConstPtr, Ptr, bytes_ptr, c_size from "@std/c.ms",

	to_csize from "@std/internal/c/int.ms",
	memcpy, ms_alloc, ms_alloc_zeroed, ms_free from "@std/internal/c/memory.ms",
	H2ChunkNode,
	H2EventNode,
	H2NvNode,
	NgH2Out,
	NgH2State from "@std/internal/http/h2_ffi.ms",
)

export fn h2_free_u8(ptr Ptr[UInt8]?) Void {
	if ptr != null { ms_free(ptr) }
}

export fn h2_chunk_wrap(data Ptr[UInt8]?, len UInt) Ptr[H2ChunkNode]? {
	raw := ms_alloc_zeroed(to_csize(c_size[H2ChunkNode]()))
	np Ptr[H2ChunkNode] := raw
	np.write(H2ChunkNode(data: data, len: len, next: null))
	return np
}

export fn h2_chunk_set_next(node Ptr[H2ChunkNode], next Ptr[H2ChunkNode]?) Void {
	var c = node.read()
	c.next = next
}

export fn h2_chunk_free(node Ptr[H2ChunkNode]?) Void {
	if node == null { return }

	c := node.read()
	h2_free_u8(c.data)
	ms_free(node)
}

export fn h2_chunk_free_all(head Ptr[H2ChunkNode]?) Void {
	var cur = head

	while cur != null {
		c := cur
		if c == null { break }

		next := c.read().next
		h2_chunk_free(c)
		cur = next
	}
}

export fn copy_c_bytes(src ConstPtr[UInt8], n UInt) Ptr[UInt8]? {
	alloc_sz := if n > 0 { n } else { 1 }
	raw := ms_alloc(to_csize(alloc_sz))
	if n > 0 { void memcpy(raw, src, to_csize(n)) }

	dst Ptr[UInt8] := raw
	return dst
}

export fn copy_bytes_slice_to_c(hold b &Bytes, off, n UInt) Ptr[UInt8]? {
	alloc_sz := if n > 0 { n } else { 1 }
	raw := ms_alloc(to_csize(alloc_sz))
	if n > 0 { void memcpy(raw, bytes_ptr(b.view(off, off + n)), to_csize(n)) }

	dst Ptr[UInt8] := raw
	return dst
}

export fn h2_free_fields_list(fields Ptr[H2NvNode]?) Void {
	var cur = fields

	while cur != null {
		p := cur
		if p == null { break }

		n := p.read()
		h2_free_u8(n.name)
		h2_free_u8(n.value)
		cur = n.next
		ms_free(p)
	}
}

export fn free_staged_fields(st Ptr[NgH2State]) Void {
	var s = st.read()
	h2_free_fields_list(s.hdr_head)
	s.hdr_head = null
	s.hdr_tail = null
	s.hdr_stream = 0
	s.hdr_bytes = 0
	s.hdr_oversized = 0
}

export fn h2_free_event_list(head Ptr[H2EventNode]?) Void {
	var cur = head

	while cur != null {
		p := cur
		if p == null { break }

		ev := p.read()
		h2_free_u8(ev.data)
		h2_free_fields_list(ev.fields)
		cur = ev.next
		ms_free(p)
	}
}

export fn h2_event_free_node(node Ptr[H2EventNode], free_payload Bool) Void {
	if free_payload {
		ev := node.read()
		h2_free_u8(ev.data)
		h2_free_fields_list(ev.fields)
	}

	ms_free(node)
}

export fn push_event(st Ptr[NgH2State], ev &H2EventNode) CInt {
	raw := ms_alloc_zeroed(to_csize(c_size[H2EventNode]()))
	node Ptr[H2EventNode] := raw
	node.write(ev)

	var s = st.read()
	tail := s.ev_tail

	if tail != null {
		var t = tail.read()
		t.next = node
	} else {
		s.ev_head = node
	}

	s.ev_tail = node
	return 0
}

export fn free_out_node(node Ptr[NgH2Out]) Void {
	o := node.read()
	h2_chunk_free_all(o.chunks_head)
	ms_free(node)
}

export fn remove_out(st Ptr[NgH2State], stream_id Int32) Void {
	var s = st.read()
	var prev Ptr[NgH2Out]? = null
	var cur = s.outs

	while cur != null {
		c := cur
		if c == null { break }

		n := c.read()

		if n.stream_id == stream_id {
			p := prev

			if p != null {
				var pn = p.read()
				pn.next = n.next
			} else {
				s.outs = n.next
			}

			free_out_node(c)
			return
		}

		prev = c
		cur = n.next
	}
}

export fn find_out(st Ptr[NgH2State], stream_id Int32) Ptr[NgH2Out]? {
	var cur = st.read().outs

	while cur != null {
		c := cur
		if c == null { break }

		n := c.read()
		if n.stream_id == stream_id { return c }

		cur = n.next
	}

	return null
}
