// ms: allow_effect ffi

// Serving one HTTP/2 request: checking its header fields, running the handler on the
// stream's task, and finishing the stream.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	Ptr from "@std/c.ms",
	HttpHeaders, headers from "@std/net/http.ms",

	msrt_bytes_from_ptr from "@std/internal/c/bytes.ms",
	h2_finish_out, h2_submit_rst from "@std/internal/http/h2.ms",
	H2NvNode,
	H2_CANCEL,
	H2_INTERNAL_ERROR,
	NgH2State from "@std/internal/http/h2_ffi.ms",
	header_eq_ci_range,
	header_valid_name_range,
	header_valid_value_range from "@std/internal/http/headers.ms",
	conn_unadmit,
	ms_serve_rt_call_handler,
	msrt_serve_slot_swap from "@std/internal/http/http.ms",
	flush_h2_first,
	h2_flush_writer,
	send_h2_error from "@std/internal/http/serve_h2_io.ms",
	free_h2_stream, remove_h2_stream from "@std/internal/http/serve_h2_streams.ms",
	H2Conn,
	H2DateCache,
	H2Stream,
	I64_MAX,
	SLOT_METHOD,
	SLOT_PATH,
	SLOT_QUERY,
	ServeEx,
	admission_problem,
	error_plan,
	free_serve_ex,
	new_serve_ex,
	serve_addr_to_int,
	swap_request_hdrs from "@std/internal/http/serve_types.ms",
	http_target_parse, http_valid_authority from "@std/internal/http/wire.ms",
)

PSEUDO_HEADERS List[String] := [":method", ":path", ":scheme", ":authority"]
CONNECTION_HEADERS List[String] := [
	"connection", "keep-alive", "proxy-connection", "transfer-encoding", "upgrade"
]

// The request header fields of an HTTP/2 stream, checked as they are read. A nonzero
// `status` is the error response the request earns.
type H2Head {
	status Int
	reason, method, auth String
	target Bytes
	has_method, has_path, has_scheme, has_auth, saw_regular Bool
	cl_val Int
	fcount UInt
	spans List[UInt]
	raw BytesBuilder
}

fn var H2Head.fail(status Int, reason String) Void {
	self.status = status
	self.reason = reason
}

fn var H2Head.set_method(hold vb &Bytes) Void {
	vlen := vb.length()

	if self.has_method or vlen <= 0 or not header_valid_name_range(vb, 0, vlen) {
		self.fail(400, "invalid :method")
		return
	}

	self.has_method = true
	self.method = vb.decode_utf8() or ""
}

fn var H2Head.set_path(hold vb &Bytes) Void {
	if self.has_path or vb.length() <= 0 {
		self.fail(400, "invalid :path")
		return
	}

	self.has_path = true
	self.target = vb.clone()
}

fn var H2Head.set_scheme(hold vb &Bytes) Void {
	if self.has_scheme or vb.length() <= 0 {
		self.fail(400, "invalid :scheme")
		return
	}

	self.has_scheme = true
}

fn var H2Head.set_authority(hold vb &Bytes) Void {
	if self.has_auth or not http_valid_authority(vb, 0, vb.length()) {
		self.fail(400, "invalid :authority")
		return
	}

	self.has_auth = true
	self.auth = vb.decode_utf8() or ""
}

// Checks the pseudo-header `kind` (1 :method, 2 :path, 3 :scheme, 4 :authority) and
// remembers its value.
fn var H2Head.pseudo(kind Int, hold vb &Bytes) Void {
	if kind == 1 { return self.set_method(vb) }
	if kind == 2 { return self.set_path(vb) }
	if kind == 3 { return self.set_scheme(vb) }

	self.set_authority(vb)
}

// Checks a `content-length` field against the others and the body limit.
fn var H2Head.content_length(hold vb &Bytes, max_body Int) Void {
	cv := parse_h2_length(vb)

	if cv < 0 {
		self.fail(400, "invalid Content-Length")
	} else if self.cl_val >= 0 and self.cl_val != cv {
		self.fail(400, "conflicting Content-Length")
	} else if max_body >= 0 and cv > max_body {
		self.fail(413, "invalid or oversized request body")
	}

	if self.cl_val < 0 { self.cl_val = cv }
}

fn var H2Head.regular(hold nb, vb &Bytes, max_body Int) Void {
	self.saw_regular = true

	problem := regular_field_problem(nb, vb)

	if not problem.is_empty() {
		self.fail(400, problem.clone())
		return
	}

	if header_eq_ci_range(nb, 0, nb.length(), "content-length".view_bytes()) {
		self.content_length(vb, max_body)
		if self.status != 0 { return }
	}

	self.spans.append(self.raw.length())
	self.spans.append(nb.length())
	self.raw.append_bytes(nb)
	self.spans.append(self.raw.length())
	self.spans.append(vb.length())
	self.raw.append_bytes(vb)
	self.fcount += 1
}

fn var H2Head.field(hold nb, vb &Bytes, max_body Int) Void {
	if nb.is_empty() or nb[0] != 58 {
		self.regular(nb, vb, max_body)
		return
	}

	kind := pseudo_kind(nb)

	if self.saw_regular {
		self.fail(400, "pseudo-header after regular header")
	} else if kind == 0 {
		self.fail(400, "unknown pseudo-header")
	} else {
		self.pseudo(kind, vb)
	}
}

// Checks the field in `node` and returns the node after it.
fn var H2Head.take_node(node Ptr[H2NvNode]?, max_body Int) Ptr[H2NvNode]? {
	nvp := node
	if nvp == null { return null }

	item := nvp.read()
	np := item.name
	vp := item.value
	if np == null or vp == null { return item.next }

	nb := msrt_bytes_from_ptr(np.as_const(), item.namelen)
	vb := if item.valuelen > 0 {
		msrt_bytes_from_ptr(vp.as_const(), item.valuelen)
	} else {
		Bytes()
	}
	self.field(nb, vb, max_body)
	return item.next
}

fn new_h2_head() H2Head {
	return H2Head(
		status: 0, reason: "", method: "", auth: "", target: Bytes(), has_method: false,
		has_path: false, has_scheme: false, has_auth: false, saw_regular: false,
		cl_val: -1, fcount: 0, spans: [], raw: BytesBuilder()
	)
}

// The decimal value of a `content-length` field, or -1.
fn parse_h2_length(hold vb &Bytes) Int {
	if vb.is_empty() { return -1 }

	var cv = 0

	for ch in vb.values() {
		digit := ch.to_int() - 48
		if digit < 0 or digit > 9 or cv > (I64_MAX - digit) / 10 { return -1 }

		cv = (cv * 10) + digit
	}

	return cv
}

fn has_uppercase(hold nb &Bytes) Bool {
	for b in nb.values() {
		if b >= 65 and b <= 90 { return true }
	}
	return false
}

fn is_connection_header(hold nb &Bytes) Bool {
	for name in CONNECTION_HEADERS {
		if header_eq_ci_range(nb, 0, nb.length(), name.view_bytes()) { return true }
	}
	return false
}

// Whether a regular field is valid in HTTP/2; the reason it is not, or empty.
fn regular_field_problem(hold nb, vb &Bytes) String {
	nlen := nb.length()
	if has_uppercase(nb) or not header_valid_name_range(nb, 0, nlen) {
		return "invalid HTTP/2 header"
	}
	if not header_valid_value_range(vb, 0, vb.length()) {
		return "invalid HTTP/2 header"
	}
	if is_connection_header(nb) { return "forbidden connection header in HTTP/2" }

	is_te := header_eq_ci_range(nb, 0, nlen, "te".view_bytes())
	if is_te and not header_eq_ci_range(vb, 0, vb.length(), "trailers".view_bytes()) {
		return "invalid TE header in HTTP/2"
	}

	return ""
}

// Which pseudo-header the name is (see `H2Head.pseudo`), or 0.
fn pseudo_kind(hold nb &Bytes) Int {
	var k UInt = 0

	while k < PSEUDO_HEADERS.length() {
		if header_eq_ci_range(nb, 0, nb.length(), PSEUDO_HEADERS[k].view_bytes()) {
			return (k + 1).to_int() or 0
		}

		k += 1
	}

	return 0
}

// Checks every field of the stream's header list.
fn read_h2_fields(fields Ptr[H2NvNode]?, max_body Int) H2Head {
	var head = new_h2_head()
	var cur = fields
	if cur == null { head.fail(400, "empty headers") }
	while cur != null and head.status == 0 {
		cur = head.take_node(cur, max_body)
	}
	if head.status == 0 and not (head.has_method and head.has_path and head.has_scheme) {
		head.fail(400, "missing required pseudo-header")
	}
	return head
}

// An HTTP/2 request ready for the handler, or the error it earns.
type H2Request {
	status Int
	reason, method, path, query String
	hdrs HttpHeaders
}

fn refused_h2_request(status Int, reason String) H2Request {
	return H2Request(
		status: status, reason: reason, method: "", path: "", query: "", hdrs: headers()
	)
}

// Turns the checked fields into the request the handler sees.
fn build_h2_request(var head &H2Head) H2Request {
	if head.status != 0 { return refused_h2_request(head.status, head.reason.clone()) }

	var hdrs = headers()
	raw := head.raw.view(0, head.raw.length())

	for i in 0..head.fcount {
		at := i * 4
		name := raw.view(head.spans[at], head.spans[at] + head.spans[at + 1])
		value := raw.view(head.spans[at + 2], head.spans[at + 2] + head.spans[at + 3])
		if value.decode_utf8() == null {
			return refused_h2_request(400, "invalid UTF-8 request")
		}

		void hdrs.append_bytes(name.decode_utf8() or "", value)
	}

	if head.has_auth and not head.auth.is_empty() {
		hdrs.remove("Host")
		void hdrs.append("Host", head.auth)
	}

	tres := http_target_parse(head.target, 0, head.target.length())
	if not tres.ok { return refused_h2_request(400, tres.reason.clone()) }
	if tres.path == "*" and head.method != "OPTIONS" {
		return refused_h2_request(400, "asterisk-form target needs OPTIONS")
	}

	return H2Request(
		status: 0, reason: "", method: head.method.clone(), path: tres.path.clone(),
		query: tres.query.clone(), hdrs: hdrs
	)
}

// Runs the handler for an admitted request. Returns its failure code, 0 when it did
// not fail.
fn run_h2_handler(ex_ptr Ptr[ServeEx], sp Ptr[H2Stream], var req &H2Request) Int {
	var ex = ex_ptr.read()
	slots := ex.slots
	rt_conn := ex.rt_conn
	if slots == null or rt_conn == null { return 0 }

	ex.is_head = if req.method == "HEAD" { 1 } else { 0 }
	msrt_serve_slot_swap(slots, SLOT_METHOD, req.method)
	msrt_serve_slot_swap(slots, SLOT_PATH, req.path)
	msrt_serve_slot_swap(slots, SLOT_QUERY, req.query)
	swap_request_hdrs(slots, req.hdrs)

	failure := ms_serve_rt_call_handler(
		rt_conn, serve_addr_to_int(ex_ptr.address()), sp.read().deadline_ns, 0
	).to_int()
	conn_unadmit(rt_conn)
	return failure
}

// Completes a stream whose handler returned: answers a failure, sends an empty
// response, or ends the response body.
fn finish_h2_stream(
	ex_ptr Ptr[ServeEx], cptr Ptr[H2Conn], ng Ptr[NgH2State], sid, failure Int
) Void {
	var cache = H2DateCache(sec: -1, cached: "")
	var after = ex_ptr.read()

	if failure != 0 and after.response_started == 0 {
		plan := error_plan(after, failure == 3)
		send_h2_error(cptr, cache, sid, plan.status, plan.reason)
	} else if failure != 0 {
		h2_submit_rst(ng, sid, if failure == 3 { H2_CANCEL } else { H2_INTERNAL_ERROR })
		h2_flush_writer(cptr)
	} else if after.response_started == 0 {
		var length UInt? = 0

		if after.headers_sent == 0 {
			after.status = 204
			after.headers_sent = 1
			length = null
		}

		void flush_h2_first(ex_ptr, Bytes(), length, true)
	} else if after.response_closed == 0 {
		h2_finish_out(ng, sid)
		h2_flush_writer(cptr)
	}
}

// Answers or serves a request. Returns -1 when it was answered without running the
// handler, else the handler's failure code (0 when it did not fail).
fn start_h2_request(
	ex_ptr Ptr[ServeEx], rt_conn Ptr[Void], cptr Ptr[H2Conn], sp Ptr[H2Stream],
	var req &H2Request
) Int {
	var cache = H2DateCache(sec: -1, cached: "")
	sid := sp.read().stream_id

	if req.status != 0 {
		send_h2_error(cptr, cache, sid, req.status, req.reason)
		return -1
	}

	problem := admission_problem(rt_conn)

	if not problem.is_empty() {
		send_h2_error(cptr, cache, sid, 503, problem)
		return -1
	}

	return run_h2_handler(ex_ptr, sp, req)
}

// The task of one HTTP/2 stream: serves the request, then frees the stream.
export fn h2_stream_entry(raw Ptr[Void]) Void {
	sp Ptr[H2Stream] := raw
	cptr := sp.read().conn
	rt_conn := sp.read().rt_conn
	deadline := sp.read().deadline_ns

	if cptr == null or rt_conn == null {
		free_h2_stream(sp)
		return
	}

	c := cptr.read()
	ex_ptr := new_serve_ex(rt_conn, sp, c.max_body, c.max_header, deadline)

	if ex_ptr == null {
		remove_h2_stream(cptr, sp)
		free_h2_stream(sp)
		return
	}

	var head = read_h2_fields(sp.read().fields, c.max_body)
	var req = build_h2_request(head)
	failure := start_h2_request(ex_ptr, rt_conn, cptr, sp, req)
	ng := cptr.read().ng
	if failure >= 0 and sp.read().reset == 0 and ng != null {
		finish_h2_stream(ex_ptr, cptr, ng, sp.read().stream_id, failure)
	}
	free_serve_ex(ex_ptr)
	remove_h2_stream(cptr, sp)
	free_h2_stream(sp)
}
