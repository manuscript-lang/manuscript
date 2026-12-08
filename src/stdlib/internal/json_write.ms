// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CFn, CInt, ConstPtr, Ptr, c_fn, list_ptr, pointer_to from "@std/c.ms",
	base64_encode from "@std/data/encoding.ms",
)

MS_STATUS_OK := 0
MS_STATUS_INVALID_INPUT := 1
MS_STATUS_LIMIT_EXCEEDED := 3
MS_STATUS_INVALID_DATA := 4
JSON_DEPTH_CEILING := 100000
JSON_INDENT_CEILING := 10
MAX_DEPTH := 200000
STRING_MAX_LENGTH := 2147483647
WRITTEN := 0
NO_FORM := -1
PUSHED := 1
FRAME_LIST := 0
FRAME_SET := 1
FRAME_MAP := 2
FRAME_MEMBERS := 3
SH_VOID := 0
SH_BOOL := 1
SH_INT := 2
SH_UINT := 3
SH_FLOAT := 4
SH_STRING := 5
SH_BYTES := 6
SH_LIST := 7
SH_MAP := 8
SH_SET := 9
SH_OPTIONAL := 10
SH_RECORD := 11
SH_ALTERNATIVE := 12
SH_BIGINT := 13
SH_DECIMAL := 14
SH_OBJECT := 17
SH_FLAG_TEXT_FORM := 4
SH_FLAG_JSON_FORM := 8
SH_FLAG_JSON_TREE := 16
HEX_DIGITS := "0123456789abcdef"
SPACES := "                                                                "

extern fn msstd_json_write_ready() CInt

extern fn msstd_json_write_register(
	cb CFn[
		fn(
			ConstPtr[Void],
			ConstPtr[Void],
			UInt8,
			Int64,
			UInt8,
			Int64,
			Int64,
			UInt8,
			UInt8,
			Ptr[UInt8],
			Ptr[UInt8],
			Ptr[Void],
		) UInt8
	]
) Void

extern fn msstd_sh_root(table ConstPtr[Void]) Int

extern fn msstd_sh_shape(table ConstPtr[Void], idx Int, out8 Ptr[UInt32]) Void

extern fn msstd_sh_member(table ConstPtr[Void], idx Int, out8 Ptr[UInt32]) Void

extern fn msstd_sh_str_at(table ConstPtr[Void], name_off Int) String

extern fn msstd_sh_resolve(
	table ConstPtr[Void],
	idx Int,
	slot ConstPtr[Void],
) ConstPtr[Void]

extern fn msstd_sh_some(
	table ConstPtr[Void],
	idx Int,
	value ConstPtr[Void],
) ConstPtr[Void]?

extern fn msstd_sh_active_case(table ConstPtr[Void], idx Int, base ConstPtr[Void]) Int

extern fn msstd_sh_ptr_add(base ConstPtr[Void], off Int) ConstPtr[Void]

extern fn msstd_sh_read_i64(table ConstPtr[Void], idx Int, value ConstPtr[Void]) Int

extern fn msstd_sh_read_u64(table ConstPtr[Void], idx Int, value ConstPtr[Void]) UInt64

extern fn msstd_sh_read_f32(value ConstPtr[Void]) Float32

extern fn msstd_sh_read_f64(value ConstPtr[Void]) Float

extern fn msstd_sh_read_u8(value ConstPtr[Void]) UInt8

extern fn msstd_sh_read_str(value ConstPtr[Void]) String

extern fn msstd_sh_read_bytes(value ConstPtr[Void]) Bytes

extern fn msstd_sh_list_view(value ConstPtr[Void], len_out Ptr[Int]) ConstPtr[Void]?

extern fn msstd_sh_map_view(
	table ConstPtr[Void],
	idx Int,
	value ConstPtr[Void],
	out4 Ptr[Int],
) ConstPtr[Void]?

extern fn msstd_sh_map_live(entry ConstPtr[Void]) CInt

extern fn msstd_sh_text_at(table ConstPtr[Void], idx Int, value ConstPtr[Void]) String

extern fn msstd_sh_object_text(
	table ConstPtr[Void],
	idx Int,
	value ConstPtr[Void],
	found Ptr[CInt],
) String

extern fn msstd_sh_json_hook(
	table ConstPtr[Void],
	idx Int,
	slot ConstPtr[Void],
	limit,
	width,
	base_depth Int,
	html_safe UInt8,
	rc_out Ptr[CInt],
	status_out,
	lost_out Ptr[UInt8],
) String

extern fn msstd_sh_set_u8(dst Ptr[UInt8], v UInt8) Void

extern fn msstd_sh_set_str(dst Ptr[Void], s String) Void

type JsonLevel {
	count, undo_length, undo_count Int
}

type JsonWriter {
	out BytesBuilder
	levels List[JsonLevel]
	limit, width, base_depth, status Int
	html_safe, lost Bool
}

fn w_fail(var w JsonWriter, code Int) Void {
	if w.status == MS_STATUS_OK { w.status = code }
}

fn w_put_bytes(var w JsonWriter, data Bytes) Void {
	if w.status != MS_STATUS_OK { return }

	n := data.length()

	if n > w.limit - w.out.length() {
		w_fail(w, MS_STATUS_LIMIT_EXCEEDED)
		return
	}

	if n > 0 { w.out.append_bytes(data) }
}

fn w_put(var w JsonWriter, text String) Void {
	w_put_bytes(w, text.view_bytes())
}

fn w_byte(var w JsonWriter, b Int) Void {
	if w.status != MS_STATUS_OK { return }

	if 1 > w.limit - w.out.length() {
		w_fail(w, MS_STATUS_LIMIT_EXCEEDED)
		return
	}

	w.out.append(b.to_uint8() or 0)
}

fn w_newline(var w JsonWriter, level Int) Void {
	if w.width == 0 or w.status != MS_STATUS_OK { return }

	w_byte(w, 10)
	if w.status != MS_STATUS_OK { return }

	var spaces = w.width * level

	if spaces > w.limit - w.out.length() {
		w_fail(w, MS_STATUS_LIMIT_EXCEEDED)
		return
	}

	sp := SPACES.view_bytes()

	while spaces > 0 and w.status == MS_STATUS_OK {
		chunk := if spaces > 64 { 64 } else { spaces }
		w.out.append_bytes(sp.view(0, chunk))
		spaces -= chunk
	}
}

fn w_open(var w JsonWriter, opener Int) Void {
	if w.status != MS_STATUS_OK { return }

	if w.base_depth + w.levels.length() >= JSON_DEPTH_CEILING {
		w_fail(w, MS_STATUS_INVALID_DATA)
		return
	}

	w_byte(w, opener)
	w.levels.append(JsonLevel(count: 0, undo_length: 0, undo_count: 0))
}

fn w_close(var w JsonWriter, closer Int) Void {
	if w.status != MS_STATUS_OK { return }

	top := w.levels.pop()

	if top == null {
		w_fail(w, MS_STATUS_INVALID_DATA)
		return
	}

	if top.count > 0 { w_newline(w, w.base_depth + w.levels.length()) }
	w_byte(w, closer)
}

fn w_separate(var w JsonWriter) Void {
	n := w.levels.length()
	if w.status != MS_STATUS_OK or n == 0 { return }

	top := w.levels[n - 1]
	prev := top.count
	w.levels[n - 1] = JsonLevel(
		count: prev + 1,
		undo_length: w.out.length(),
		undo_count: prev,
	)
	if prev > 0 { w_byte(w, 44) }
	w_newline(w, w.base_depth + n)
}

fn w_undo(var w JsonWriter) Void {
	n := w.levels.length()
	if w.status != MS_STATUS_OK or n == 0 { return }

	top := w.levels[n - 1]

	if top.undo_length < w.out.length() {
		kept := w.out.view(0, top.undo_length).clone()
		w.out.clear()
		w.out.append_bytes(kept)
	}

	w.levels[n - 1] = JsonLevel(
		count: top.undo_count,
		undo_length: top.undo_length,
		undo_count: top.undo_count,
	)
}

fn is_special_byte(raw Bytes, n, i Int, html_safe Bool) Bool {
	c := raw.get(i).to_int()
	if c < 32 or c == 34 or c == 92 { return true }
	if not html_safe { return false }
	if c == 60 or c == 62 or c == 38 { return true }

	if c == 0xE2 and i + 2 < n and raw.get(i + 1).to_int() == 0x80 {
		b2 := raw.get(i + 2).to_int()
		return b2 == 0xA8 or b2 == 0xA9
	}

	return false
}

fn find_special(raw Bytes, n, start Int, html_safe Bool) Int {
	var i = start

	while i < n {
		if is_special_byte(raw, n, i, html_safe) { return i }

		i += 1
	}

	return n
}

fn w_quoted(var w JsonWriter, text String, with_colon Bool) Void {
	raw := text.view_bytes()
	n := raw.length()
	first := find_special(raw, n, 0, w.html_safe)

	if first == n {
		if w.status != MS_STATUS_OK { return }

		total := n + if with_colon { 3 } else { 2 }

		if total > w.limit - w.out.length() {
			w_fail(w, MS_STATUS_LIMIT_EXCEEDED)
			return
		}

		w.out.append(34)
		if n > 0 { w.out.append_bytes(raw) }
		w.out.append(34)
		if with_colon { w.out.append(58) }
		return
	}

	hex := HEX_DIGITS.view_bytes()
	w_byte(w, 34)

	var run = 0
	var at = first

	while at < n and w.status == MS_STATUS_OK {
		if at > run { w_put_bytes(w, raw.view(run, at)) }

		c := raw.get(at).to_int()
		run = at + 1

		if c == 34 {
			w_put(w, "\\\"")
		} else if c == 92 {
			w_put(w, "\\\\")
		} else if c == 8 {
			w_put(w, "\\b")
		} else if c == 12 {
			w_put(w, "\\f")
		} else if c == 10 {
			w_put(w, "\\n")
		} else if c == 13 {
			w_put(w, "\\r")
		} else if c == 9 {
			w_put(w, "\\t")
		} else if c == 0xE2 {
			b2 := raw.get(at + 2).to_int()
			w_put(w, "\\u202")
			w_byte(w, hex.get(b2 & 15).to_int())
			run = at + 3
		} else {
			w_put(w, "\\u00")
			w_byte(w, hex.get((c >>> 4) & 15).to_int())
			w_byte(w, hex.get(c & 15).to_int())
		}

		at = find_special(raw, n, run, w.html_safe)
	}

	if run < n { w_put_bytes(w, raw.view(run, n)) }
	w_byte(w, 34)
	if with_colon { w_byte(w, 58) }
}

fn w_key(var w JsonWriter, key String) Void {
	if w.status != MS_STATUS_OK { return }

	w_separate(w)
	w_quoted(w, key, true)
	if w.width > 0 { w_byte(w, 32) }
}

fn valid_json_number(text String) Bool {
	raw := text.view_bytes()
	n := raw.length()
	var i = 0
	if i < n and raw.get(
		i
	).to_int() == 45 { i += 1 }
	if i >= n { return false }

	if raw.get(i).to_int() == 48 {
		i += 1
	} else {
		var d = 0

		while i < n and raw.get(i).to_int() >= 48 and raw.get(i).to_int() <= 57 {
			i += 1
			d += 1
		}

		if d == 0 { return false }
	}

	if i < n and raw.get(i).to_int() == 46 {
		i += 1

		var d = 0

		while i < n and raw.get(i).to_int() >= 48 and raw.get(i).to_int() <= 57 {
			i += 1
			d += 1
		}

		if d == 0 { return false }
	}

	if i < n and (raw.get(i).to_int() == 101 or raw.get(i).to_int() == 69) {
		i += 1
		if i < n and (raw.get(i).to_int() == 43 or raw.get(i).to_int() == 45) {
			i += 1
		}

		var d = 0

		while i < n and raw.get(i).to_int() >= 48 and raw.get(i).to_int() <= 57 {
			i += 1
			d += 1
		}

		if d == 0 { return false }
	}

	return i == n
}

fn w_number_text(var w JsonWriter, s String) Void {
	if not valid_json_number(s) {
		w_fail(w, MS_STATUS_INVALID_DATA)
		return
	}

	w_put(w, s)
}

fn no_form(var w JsonWriter) Int {
	w.lost = true
	return NO_FORM
}

fn member_offset(raw UInt32) Int {
	v := raw.to_int()
	if v >= 2147483648 { return v - 4294967296 }

	return v
}

fn is_plain_alt(
	table ConstPtr[Void],
	kind,
	first,
	count Int,
	var mem_buf List[UInt32],
) Bool {
	if kind != SH_ALTERNATIVE or count == 0 { return false }

	var i = 0

	while i < count {
		msstd_sh_member(table, first + i, list_ptr(mem_buf))
		if mem_buf[5].to_int() != 0 { return false }

		i += 1
	}

	return true
}

fn is_keyable(
	table ConstPtr[Void],
	key_idx Int,
	var sh_buf,
	mem_buf List[UInt32],
) Bool {
	msstd_sh_shape(table, key_idx, list_ptr(sh_buf))

	w0 := sh_buf[0].to_int()
	k_kind := w0 & 255
	k_flags := (w0 >>> 8) & 255
	k_first := sh_buf[3].to_int()
	k_count := sh_buf[4].to_int()
	if (
		k_kind == SH_STRING
		or k_kind == SH_INT
		or k_kind == SH_UINT
		or k_kind == SH_BOOL
		or k_kind == SH_FLOAT
		or k_kind == SH_DECIMAL
	) { return true }
	if (k_flags & SH_FLAG_TEXT_FORM) != 0 { return true }

	return is_plain_alt(table, k_kind, k_first, k_count, mem_buf)
}

type EncodeFrame {
	kind, index, count, first, stride, key_off, val_off, elem_shape, val_shape, k_kind, depth Int
	k_plain, close_twice Bool
	ptr ConstPtr[Void]
}

fn frame_with_index(f EncodeFrame, next Int) EncodeFrame {
	return EncodeFrame(
		kind: f.kind,
		index: next,
		count: f.count,
		first: f.first,
		stride: f.stride,
		key_off: f.key_off,
		val_off: f.val_off,
		elem_shape: f.elem_shape,
		val_shape: f.val_shape,
		k_kind: f.k_kind,
		depth: f.depth,
		k_plain: f.k_plain,
		close_twice: f.close_twice,
		ptr: f.ptr,
	)
}

fn open_list(
	var w JsonWriter,
	table ConstPtr[Void],
	var frames List[EncodeFrame],
	list_shape Int,
	value ConstPtr[Void],
	depth Int,
	var sh_buf List[UInt32],
) Int {
	msstd_sh_shape(table, list_shape, list_ptr(sh_buf))

	elem_idx := sh_buf[5].to_int()
	msstd_sh_shape(table, elem_idx, list_ptr(sh_buf))

	elem_size := sh_buf[1].to_int()
	var n = 0
	ptr := msstd_sh_list_view(value, pointer_to(n))
	w_open(w, 91)
	if w.status != MS_STATUS_OK { return WRITTEN }

	if ptr == null or n <= 0 {
		w_close(w, 93)
		return WRITTEN
	}

	frames.append(
		EncodeFrame(
			kind: FRAME_LIST,
			index: 0,
			count: n,
			first: 0,
			stride: elem_size,
			key_off: 0,
			val_off: 0,
			elem_shape: elem_idx,
			val_shape: 0,
			k_kind: 0,
			depth: depth,
			k_plain: false,
			close_twice: false,
			ptr: ptr,
		)
	)
	return PUSHED
}

fn open_set(
	var w JsonWriter,
	table ConstPtr[Void],
	var frames List[EncodeFrame],
	set_shape,
	elem_idx Int,
	value ConstPtr[Void],
	depth Int,
	var map_buf List[Int],
) Int {
	slots := msstd_sh_map_view(table, set_shape, value, list_ptr(map_buf))
	used := map_buf[0]
	stride := map_buf[1]
	key_off := map_buf[2]
	w_open(w, 91)
	if w.status != MS_STATUS_OK { return WRITTEN }

	if slots == null or used <= 0 {
		w_close(w, 93)
		return WRITTEN
	}

	frames.append(
		EncodeFrame(
			kind: FRAME_SET,
			index: 0,
			count: used,
			first: 0,
			stride: stride,
			key_off: key_off,
			val_off: 0,
			elem_shape: elem_idx,
			val_shape: 0,
			k_kind: 0,
			depth: depth,
			k_plain: false,
			close_twice: false,
			ptr: slots,
		)
	)
	return PUSHED
}

fn open_map(
	var w JsonWriter,
	table ConstPtr[Void],
	var frames List[EncodeFrame],
	map_shape Int,
	value ConstPtr[Void],
	depth Int,
	var sh_buf,
	mem_buf List[UInt32],
	var map_buf List[Int],
) Int {
	msstd_sh_shape(table, map_shape, list_ptr(sh_buf))

	elem_idx := sh_buf[5].to_int()
	val_idx := sh_buf[6].to_int()
	if not is_keyable(table, elem_idx, sh_buf, mem_buf) { return no_form(w) }

	msstd_sh_shape(table, elem_idx, list_ptr(sh_buf))

	w0 := sh_buf[0].to_int()
	k_kind := w0 & 255
	k_first := sh_buf[3].to_int()
	k_count := sh_buf[4].to_int()
	k_plain := is_plain_alt(table, k_kind, k_first, k_count, mem_buf)
	slots := msstd_sh_map_view(table, map_shape, value, list_ptr(map_buf))
	used := map_buf[0]
	stride := map_buf[1]
	key_off := map_buf[2]
	val_off := map_buf[3]
	w_open(w, 123)
	if w.status != MS_STATUS_OK { return WRITTEN }

	if slots == null or used <= 0 {
		w_close(w, 125)
		return WRITTEN
	}

	frames.append(
		EncodeFrame(
			kind: FRAME_MAP,
			index: 0,
			count: used,
			first: 0,
			stride: stride,
			key_off: key_off,
			val_off: val_off,
			elem_shape: elem_idx,
			val_shape: val_idx,
			k_kind: k_kind,
			depth: depth,
			k_plain: k_plain,
			close_twice: false,
			ptr: slots,
		)
	)
	return PUSHED
}

fn encode_value(
	var w JsonWriter,
	table ConstPtr[Void],
	var frames List[EncodeFrame],
	start_shape Int,
	start_slot ConstPtr[Void],
	start_depth Int,
	var sh_buf,
	mem_buf List[UInt32],
	var map_buf List[Int],
) Int {
	var shape_idx = start_shape
	var slot = start_slot
	var depth = start_depth

	while true {
		if w.status != MS_STATUS_OK { return WRITTEN }
		if depth >= MAX_DEPTH { return no_form(w) }

		msstd_sh_shape(table, shape_idx, list_ptr(sh_buf))

		w0 := sh_buf[0].to_int()
		s_kind := w0 & 255
		s_flags := (w0 >>> 8) & 255
		s_size := sh_buf[1].to_int()
		s_first := sh_buf[3].to_int()
		s_elem := sh_buf[5].to_int()

		if (s_flags & SH_FLAG_JSON_FORM) != 0 {
			rem := if w.status == MS_STATUS_OK { w.limit - w.out.length() } else { 0 }
			var rc CInt = 0
			var st UInt8 = 0
			var lost UInt8 = 0
			frag := msstd_sh_json_hook(
				table,
				shape_idx,
				slot,
				rem,
				w.width,
				w.base_depth + w.levels.length(),
				if w.html_safe { 1 } else { 0 },
				pointer_to(rc),
				pointer_to(st),
				pointer_to(lost),
			)

			if rc >= 0 {
				if lost != 0 { w.lost = true }
				if st != 0 { w_fail(w, st.to_int()) }
				if rc != 0 { return no_form(w) }

				if st == 0 { w_put(w, frag) }
				return WRITTEN
			}
		}

		if (s_flags & SH_FLAG_JSON_TREE) != 0 and s_kind == SH_ALTERNATIVE {
			base := msstd_sh_resolve(table, shape_idx, slot)
			which_idx := msstd_sh_active_case(table, shape_idx, base)
			case_num := which_idx - s_first

			if case_num == 0 {
				w_put(w, "null")
				return WRITTEN
			}

			msstd_sh_member(table, which_idx, list_ptr(mem_buf))

			which_first := mem_buf[4].to_int()
			msstd_sh_member(table, which_first, list_ptr(mem_buf))

			f_shape := mem_buf[1].to_int()
			f_off := member_offset(mem_buf[2])
			payload := msstd_sh_ptr_add(base, f_off)

			if case_num == 1 {
				w_put(w, if msstd_sh_read_u8(payload) != 0 { "true" } else { "false" })
				return WRITTEN
			}

			if case_num == 2 {
				w_number_text(w, msstd_sh_read_str(payload))
				return WRITTEN
			}

			if case_num == 3 {
				w_quoted(w, msstd_sh_read_str(payload), false)
				return WRITTEN
			}

			if case_num == 4 {
				return open_list(w, table, frames, f_shape, payload, depth, sh_buf)
			}
			if case_num == 5 {
				return open_map(
					w,
					table,
					frames,
					f_shape,
					payload,
					depth,
					sh_buf,
					mem_buf,
					map_buf,
				)
			}

			shape_idx = f_shape
			slot = payload
			depth += 1
			continue
		}

		value := msstd_sh_resolve(table, shape_idx, slot)

		if s_kind == SH_BOOL {
			w_put(w, if msstd_sh_read_u8(value) != 0 { "true" } else { "false" })
			return WRITTEN
		}

		if s_kind == SH_UINT {
			v := msstd_sh_read_u64(table, shape_idx, value)
			w_put(
				w,
				if s_size == 8 {
					v.to_string()
				} else {
					(v.to_int() or 0).to_string()
				}
			)
			return WRITTEN
		}

		if s_kind == SH_INT {
			w_put(w, msstd_sh_read_i64(table, shape_idx, value).to_string())
			return WRITTEN
		}

		if s_kind == SH_FLOAT {
			if s_size == 4 {
				fv := msstd_sh_read_f32(value)
				w_put(w, if not fv.is_finite() { "null" } else { fv.to_string() })
			} else {
				dv := msstd_sh_read_f64(value)
				w_put(w, if not dv.is_finite() { "null" } else { dv.to_string() })
			}

			return WRITTEN
		}

		if s_kind == SH_STRING {
			w_quoted(w, msstd_sh_read_str(value), false)
			return WRITTEN
		}

		if s_kind == SH_BYTES {
			w_quoted(w, base64_encode(msstd_sh_read_bytes(value)), false)
			return WRITTEN
		}

		if s_kind == SH_LIST {
			return open_list(w, table, frames, shape_idx, value, depth, sh_buf)
		}
		if s_kind == SH_SET {
			return open_set(w, table, frames, shape_idx, s_elem, value, depth, map_buf)
		}
		if s_kind == SH_MAP {
			return open_map(
				w,
				table,
				frames,
				shape_idx,
				value,
				depth,
				sh_buf,
				mem_buf,
				map_buf,
			)
		}

		if s_kind == SH_OPTIONAL {
			some := msstd_sh_some(table, shape_idx, value)

			if some == null {
				w_put(w, "null")
				return WRITTEN
			}

			shape_idx = s_elem
			slot = some
			depth += 1
			continue
		}

		if s_kind == SH_RECORD {
			rec_first := s_first
			rec_count := sh_buf[4].to_int()
			w_open(w, 123)
			if w.status != MS_STATUS_OK { return WRITTEN }

			if rec_count <= 0 {
				w_close(w, 125)
				return WRITTEN
			}

			frames.append(
				EncodeFrame(
					kind: FRAME_MEMBERS,
					index: 0,
					count: rec_count,
					first: rec_first,
					stride: 0,
					key_off: 0,
					val_off: 0,
					elem_shape: 0,
					val_shape: 0,
					k_kind: 0,
					depth: depth,
					k_plain: false,
					close_twice: false,
					ptr: value,
				)
			)
			return PUSHED
		}

		if s_kind == SH_ALTERNATIVE {
			case_idx := msstd_sh_active_case(table, shape_idx, value)
			msstd_sh_member(table, case_idx, list_ptr(mem_buf))

			c_name := mem_buf[0].to_int()
			c_first := mem_buf[4].to_int()
			c_count := mem_buf[5].to_int()
			cname := msstd_sh_str_at(table, c_name)

			if c_count == 0 {
				w_quoted(w, cname, false)
				return WRITTEN
			}

			w_open(w, 123)
			if w.status != MS_STATUS_OK { return WRITTEN }

			w_key(w, cname)
			w_open(w, 123)
			if w.status != MS_STATUS_OK { return WRITTEN }

			frames.append(
				EncodeFrame(
					kind: FRAME_MEMBERS,
					index: 0,
					count: c_count,
					first: c_first,
					stride: 0,
					key_off: 0,
					val_off: 0,
					elem_shape: 0,
					val_shape: 0,
					k_kind: 0,
					depth: depth,
					k_plain: false,
					close_twice: true,
					ptr: value,
				)
			)
			return PUSHED
		}

		if s_kind == SH_BIGINT or s_kind == SH_DECIMAL {
			w_number_text(w, msstd_sh_text_at(table, shape_idx, value))
			return WRITTEN
		}

		if s_kind == SH_OBJECT {
			var found CInt = 0
			txt := msstd_sh_object_text(table, shape_idx, value, pointer_to(found))
			if found == 0 { return no_form(w) }

			w_quoted(w, txt, false)
			return WRITTEN
		}

		return no_form(w)
	}
}

fn cb_json_write(
	table,
	value ConstPtr[Void],
	has_max UInt8,
	max_bytes Int64,
	has_indent UInt8,
	indent,
	base_depth Int64,
	strict,
	html_safe UInt8,
	lost_out,
	written_out Ptr[UInt8],
	out_str Ptr[Void],
) UInt8 {
	var init_status = MS_STATUS_OK
	var limit = STRING_MAX_LENGTH
	mb := max_bytes.to_int()

	if has_max != 0 {
		if mb < 0 {
			init_status = MS_STATUS_INVALID_INPUT
		} else if mb < STRING_MAX_LENGTH {
			limit = mb
		}
	}

	var width = 0
	ind := indent.to_int()

	if has_indent != 0 {
		if ind < 0 {
			if init_status == MS_STATUS_OK { init_status = MS_STATUS_INVALID_INPUT }
		} else if ind > JSON_INDENT_CEILING {
			width = JSON_INDENT_CEILING
		} else {
			width = ind
		}
	}

	var w = JsonWriter(
		out: BytesBuilder(),
		levels: [],
		limit: limit,
		width: width,
		base_depth: base_depth.to_int(),
		status: init_status,
		html_safe: html_safe != 0,
		lost: false,
	)
	var sh_buf List[UInt32] = [0, 0, 0, 0, 0, 0, 0, 0]
	var mem_buf List[UInt32] = [0, 0, 0, 0, 0, 0, 0, 0]
	var map_buf List[Int] = [0, 0, 0, 0]
	var frames = List[EncodeFrame]()
	root_res := encode_value(
		w,
		table,
		frames,
		msstd_sh_root(table),
		value,
		0,
		sh_buf,
		mem_buf,
		map_buf,
	)
	written := if root_res == NO_FORM { NO_FORM } else { WRITTEN }

	while w.status == MS_STATUS_OK {
		top := frames.pop()
		if top == null { break }

		f := top

		if f.kind == FRAME_LIST {
			if f.index >= f.count {
				w_close(w, 93)
				continue
			}

			item_slot := msstd_sh_ptr_add(f.ptr, f.index * f.stride)
			elem_shape := f.elem_shape
			child_depth := f.depth + 1
			frames.append(frame_with_index(f, f.index + 1))
			w_separate(w)

			if (
				encode_value(
					w,
					table,
					frames,
					elem_shape,
					item_slot,
					child_depth,
					sh_buf,
					mem_buf,
					map_buf,
				) == NO_FORM
			) {
				w_undo(w)
				w_separate(w)
				w_put(w, "null")
			}
		} else if f.kind == FRAME_SET {
			var idx = f.index
			var live_slot = f.ptr

			while idx < f.count {
				entry := msstd_sh_ptr_add(f.ptr, idx * f.stride)

				if msstd_sh_map_live(entry) != 0 {
					live_slot = msstd_sh_ptr_add(entry, f.key_off)
					break
				}

				idx += 1
			}

			if idx >= f.count {
				w_close(w, 93)
				continue
			}

			elem_shape := f.elem_shape
			child_depth := f.depth + 1
			frames.append(frame_with_index(f, idx + 1))
			w_separate(w)

			if (
				encode_value(
					w,
					table,
					frames,
					elem_shape,
					live_slot,
					child_depth,
					sh_buf,
					mem_buf,
					map_buf,
				) == NO_FORM
			) {
				w_undo(w)
				w_separate(w)
				w_put(w, "null")
			}
		} else if f.kind == FRAME_MAP {
			var idx = f.index
			var live_entry = f.ptr

			while idx < f.count {
				entry := msstd_sh_ptr_add(f.ptr, idx * f.stride)

				if msstd_sh_map_live(entry) != 0 {
					live_entry = entry
					break
				}

				idx += 1
			}

			if idx >= f.count {
				w_close(w, 125)
				continue
			}

			key_ptr := msstd_sh_ptr_add(live_entry, f.key_off)
			var k_str = ""

			if f.k_kind == SH_STRING {
				k_str = msstd_sh_read_str(key_ptr)
			} else if f.k_plain {
				k_val := msstd_sh_resolve(table, f.elem_shape, key_ptr)
				case_idx := msstd_sh_active_case(table, f.elem_shape, k_val)
				msstd_sh_member(table, case_idx, list_ptr(mem_buf))
				k_str = msstd_sh_str_at(table, mem_buf[0].to_int())
			} else {
				k_str = msstd_sh_text_at(table, f.elem_shape, key_ptr)
			}

			val_shape := f.val_shape
			val_slot := msstd_sh_ptr_add(live_entry, f.val_off)
			child_depth := f.depth + 1
			frames.append(frame_with_index(f, idx + 1))
			w_key(w, k_str)
			if (
				encode_value(
					w,
					table,
					frames,
					val_shape,
					val_slot,
					child_depth,
					sh_buf,
					mem_buf,
					map_buf,
				) == NO_FORM
			) { w_undo(w) }
		} else {
			var idx = f.index
			var f_shape = 0
			var f_slot = f.ptr
			var f_name = 0
			var found = false

			while idx < f.count {
				msstd_sh_member(table, f.first + idx, list_ptr(mem_buf))
				f_name = mem_buf[0].to_int()
				f_shape = mem_buf[1].to_int()
				f_slot = msstd_sh_ptr_add(f.ptr, member_offset(mem_buf[2]))
				msstd_sh_shape(table, f_shape, list_ptr(sh_buf))

				w0 := sh_buf[0].to_int()
				s_kind := w0 & 255
				s_flags := (w0 >>> 8) & 255
				s_elem := sh_buf[5].to_int()

				if s_kind == SH_OPTIONAL and (s_flags & SH_FLAG_JSON_FORM) == 0 {
					resolved := msstd_sh_resolve(table, f_shape, f_slot)
					some := msstd_sh_some(table, f_shape, resolved)

					if some == null {
						idx += 1
						continue
					}

					f_slot = some
					f_shape = s_elem
				}

				found = true
				break
			}

			if not found {
				w_close(w, 125)
				if f.close_twice { w_close(w, 125) }
				continue
			}

			child_depth := f.depth + 1
			frames.append(frame_with_index(f, idx + 1))
			w_key(w, msstd_sh_str_at(table, f_name))
			if (
				encode_value(
					w,
					table,
					frames,
					f_shape,
					f_slot,
					child_depth,
					sh_buf,
					mem_buf,
					map_buf,
				) == NO_FORM
			) { w_undo(w) }
		}
	}

	msstd_sh_set_u8(lost_out, if w.lost { 1 } else { 0 })
	msstd_sh_set_u8(written_out, if written == WRITTEN { 1 } else { 0 })

	status := if written == NO_FORM or (strict != 0 and w.lost) {
		MS_STATUS_INVALID_DATA
	} else if w.status != MS_STATUS_OK {
		w.status
	} else if not w.levels.is_empty() {
		MS_STATUS_INVALID_DATA
	} else {
		MS_STATUS_OK
	}

	if status == MS_STATUS_OK {
		msstd_sh_set_str(out_str, w.out.drain_string() or "")
	} else {
		msstd_sh_set_str(out_str, "")
	}

	return status.to_uint8() or 0
}

export fn json_write_register() Void {
	if msstd_json_write_ready() != 0 { return }

	msstd_json_write_register(c_fn(cb_json_write))
}
