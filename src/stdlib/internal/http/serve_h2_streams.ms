// ms: allow_effect ffi

// The streams of an HTTP/2 connection: lookup, removal and the wake-ups that deliver
// events to a stream's task.

import (
	Ptr from "@std/c.ms",

	* as net_abi from "@std/internal/abi/net.ms",
	ms_free from "@std/internal/c/memory.ms",
	* as srv from "@std/internal/http/serve_types.ms",
)

fn find_h2_stream(cptr Ptr[srv.H2Conn], stream_id Int) Ptr[srv.H2Stream]? {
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
export fn remove_h2_stream(cptr Ptr[srv.H2Conn], sp Ptr[srv.H2Stream]) Void {
	var c = cptr.read()
	var prev Ptr[srv.H2Stream]? = null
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
		net_abi.ms_serve_rt_conn_set(rc, srv.CONN_SET_H2_ACTIVE_STREAMS, c.stream_count)
	}
	if c.stream_count == 0 and c.settle_token != 0 {
		srv.serve_token_post(c.settle_token)
	}
}

export fn free_h2_stream(sp Ptr[srv.H2Stream]) Void {
	s := sp.read()
	srv.serve_token_free(s.token)
	ms_free(sp)
}

// Request data arrived for the stream: wakes its task, which reads it from the session.
export fn deliver_h2_data(cptr Ptr[srv.H2Conn], stream_id Int) Void {
	found := find_h2_stream(cptr, stream_id)
	if found != null { srv.serve_token_post(found.read().token) }
}

// Wakes the stream's task when the window opens; stream 0 wakes every stream.
export fn wake_h2_window(cptr Ptr[srv.H2Conn], stream_id Int) Void {
	if stream_id != 0 {
		found := find_h2_stream(cptr, stream_id)
		if found != null { srv.serve_token_post(found.read().token) }
		return
	}

	var cur = cptr.read().streams

	while cur != null {
		c := cur
		if c == null { break }

		s := c.read()
		srv.serve_token_post(s.token)
		cur = s.next
	}
}

// The peer finished sending the stream's request.
export fn end_h2_input(cptr Ptr[srv.H2Conn], stream_id Int) Void {
	found := find_h2_stream(cptr, stream_id)
	if found == null { return }

	var s = found.read()
	s.end_in = 1
	srv.serve_token_post(s.token)
}

// The peer reset the stream: wake and cancel its task.
export fn reset_h2_stream(cptr Ptr[srv.H2Conn], stream_id Int) Void {
	found := find_h2_stream(cptr, stream_id)
	if found == null { return }

	var s = found.read()
	s.reset = 1
	srv.serve_token_post(s.token)
	if s.task != 0 { net_abi.ms_task_cancel(s.task) }
}
