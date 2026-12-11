// ms: allow_effect ffi

// The streams of an HTTP/2 connection: lookup, removal and the wake-ups that deliver
// events to a stream's task.

import (
	Ptr from "@std/c.ms",

	ms_free from "@std/internal/c/memory.ms",
	h2_chunk_free_all,
	h2_chunk_set_next,
	h2_chunk_wrap,
	h2_free_fields_list from "@std/internal/http/h2_nodes.ms",
	ms_serve_rt_conn_set, ms_task_cancel from "@std/internal/http/http.ms",
	CONN_SET_H2_ACTIVE_STREAMS,
	H2Conn,
	H2Stream,
	serve_token_free,
	serve_token_post from "@std/internal/http/serve_types.ms",
)

export fn find_h2_stream(cptr Ptr[H2Conn], stream_id Int) Ptr[H2Stream]? {
	var cur = cptr.read().streams

	while cur != null {
		c := cur
		if c == null { break }

		s := c.read()
		if s.stream_id == stream_id { return c }

		cur = s.next
	}

	return null
}

// Unlinks the stream from its connection and tells the connection when it is the last.
export fn remove_h2_stream(cptr Ptr[H2Conn], sp Ptr[H2Stream]) Void {
	var c = cptr.read()
	var prev Ptr[H2Stream]? = null
	var cur = c.streams

	while cur != null {
		node := cur
		if node == null { break }

		s := node.read()

		if node.equals(sp) {
			p := prev

			if p != null {
				var ps = p.read()
				ps.next = s.next
			} else {
				c.streams = s.next
			}

			if c.stream_count > 0 { c.stream_count -= 1 }
			break
		}

		prev = node
		cur = s.next
	}

	rc := c.rt_conn
	if rc != null {
		ms_serve_rt_conn_set(rc, CONN_SET_H2_ACTIVE_STREAMS, c.stream_count)
	}
	if c.stream_count == 0 and c.settle_token != 0 {
		serve_token_post(c.settle_token)
	}
}

export fn free_h2_stream(sp Ptr[H2Stream]) Void {
	s := sp.read()
	h2_chunk_free_all(s.inbox_head)
	h2_free_fields_list(s.fields)
	serve_token_free(s.token)
	ms_free(sp)
}

// Queues a chunk of request data on the stream. Returns whether the caller still owns
// the data.
export fn deliver_h2_data(
	cptr Ptr[H2Conn], stream_id Int, data Ptr[UInt8]?, len UInt
) Bool {
	if data == null { return true }

	found := find_h2_stream(cptr, stream_id)
	if found == null { return true }

	ch := h2_chunk_wrap(data, len)
	if ch == null { return true }

	var s = found.read()
	tail := s.inbox_tail

	if tail != null {
		h2_chunk_set_next(tail, ch)
	} else {
		s.inbox_head = ch
	}

	s.inbox_tail = ch
	serve_token_post(s.token)
	return false
}

// Wakes the stream's task when the window opens; stream 0 wakes every stream.
export fn wake_h2_window(cptr Ptr[H2Conn], stream_id Int) Void {
	if stream_id != 0 {
		found := find_h2_stream(cptr, stream_id)
		if found != null { serve_token_post(found.read().token) }
		return
	}

	var cur = cptr.read().streams

	while cur != null {
		c := cur
		if c == null { break }

		s := c.read()
		serve_token_post(s.token)
		cur = s.next
	}
}

// The peer finished sending the stream's request.
export fn end_h2_input(cptr Ptr[H2Conn], stream_id Int) Void {
	found := find_h2_stream(cptr, stream_id)
	if found == null { return }

	var s = found.read()
	s.end_in = 1
	serve_token_post(s.token)
}

// The peer reset the stream: wake and cancel its task.
export fn reset_h2_stream(cptr Ptr[H2Conn], stream_id Int) Void {
	found := find_h2_stream(cptr, stream_id)
	if found == null { return }

	var s = found.read()
	s.reset = 1
	serve_token_post(s.token)
	if s.task != 0 { ms_task_cancel(s.task) }
}
