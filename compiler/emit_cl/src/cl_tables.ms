// ms: allow_effect ffi

// The fault tables the runtime reads to name functions and source lines in a trace
// (`ms_tables`, the runtime's `MsTables`, ABI 2: no inlined-callee scopes). The library
// reports each function's code size and the source place of every range of its code;
// the table's addresses are relocations against the functions.
import (
	Bytes from "@std/bytes.ms",

	CL_RELOC_DATA,
	CL_RELOC_FUNC,
	ms_cl_define_data,
	ms_cl_func_info,
	ms_cl_func_ranges,
	ms_cl_wait from "./cl_ffi.ms",
	MirModule from "@mir/mir.ms",
)

TABLE_HEADER Int := 80
TABLE_FUNC Int := 24
TABLE_LINE Int := 16
TABLE_ABI_VERSION Int := 2
NO_FILE Int := 4294967295

fn put_u32(var blob List[UInt8], at, v Int) Void {
	var rest = v

	for k in 0..4 {
		blob[at + k] = (rest % 256).to_uint8() or 0
		rest /= 256
	}
}

fn put_u64(var blob List[UInt8], at, v Int) Void {
	put_u32(blob, at, v % 4294967296)
	put_u32(blob, at + 4, v / 4294967296)
}

// A trace shows `name` without its module prefix: `m3__Point__len` is `Point.len`.
fn display_name(name String) String {
	if name.starts_with("m") {
		sep := name.index_of("__")
		if sep != null {
			return name.slice(sep + 2, name.length()).replace("__", ".")
		}
	}

	return name.replace("__", ".")
}

fn base_name(path String) String {
	var last = -1
	bytes := path.view_bytes()

	for i in 0..bytes.length() {
		b := bytes.get(i)
		if b == 47 or b == 92 { last = i }
	}

	if last >= 0 and last + 1 < path.length() {
		return path.slice(last + 1, path.length())
	}

	return path.clone()
}

fn line_of(module MirModule, file, offset UInt32) Int {
	fi := file.to_int()
	if fi < 0 or fi >= module.source_line_starts.length() { return 1 }

	starts := module.source_line_starts[fi]
	var lo = 0
	var hi = starts.length() - 1

	while lo < hi {
		mid := (lo + hi + 1) / 2

		if starts[mid] <= offset { lo = mid } else { hi = mid - 1 }
	}

	return lo + 1
}

fn intern(var strings List[UInt8], text String) Int {
	at := strings.length()
	raw := text.view_bytes()
	for k in 0..raw.length() {
		strings.append(raw.get(k))
	}
	strings.append(0)
	return at
}

// Declared before the entry wrapper that points at it, defined once every function is
// compiled.
export fn define_tables(
	c UInt64,
	module MirModule,
	fn_ids List[UInt32],
	data_id UInt32,
) Void {
	_w := ms_cl_wait(c)
	var strings = List[UInt8]()
	files := module.source_files.map(p => intern(strings, base_name(p)))
	var defined = List[Int]()

	for i in 0..module.funcs.length() {
		f := module.funcs[i]
		if not f.is_extern and not f.blocks.is_empty() {
			defined.append(i)
		}
	}

	var names = List[Int]()
	var ranges = List[List[UInt32]]()
	var nlines = 0

	for i in defined {
		names.append(intern(strings, display_name(module.funcs[i].name)))

		r := ms_cl_func_ranges(c, fn_ids[i])
		nlines += r.length() / 5
		ranges.append(r)
	}

	funcs_at := TABLE_HEADER
	lines_at := funcs_at + defined.length() * TABLE_FUNC
	strings_at := lines_at + nlines * TABLE_LINE
	var blob = [0.to_uint8() or 0].repeated(strings_at + strings.length())
	for k in 0..strings.length() {
		blob[strings_at + k] = strings[k]
	}

	var offs = List[UInt32]()
	var kinds = List[UInt32]()
	var targets = List[UInt32]()
	var addends = List[Int]()
	targets_at := [funcs_at, lines_at, strings_at]

	for k in 0..3 {
		offs.append((8 + 16 * k).to_uint32() or 0)
		kinds.append(CL_RELOC_DATA)
		targets.append(data_id)
		addends.append(targets_at[k])
	}

	put_u32(blob, 0, TABLE_ABI_VERSION)
	put_u64(blob, 16, defined.length())
	put_u64(blob, 32, nlines)
	put_u64(blob, 48, strings.length())

	var line_at = lines_at

	for n in 0..defined.length() {
		f := module.funcs[defined[n]]
		id := fn_ids[defined[n]]
		at := funcs_at + n * TABLE_FUNC
		info := ms_cl_func_info(c, id)
		offs.append(at.to_uint32() or 0)
		kinds.append(CL_RELOC_FUNC)
		targets.append(id)
		addends.append(0)
		put_u32(blob, at + 8, info[1].to_int() or 0)
		put_u32(blob, at + 12, names[n])
		put_u32(
			blob,
			at + 16,
			if f.span.file.to_int() < files.length() {
				files[f.span.file.to_int()]
			} else {
				NO_FILE
			}
		)
		put_u32(blob, at + 20, line_of(module, f.span.file, f.span.start))

		r := ranges[n]
		fline := line_of(module, f.span.file, f.span.start)

		for k in 0..(r.length() / 5) {
			known := r[k * 5 + 2].to_int() != NO_FILE
			offs.append(line_at.to_uint32() or 0)
			kinds.append(CL_RELOC_FUNC)
			targets.append(id)
			addends.append(r[k * 5].to_int())
			put_u32(
				blob,
				line_at + 8,
				if known { r[k * 5 + 3].to_int() } else { fline },
			)
			put_u32(
				blob,
				line_at + 12,
				if known and r[k * 5 + 2].to_int() < files.length() {
					files[r[k * 5 + 2].to_int()]
				} else {
					NO_FILE
				}
			)
			line_at += TABLE_LINE
		}
	}

	size := blob.length().to_uint32() or 0
	ms_cl_define_data(c, data_id, Bytes(blob), size, 8, offs, kinds, targets, addends)
}
