// ms: allow_effect ffi

// The shape-driven JSON encoder. It walks the compiled shape table with an explicit
// frame stack (so depth is bounded by memory, not the call stack) and writes through
// JsonWriter.

import (
	BytesBuilder from "@std/bytes.ms",
	CFn, CInt, ConstPtr, Ptr, c_fn, pointer_to from "@std/c.ms",
	base64_encode from "@std/data/encoding.ms",

	JsonWriter,
	w_close,
	w_fail,
	w_key,
	w_number_text,
	w_open,
	w_put,
	w_quoted,
	w_separate,
	w_undo from "@std/internal/json/emit.ms",
	MS_STATUS_INVALID_DATA,
	MS_STATUS_INVALID_INPUT,
	MS_STATUS_OK,
	STRING_MAX_LENGTH from "@std/internal/json/ffi.ms",
	SH_ALTERNATIVE,
	SH_BIGINT,
	SH_BOOL,
	SH_BYTES,
	SH_DECIMAL,
	SH_FLAG_JSON_FORM,
	SH_FLAG_JSON_TREE,
	SH_FLAG_TEXT_FORM,
	SH_FLOAT,
	SH_INT,
	SH_LIST,
	SH_MAP,
	SH_OBJECT,
	SH_OPTIONAL,
	SH_RECORD,
	SH_SET,
	SH_STRING,
	SH_UINT,
	msstd_sh_add,
	msstd_sh_object_text,
	msstd_sh_read_bytes,
	msstd_sh_read_str,
	msstd_sh_text_at,
	sh_active_case,
	sh_at,
	sh_cptr,
	sh_flag,
	sh_i64,
	sh_map_live,
	sh_map_view,
	sh_member,
	sh_opt_cptr,
	sh_read_f32,
	sh_read_f64,
	sh_read_i64,
	sh_read_u64,
	sh_read_u8,
	sh_resolve,
	sh_root,
	sh_shape,
	sh_some,
	sh_store_str,
	sh_store_u8,
	sh_str_at from "@std/internal/json/shape.ms",
)

JSON_INDENT_CEILING UInt := 10
MAX_DEPTH := 200000
WRITTEN := 0
PUSHED := 1
NO_FORM := -1
// Step results that never leave the encoder: the value is not this kind, or the walk
// continues into a child of the same step.
FALL := 2
DESCEND := 3
FRAME_LIST := 0
FRAME_SET := 1
FRAME_MAP := 2
FRAME_MEMBERS := 3

extern fn msstd_json_write_ready() CInt

// ms: allow MSL143 the shape walker reads erased memory by byte offset
extern fn msstd_json_write_register(cb CFn[fn(ConstPtr[Void]) UInt8]) Void

extern fn msstd_sh_json_hook(
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	table ConstPtr[Void],
	idx UInt,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot ConstPtr[Void],
	limit,
	width,
	base_depth UInt,
	html_safe UInt8,
	rc_out Ptr[CInt],
	status_out,
	lost_out Ptr[UInt8]
) String

// The address `off` bytes past `base`.
fn no_form(var w &JsonWriter) Int {
	w.lost = true
	return NO_FORM
}

export fn member_offset(raw UInt32) Int {
	v := raw.to_int()
	if v >= 2147483648 { return v - 4294967296 }

	return v
}

fn is_plain_alt(
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	table ConstPtr[Void],
	kind Int,
	first,
	count UInt,
	var mem_buf &List[UInt32]
) Bool {
	if kind != SH_ALTERNATIVE or count == 0 { return false }

	var i UInt = 0

	while i < count {
		sh_member(table, first + i, mem_buf)
		if mem_buf[5].to_int() != 0 { return false }

		i += 1
	}

	return true
}

fn is_keyable(
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	table ConstPtr[Void],
	key_idx UInt,
	var sh_buf,
	mem_buf &List[UInt32]
) Bool {
	sh_shape(table, key_idx, sh_buf)

	w0 := sh_buf[0].to_int()
	k_kind := w0 & 255
	k_flags := (w0 >>> 8) & 255
	k_first := sh_buf[3].to_uint64()
	k_count := sh_buf[4].to_uint64()
	if (
		k_kind == SH_STRING or k_kind == SH_INT or k_kind == SH_UINT
		or k_kind == SH_BOOL or k_kind == SH_FLOAT or k_kind == SH_DECIMAL
	) {
		return true
	}
	if (k_flags & SH_FLAG_TEXT_FORM) != 0 { return true }

	return is_plain_alt(table, k_kind, k_first, k_count, mem_buf)
}

// One open container on the explicit stack: the next element to write and how to find
// it.
type EncodeFrame {
	kind Int
	index, count, first, stride, key_off, val_off, elem_shape, val_shape UInt
	k_kind, depth Int
	k_plain, close_twice Bool
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	ptr ConstPtr[Void]
}

// The encoder state. `sh_buf` holds the shape being written from the start of a step
// until its kind handler returns; `cur_*` name the value the next step writes.
type Encoder {
	w JsonWriter
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	table ConstPtr[Void]
	frames List[EncodeFrame]
	sh_buf, mem_buf List[UInt32]
	map_buf List[UInt]
	cur_shape, cur_name UInt
	cur_depth Int
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	cur_slot ConstPtr[Void]
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn new_frame(kind Int, count UInt, depth Int, ptr ConstPtr[Void]) EncodeFrame {
	return EncodeFrame(
		kind: kind, index: 0, count: count, first: 0, stride: 0, key_off: 0, val_off: 0,
		elem_shape: 0, val_shape: 0, k_kind: 0, depth: depth, k_plain: false,
		close_twice: false, ptr: ptr
	)
}

// Opens a container; true when it has elements and a frame must follow.
fn begin_nonempty(var w &JsonWriter, opener, closer Int, empty Bool) Bool {
	w_open(w, opener)
	if w.status != MS_STATUS_OK { return false }

	if empty {
		w_close(w, closer)
		return false
	}

	return true
}

fn push_frame(var e &Encoder, f EncodeFrame) Int {
	e.frames.append(f)
	return PUSHED
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn open_list(var e &Encoder, list_shape UInt, value ConstPtr[Void]) Int {
	sh_shape(e.table, list_shape, e.sh_buf)

	elem_idx := e.sh_buf[5].to_uint64()
	sh_shape(e.table, elem_idx, e.sh_buf)

	elem_size := e.sh_buf[1].to_uint64()
	ptr := sh_opt_cptr(value, 0)
	n := sh_read_u64(sh_at(value, 8), 8)
	if not begin_nonempty(e.w, 91, 93, ptr == null or n == 0) { return WRITTEN }

	var f = new_frame(FRAME_LIST, n, e.cur_depth, ptr or value)
	f.stride = elem_size
	f.elem_shape = elem_idx
	return push_frame(e, f)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn open_set(var e &Encoder, set_shape UInt, value ConstPtr[Void]) Int {
	sh_shape(e.table, set_shape, e.sh_buf)

	elem_idx := e.sh_buf[5].to_uint64()
	slots := sh_map_view(e.table, set_shape, value, e.map_buf)
	used := e.map_buf[0]
	if not begin_nonempty(e.w, 91, 93, slots == null or used == 0) { return WRITTEN }

	var f = new_frame(FRAME_SET, used, e.cur_depth, slots or value)
	f.stride = e.map_buf[1]
	f.key_off = e.map_buf[2]
	f.elem_shape = elem_idx
	return push_frame(e, f)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn open_map(var e &Encoder, map_shape UInt, value ConstPtr[Void]) Int {
	sh_shape(e.table, map_shape, e.sh_buf)

	elem_idx := e.sh_buf[5].to_uint64()
	val_idx := e.sh_buf[6].to_uint64()
	if not is_keyable(e.table, elem_idx, e.sh_buf, e.mem_buf) { return no_form(e.w) }

	sh_shape(e.table, elem_idx, e.sh_buf)

	k_kind := e.sh_buf[0].to_int() & 255
	k_plain := is_plain_alt(
		e.table, k_kind, e.sh_buf[3].to_uint64(), e.sh_buf[4].to_uint64(), e.mem_buf
	)
	slots := sh_map_view(e.table, map_shape, value, e.map_buf)
	used := e.map_buf[0]
	if not begin_nonempty(e.w, 123, 125, slots == null or used == 0) { return WRITTEN }

	var f = new_frame(FRAME_MAP, used, e.cur_depth, slots or value)
	f.stride = e.map_buf[1]
	f.key_off = e.map_buf[2]
	f.val_off = e.map_buf[3]
	f.elem_shape = elem_idx
	f.val_shape = val_idx
	f.k_kind = k_kind
	f.k_plain = k_plain
	return push_frame(e, f)
}

// Lists, sets and maps; FALL for any other kind.
// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn open_container(var e &Encoder, kind Int, value ConstPtr[Void]) Int {
	if kind == SH_LIST { return open_list(e, e.cur_shape, value) }
	if kind == SH_SET { return open_set(e, e.cur_shape, value) }
	if kind == SH_MAP { return open_map(e, e.cur_shape, value) }

	return FALL
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn uint_text(value ConstPtr[Void], size UInt) String {
	v := sh_read_u64(value, size)
	if size == 8 { return v.to_string() }

	return (v.to_int() or 0).to_string()
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn float_text(value ConstPtr[Void], size UInt) String {
	if size == 4 {
		fv := sh_read_f32(value)
		return if not fv.is_finite() { "null" } else { fv.to_string() }
	}

	dv := sh_read_f64(value)
	return if not dv.is_finite() { "null" } else { dv.to_string() }
}

// Scalars; FALL for any other kind.
// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn write_scalar(var w &JsonWriter, kind Int, size UInt, value ConstPtr[Void]) Int {
	if kind == SH_BOOL {
		w_put(w, if sh_read_u8(value) != 0 { "true" } else { "false" })
	} else if kind == SH_UINT {
		w_put(w, uint_text(value, size))
	} else if kind == SH_INT {
		w_put(w, sh_read_i64(value, size).to_string())
	} else if kind == SH_FLOAT {
		w_put(w, float_text(value, size))
	} else if kind == SH_STRING {
		w_quoted(w, msstd_sh_read_str(value), false)
	} else if kind == SH_BYTES {
		w_quoted(w, base64_encode(msstd_sh_read_bytes(value)), false)
	} else {
		return FALL
	}

	return WRITTEN
}

fn step_json_hook(var e &Encoder) Int {
	var rc CInt = 0
	var st UInt8 = 0
	var lost UInt8 = 0
	frag := msstd_sh_json_hook(
		e.table, e.cur_shape, e.cur_slot, e.w.limit - e.w.out.length(), e.w.width,
		e.w.base_depth + e.w.levels.length(), if e.w.html_safe { 1 } else { 0 },
		pointer_to(rc), pointer_to(st), pointer_to(lost)
	)
	if rc < 0 { return FALL }

	if lost != 0 { e.w.lost = true }
	if st != 0 { w_fail(e.w, st.to_int()) }
	if rc != 0 { return no_form(e.w) }

	if st == 0 { w_put(e.w, frag) }
	return WRITTEN
}

// One case of a tree-shaped alternative (JSON null, bool, number, string, array,
// object, or another nested value).
fn step_tree_payload(
	var e &Encoder,
	case_num,
	payload_shape UInt,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	payload ConstPtr[Void]
) Int {
	if case_num == 1 {
		w_put(e.w, if sh_read_u8(payload) != 0 { "true" } else { "false" })
		return WRITTEN
	}

	if case_num == 2 {
		w_number_text(e.w, msstd_sh_read_str(payload))
		return WRITTEN
	}

	if case_num == 3 {
		w_quoted(e.w, msstd_sh_read_str(payload), false)
		return WRITTEN
	}

	if case_num == 4 { return open_list(e, payload_shape, payload) }
	if case_num == 5 { return open_map(e, payload_shape, payload) }

	e.cur_shape = payload_shape
	e.cur_slot = payload
	e.cur_depth += 1
	return DESCEND
}

fn step_tree(var e &Encoder, first_case UInt) Int {
	base := sh_resolve(e.table, e.cur_shape, e.cur_slot)
	which_idx := sh_active_case(e.table, e.cur_shape, base)
	case_num := which_idx - first_case

	if case_num == 0 {
		w_put(e.w, "null")
		return WRITTEN
	}

	sh_member(e.table, which_idx, e.mem_buf)
	sh_member(e.table, e.mem_buf[4].to_uint64(), e.mem_buf)

	payload_shape := e.mem_buf[1].to_uint64()
	payload := msstd_sh_add(base, member_offset(e.mem_buf[2]))
	return step_tree_payload(e, case_num, payload_shape, payload)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn step_optional(var e &Encoder, value ConstPtr[Void]) Int {
	elem := e.sh_buf[5].to_uint64()
	some := sh_some(e.table, e.cur_shape, value)

	if some == null {
		w_put(e.w, "null")
		return WRITTEN
	}

	e.cur_shape = elem
	e.cur_slot = some
	e.cur_depth += 1
	return DESCEND
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn open_record(var e &Encoder, value ConstPtr[Void]) Int {
	first := e.sh_buf[3].to_uint64()
	count := e.sh_buf[4].to_uint64()
	if not begin_nonempty(e.w, 123, 125, count == 0) { return WRITTEN }

	var f = new_frame(FRAME_MEMBERS, count, e.cur_depth, value)
	f.first = first
	return push_frame(e, f)
}

// An alternative is its case name, or `{"case": {members}}` when the case carries
// fields.
// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn open_alternative(var e &Encoder, value ConstPtr[Void]) Int {
	case_idx := sh_active_case(e.table, e.cur_shape, value)
	sh_member(e.table, case_idx, e.mem_buf)

	cname := sh_str_at(e.table, e.mem_buf[0].to_uint64())
	c_first := e.mem_buf[4].to_uint64()
	c_count := e.mem_buf[5].to_uint64()

	if c_count == 0 {
		w_quoted(e.w, cname, false)
		return WRITTEN
	}

	w_open(e.w, 123)
	if e.w.status != MS_STATUS_OK { return WRITTEN }

	w_key(e.w, cname)
	w_open(e.w, 123)
	if e.w.status != MS_STATUS_OK { return WRITTEN }

	var f = new_frame(FRAME_MEMBERS, c_count, e.cur_depth, value)
	f.first = c_first
	f.close_twice = true
	return push_frame(e, f)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn write_object(var e &Encoder, value ConstPtr[Void]) Int {
	var found CInt = 0
	txt := msstd_sh_object_text(e.table, e.cur_shape, value, pointer_to(found))
	if found == 0 { return no_form(e.w) }

	w_quoted(e.w, txt, false)
	return WRITTEN
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn step_composite(var e &Encoder, kind Int, value ConstPtr[Void]) Int {
	if kind == SH_OPTIONAL { return step_optional(e, value) }
	if kind == SH_RECORD { return open_record(e, value) }
	if kind == SH_ALTERNATIVE { return open_alternative(e, value) }

	if kind == SH_BIGINT or kind == SH_DECIMAL {
		w_number_text(e.w, msstd_sh_text_at(e.table, e.cur_shape, value))
		return WRITTEN
	}

	if kind == SH_OBJECT { return write_object(e, value) }

	return no_form(e.w)
}

fn step_kind(var e &Encoder, kind Int, size UInt) Int {
	value := sh_resolve(e.table, e.cur_shape, e.cur_slot)
	scalar := write_scalar(e.w, kind, size, value)
	if scalar != FALL { return scalar }

	container := open_container(e, kind, value)
	if container != FALL { return container }

	return step_composite(e, kind, value)
}

// Writes the value at `cur_*` until it is complete (WRITTEN), needs a frame (PUSHED),
// has no JSON form (NO_FORM), or continues into a child (DESCEND).
fn encode_step(var e &Encoder) Int {
	if e.w.status != MS_STATUS_OK { return WRITTEN }
	if e.cur_depth >= MAX_DEPTH { return no_form(e.w) }

	sh_shape(e.table, e.cur_shape, e.sh_buf)

	w0 := e.sh_buf[0].to_int()
	kind := w0 & 255
	flags := (w0 >>> 8) & 255

	if (flags & SH_FLAG_JSON_FORM) != 0 {
		hooked := step_json_hook(e)
		if hooked != FALL { return hooked }
	}

	if (flags & SH_FLAG_JSON_TREE) != 0 and kind == SH_ALTERNATIVE {
		return step_tree(e, e.sh_buf[3].to_uint64())
	}

	return step_kind(e, kind, e.sh_buf[1].to_uint64())
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn encode_value(var e &Encoder, shape UInt, slot ConstPtr[Void], depth Int) Int {
	e.cur_shape = shape
	e.cur_slot = slot
	e.cur_depth = depth

	while true {
		step := encode_step(e)
		if step != DESCEND { return step }
	}
}

fn push_next(var e &Encoder, f &EncodeFrame, next UInt) Void {
	var g = f
	g.index = next
	e.frames.append(g)
}

// An array element: a value without a JSON form becomes `null`.
// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn emit_element(var e &Encoder, shape UInt, slot ConstPtr[Void], depth Int) Void {
	w_separate(e.w)

	if encode_value(e, shape, slot, depth) == NO_FORM {
		w_undo(e.w)
		w_separate(e.w)
		w_put(e.w, "null")
	}
}

// An object member: a value without a JSON form drops the whole member.
fn emit_member(
	var e &Encoder,
	key &String,
	shape UInt,
	// ms: allow MSL143 the shape walker reads erased memory by byte offset
	slot ConstPtr[Void],
	depth Int
) Void {
	w_key(e.w, key)
	if encode_value(e, shape, slot, depth) == NO_FORM { w_undo(e.w) }
}

// The index of the first live slot of a set or map frame at or after its position.
fn next_live(f &EncodeFrame) UInt {
	var idx = f.index

	while idx < f.count {
		if sh_map_live(sh_at(f.ptr, idx * f.stride)) { return idx }

		idx += 1
	}

	return idx
}

fn step_list(var e &Encoder, f &EncodeFrame) Void {
	if f.index >= f.count {
		w_close(e.w, 93)
		return
	}

	item := sh_at(f.ptr, f.index * f.stride)
	push_next(e, f, f.index + 1)
	emit_element(e, f.elem_shape, item, f.depth + 1)
}

fn step_set(var e &Encoder, f &EncodeFrame) Void {
	idx := next_live(f)

	if idx >= f.count {
		w_close(e.w, 93)
		return
	}

	elem := sh_at(sh_at(f.ptr, idx * f.stride), f.key_off)
	push_next(e, f, idx + 1)
	emit_element(e, f.elem_shape, elem, f.depth + 1)
}

// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn map_key_text(var e &Encoder, f &EncodeFrame, key_ptr ConstPtr[Void]) String {
	if f.k_kind == SH_STRING { return msstd_sh_read_str(key_ptr) }

	if f.k_plain {
		k_val := sh_resolve(e.table, f.elem_shape, key_ptr)
		case_idx := sh_active_case(e.table, f.elem_shape, k_val)
		sh_member(e.table, case_idx, e.mem_buf)
		return sh_str_at(e.table, e.mem_buf[0].to_uint64())
	}

	return msstd_sh_text_at(e.table, f.elem_shape, key_ptr)
}

fn step_map(var e &Encoder, f &EncodeFrame) Void {
	idx := next_live(f)

	if idx >= f.count {
		w_close(e.w, 125)
		return
	}

	entry := sh_at(f.ptr, idx * f.stride)
	key := map_key_text(e, f, sh_at(entry, f.key_off))
	val_slot := sh_at(entry, f.val_off)
	push_next(e, f, idx + 1)
	emit_member(e, key, f.val_shape, val_slot, f.depth + 1)
}

// Loads member `idx` of the frame into `cur_*`; false when it is an absent optional,
// which an object leaves out.
fn load_member(var e &Encoder, f &EncodeFrame, idx UInt) Bool {
	sh_member(e.table, f.first + idx, e.mem_buf)
	e.cur_name = e.mem_buf[0].to_uint64()
	e.cur_shape = e.mem_buf[1].to_uint64()
	e.cur_slot = msstd_sh_add(f.ptr, member_offset(e.mem_buf[2]))
	sh_shape(e.table, e.cur_shape, e.sh_buf)

	w0 := e.sh_buf[0].to_int()
	if (w0 & 255) != SH_OPTIONAL or ((w0 >>> 8) & SH_FLAG_JSON_FORM) != 0 {
		return true
	}

	some := sh_some(e.table, e.cur_shape, sh_resolve(e.table, e.cur_shape, e.cur_slot))
	if some == null { return false }

	e.cur_slot = some
	e.cur_shape = e.sh_buf[5].to_uint64()
	return true
}

fn step_members(var e &Encoder, f &EncodeFrame) Void {
	var idx = f.index
	while idx < f.count and not load_member(e, f, idx) {
		idx += 1
	}

	if idx >= f.count {
		w_close(e.w, 125)
		if f.close_twice { w_close(e.w, 125) }
		return
	}

	push_next(e, f, idx + 1)
	emit_member(e, sh_str_at(e.table, e.cur_name), e.cur_shape, e.cur_slot, f.depth + 1)
}

fn step_frame(var e &Encoder, f &EncodeFrame) Void {
	if f.kind == FRAME_LIST {
		step_list(e, f)
	} else if f.kind == FRAME_SET {
		step_set(e, f)
	} else if f.kind == FRAME_MAP {
		step_map(e, f)
	} else {
		step_members(e, f)
	}
}

fn run_frames(var e &Encoder) Void {
	while e.w.status == MS_STATUS_OK {
		top := e.frames.pop()
		if top == null { break }

		step_frame(e, top)
	}
}

// The byte limit, or null when the requested limit is negative.
fn size_limit(has_max Bool, max_bytes Int) UInt? {
	if not has_max { return STRING_MAX_LENGTH }

	mb := max_bytes.to_uint64()
	if mb == null { return null }

	return if mb >= STRING_MAX_LENGTH { STRING_MAX_LENGTH } else { mb }
}

// The indent width capped at the ceiling, or null when the requested indent is
// negative.
fn indent_width(has_indent Bool, indent Int) UInt? {
	if not has_indent { return 0 }

	ind := indent.to_uint64()
	if ind == null { return null }

	return if ind > JSON_INDENT_CEILING { JSON_INDENT_CEILING } else { ind }
}

fn new_writer(limit, width UInt?, base_depth Int, html_safe Bool) JsonWriter {
	bad := limit == null or width == null
	return JsonWriter(
		out: BytesBuilder(), levels: [], limit: limit or STRING_MAX_LENGTH,
		width: width or 0, base_depth: base_depth.to_uint64() or 0,
		status: if bad { MS_STATUS_INVALID_INPUT } else { MS_STATUS_OK },
		html_safe: html_safe, lost: false
	)
}

fn result_status(w &JsonWriter, written Int, strict Bool) Int {
	if written == NO_FORM or (strict and w.lost) { return MS_STATUS_INVALID_DATA }
	if w.status != MS_STATUS_OK { return w.status }
	if not w.levels.is_empty() { return MS_STATUS_INVALID_DATA }

	return MS_STATUS_OK
}

// The C entry point: the single argument is the `JsonWriteReq` of shape.c, whose
// 8-byte fields sit at the offsets below.
// ms: allow MSL143 the shape walker reads erased memory by byte offset
fn cb_json_write(req ConstPtr[Void]) UInt8 {
	table := sh_cptr(req, 0)
	value := sh_cptr(req, 8)
	limit := size_limit(sh_flag(req, 16), sh_i64(req, 24))
	width := indent_width(sh_flag(req, 32), sh_i64(req, 40))
	var e = Encoder(
		w: new_writer(limit, width, sh_i64(req, 48), sh_flag(req, 64)), table: table,
		frames: [], sh_buf: [0, 0, 0, 0, 0, 0, 0, 0], mem_buf: [0, 0, 0, 0, 0, 0, 0, 0],
		map_buf: [0, 0, 0, 0], cur_shape: 0, cur_depth: 0, cur_name: 0, cur_slot: value
	)
	written := if encode_value(e, sh_root(table), value, 0) == NO_FORM {
		NO_FORM
	} else {
		WRITTEN
	}
	run_frames(e)
	sh_store_u8(req, 72, if e.w.lost { 1 } else { 0 })
	sh_store_u8(req, 80, if written == WRITTEN { 1 } else { 0 })

	status := result_status(e.w, written, sh_flag(req, 56))
	sh_store_str(
		req, 88,
		if status == MS_STATUS_OK { e.w.out.drain().decode_utf8() or "" } else { "" }
	)
	return status.to_uint8() or 0
}

export fn json_write_register() Void {
	if msstd_json_write_ready() != 0 { return }

	msstd_json_write_register(c_fn(cb_json_write))
}
