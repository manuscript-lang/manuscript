// ms: allow_effect ffi

// The fault tables the runtime reads to name functions and source lines in a trace
// (`ms_tables`, the runtime's `MsTables`, ABI 2 or ABI 3 when inline scopes exist). The
// library reports each function's code size and the source place of every range of its
// code; the table's addresses are relocations against the functions.
import (
	Bytes from "@std/bytes.ms",

	CL_EXPORT,
	CL_IMPORT,
	CL_RELOC_DATA,
	CL_RELOC_FUNC,
	ms_cl_declare_data,
	ms_cl_define_data,
	ms_cl_error,
	ms_cl_finish,
	ms_cl_free,
	ms_cl_func_info,
	ms_cl_func_ranges,
	ms_cl_last_error,
	ms_cl_load,
	ms_cl_new,
	ms_cl_wait from "./cl_ffi.ms",
	display_source_file from "@abi/source_path.ms",
	MirCgu from "@mir/cgu.ms",
	display_fn_name, is_trace_hidden_adapter from "@mir/display.ms",
	MirFunc, MirModule from "@mir/mir.ms",
)

TABLE_HEADER Int := 80
TABLE_FUNC Int := 24
TABLE_LINE Int := 16
TABLE_SCOPE Int := 16
TABLE_ABI_VERSION Int := 2
TABLE_ABI_SCOPES Int := 3
NO_FILE Int := 4294967295

fn put_u32(var blob &List[UInt8], at, v Int) Void {
	var rest = v

	for k in 0..4 {
		blob[(at + k).to_uint64_wrapping()] = (rest % 256).to_uint8() or 0
		rest /= 256
	}
}

fn put_u64(var blob &List[UInt8], at, v Int) Void {
	put_u32(blob, at, v % 4294967296)
	put_u32(blob, at + 4, v / 4294967296)
}

fn line_of(module &MirModule, file, offset UInt32) Int {
	fi := file.to_int()
	if fi < 0 or fi >= module.source_line_starts.length().to_int_wrapping() { return 1 }

	starts := module.source_line_starts[fi]
	if starts.is_empty() { return 1 }

	var lo = 0
	var hi = starts.length().to_int_wrapping() - 1

	while lo < hi {
		mid := (lo + hi + 1) / 2

		if starts[mid] <= offset { lo = mid } else { hi = (mid - 1) }
	}

	return lo + 1
}

fn intern(var strings &List[UInt8], text &String) Int {
	at := strings.length()
	raw := text.view_bytes()
	for k in 0..raw.length().to_int_wrapping() {
		strings.append(raw.get(k.to_uint64_wrapping()))
	}
	strings.append(0)
	return at.to_int_wrapping()
}

type ScopeEntry {
	name_off, file_off, parent, call_line Int
}

export type ClTablesBlob {
	blob List[UInt8]
	offs, kinds, targets List[UInt32]
	addends List[Int]
}

export fn build_tables_blob_for(
	module &MirModule, defined &List[Int], fn_ids &List[UInt32], data_id UInt32,
	sizes &List[Int], ranges &List[List[UInt32]], use_file_map Bool,
	local_files &List[Int], file_map &Map[Int, Int]
) ClTablesBlob {
	var strings = List[UInt8]()
	files := if use_file_map {
		local_files.map(
			gfi => intern(
				strings, display_source_file(module.source_files[gfi])
			)
		)
	} else {
		module.source_files.map(p => intern(strings, display_source_file(p)))
	}
	var names = List[Int]()
	var nlines = 0
	var scope_entries = List[ScopeEntry]()
	var scope_maps = List[List[Int]]()

	for n in 0..defined.length().to_int_wrapping() {
		i := defined[n]
		f := module.funcs[i]
		names.append(intern(
			strings,
			if f.display.is_empty() {
				display_fn_name(f.name)
			} else {
				f.display.clone()
			}
		))
		nlines += (ranges[n].length() / 5).to_int_wrapping()

		var smap = [0]

		for s in 0..f.scopes.length().to_int_wrapping() {
			sc := f.scopes[s]

			if is_trace_hidden_adapter(sc.name) {
				p := sc.parent.to_int()
				mapped := if p >= 0 and p < smap.length().to_int_wrapping() { smap[p] } else { 0 }
				smap.append(mapped)
				continue
			}

			var parent = sc.parent.to_int()
			var call_sp = sc.call.clone()
			var steps = 0

			while (
				parent > 0 and parent <= f.scopes.length().to_int_wrapping()
				and steps < f.scopes.length().to_int_wrapping()
				and is_trace_hidden_adapter(f.scopes[parent - 1].name)
			) {
				call_sp = f.scopes[parent - 1].call.clone()
				parent = f.scopes[parent - 1].parent.to_int()
				steps += 1
			}

			name_off := intern(strings, display_fn_name(sc.name))
			fi := sc.file.to_int()
			var file_off = NO_FILE

			if use_file_map {
				lfi := file_map.get(fi)
				if lfi != null and lfi < files.length().to_int_wrapping() {
					file_off = files[lfi]
				}
			} else if fi >= 0 and fi < files.length().to_int_wrapping() {
				file_off = files[fi]
			}

			mapped_parent := if parent >= 0 and parent < smap.length().to_int_wrapping() {
				smap[parent]
			} else {
				0
			}
			call_line := if (
				call_sp.file == 0 and call_sp.start == 0 and call_sp.end == 0
			) {
				0
			} else {
				line_of(module, call_sp.file, call_sp.start)
			}
			scope_entries.append(
				ScopeEntry(name_off, file_off, mapped_parent, call_line)
			)
			smap.append(scope_entries.length().to_int_wrapping())
		}

		scope_maps.append(smap)
	}

	nscopes := scope_entries.length()
	funcs_at := TABLE_HEADER
	lines_at := funcs_at + defined.length().to_int_wrapping() * TABLE_FUNC
	lscopes_at := lines_at + nlines * TABLE_LINE
	scopes_at := lscopes_at + (if nscopes > 0 { nlines * 4 } else { 0 })
	strings_at := scopes_at + nscopes.to_int_wrapping() * TABLE_SCOPE
	var blob = [0.to_uint8() or 0].repeated(
		(strings_at + strings.length().to_int_wrapping()).to_uint64_wrapping()
	)
	for k in 0..strings.length().to_int_wrapping() {
		blob[(strings_at + k).to_uint64_wrapping()] = strings[k]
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

	if nscopes > 0 {
		if nlines > 0 {
			offs.append(56)
			kinds.append(CL_RELOC_DATA)
			targets.append(data_id)
			addends.append(lscopes_at)
		}

		offs.append(64)
		kinds.append(CL_RELOC_DATA)
		targets.append(data_id)
		addends.append(scopes_at)
	}

	put_u32(blob, 0, if nscopes > 0 { TABLE_ABI_SCOPES } else { TABLE_ABI_VERSION })
	put_u64(blob, 16, defined.length().to_int_wrapping())
	put_u64(blob, 32, nlines)
	put_u64(blob, 48, strings.length().to_int_wrapping())
	put_u64(blob, 72, nscopes.to_int_wrapping())

	for s in 0..nscopes {
		se := scope_entries[s]
		sat := scopes_at + s.to_int_wrapping() * TABLE_SCOPE
		put_u32(blob, sat, se.name_off)
		put_u32(blob, sat + 4, se.file_off)
		put_u32(blob, sat + 8, se.parent)
		put_u32(blob, sat + 12, se.call_line)
	}

	var line_at = lines_at
	var lscope_at = lscopes_at

	for n in 0..defined.length().to_int_wrapping() {
		f := module.funcs[defined[n]]
		id := fn_ids[defined[n]]
		at := funcs_at + n * TABLE_FUNC
		offs.append(at.to_uint32() or 0)
		kinds.append(CL_RELOC_FUNC)
		targets.append(id)
		addends.append(0)
		put_u32(blob, at + 8, sizes[n])
		put_u32(blob, at + 12, names[n])

		var fn_file_off = NO_FILE
		gfi := f.span.file.to_int()

		if use_file_map {
			lfi := file_map.get(gfi)
			if lfi != null and lfi < files.length().to_int_wrapping() {
				fn_file_off = files[lfi]
			}
		} else if gfi < files.length().to_int_wrapping() {
			fn_file_off = files[gfi]
		}

		put_u32(blob, at + 16, fn_file_off)
		put_u32(
			blob,
			at + 20,
			if f.tail_callee >= 0 {
				0
			} else {
				line_of(module, f.span.file, f.span.start)
			}
		)

		r := ranges[n]
		smap := scope_maps[n]

		for k in 0..(r.length() / 5) {
			known := r[k * 5 + 2].to_int() != NO_FILE
			offs.append(line_at.to_uint32() or 0)
			kinds.append(CL_RELOC_FUNC)
			targets.append(id)
			addends.append(r[k * 5].to_int())

			// Synthetic instructions (`span_none()`) have no srcloc (`known == false`);
			// emit line 0 so the runtime skips synthetic frames or falls back via
			// `find_line_before` when innermost.
			put_u32(blob, line_at + 8, if known { r[k * 5 + 3].to_int() } else { 0 })
			put_u32(
				blob,
				line_at + 12,
				if known and r[
					k * 5 + 2
				].to_int() < files.length().to_int_wrapping() {
					files[r[k * 5 + 2].to_int()]
				} else {
					NO_FILE
				}
			)
			line_at += TABLE_LINE

			if nscopes > 0 {
				raw_sc := if known { r[k * 5 + 4].to_int() } else { 0 }
				mapped_sc := if raw_sc >= 0 and raw_sc < smap.length().to_int_wrapping() {
					smap[raw_sc]
				} else {
					0
				}
				put_u32(blob, lscope_at, mapped_sc)
				lscope_at += 4
			}
		}
	}

	return ClTablesBlob(blob, offs, kinds, targets, addends)
}

export fn build_tables_blob(
	module &MirModule, defined &List[Int], fn_ids &List[UInt32], data_id UInt32,
	sizes &List[Int], ranges &List[List[UInt32]]
) ClTablesBlob => build_tables_blob_for(
	module, defined, fn_ids, data_id, sizes, ranges, false, [], Map[Int, Int]()
)

// Whether `f` belongs in the Cranelift fault symbol table: excludes externs, empty
// declarations, and compiler-generated `__fnref_*`/`__bm_*` adapters. Stack-check
// stubs (`tail_callee >= 0`) stay in the table with line 0 so deep recursion skips
// them via `spend_step` instead of exhausting `MS_FRAMES_NATIVE_MAX`.
export fn include_in_fault_tables(f &MirFunc) Bool => (
	not f.is_extern and not f.blocks.is_empty() and not is_trace_hidden_adapter(f.name)
)

// Declared before the entry wrapper that points at it, defined once every function is
// compiled.
export fn define_tables(
	c UInt64, module &MirModule, fn_ids &List[UInt32], data_id UInt32
) Void {
	void ms_cl_wait(c)

	defined := (0..module.funcs.length().to_int_wrapping()).filter(
		i => include_in_fault_tables(module.funcs[i])
	)
	var sizes = List[Int]()
	var ranges = List[List[UInt32]]()

	for i in defined {
		info := ms_cl_func_info(c, fn_ids[i])
		sizes.append(info[1].to_int() or 0)
		ranges.append(ms_cl_func_ranges(c, fn_ids[i]))
	}

	built := build_tables_blob(module, defined, fn_ids, data_id, sizes, ranges)
	size := built.blob.length().to_uint32() or 0
	ms_cl_define_data(
		c, data_id, Bytes(built.blob), size, 8, built.offs, built.kinds, built.targets,
		built.addends
	)
}

// Defines the exported per-CGU `MsTables` blob using CGU-local file indices.
export fn define_tables_for(
	c UInt64, module &MirModule, cgu &MirCgu, fn_ids &List[UInt32], data_id UInt32
) Void {
	void ms_cl_wait(c)

	defined := cgu.func_indices.filter(i => include_in_fault_tables(module.funcs[i]))
	var sizes = List[Int]()
	var ranges = List[List[UInt32]]()

	for i in defined {
		info := ms_cl_func_info(c, fn_ids[i])
		sizes.append(info[1].to_int() or 0)
		ranges.append(ms_cl_func_ranges(c, fn_ids[i]))
	}

	built := build_tables_blob_for(
		module, defined, fn_ids, data_id, sizes, ranges, true, cgu.local_files,
		cgu.file_map
	)
	size := built.blob.length().to_uint32() or 0
	ms_cl_define_data(
		c, data_id, Bytes(built.blob), size, 8, built.offs, built.kinds, built.targets,
		built.addends
	)
}

// Emits a tiny object file exporting `ms_tables` (ABI 4 `MsTableSet`) referencing
// every CGU's exported `ms_tables_<cgu_id>` symbol.
export fn emit_cl_tables_set(library &String, table_syms &List[String]) Bytes! {
	if ms_cl_load(library) != 0 {
		return error(Error(f"cranelift load failed: {ms_cl_last_error()}"))
	}

	c := ms_cl_new("", ["opt_level", "threads"], ["none", "1"])
	if c == 0 {
		return error(Error(f"cranelift init failed: {ms_cl_error(0)}"))
	}

	set_id := ms_cl_declare_data(c, "ms_tables", CL_EXPORT, false, false)
	count := table_syms.length()
	blob_size := 8 + count * 8
	var blob = [0.to_uint8() or 0].repeated(blob_size)
	put_u32(blob, 0, 4)
	put_u32(blob, 4, count.to_int_wrapping())

	var offs = List[UInt32]()
	var kinds = List[UInt32]()
	var targets = List[UInt32]()
	var addends = List[Int]()

	for i in 0..count {
		item := ms_cl_declare_data(c, table_syms[i], CL_IMPORT, false, false)
		offs.append((8 + i * 8).to_uint32() or 0)
		kinds.append(CL_RELOC_DATA)
		targets.append(item)
		addends.append(0)
	}

	ms_cl_define_data(
		c, set_id, Bytes(blob), blob_size.to_uint32() or 0, 8, offs, kinds, targets,
		addends
	)

	obj := ms_cl_finish(c)

	if obj.is_empty() {
		err := ms_cl_error(c)
		ms_cl_free(c)
		return error(Error(f"cranelift tables_set failed: {err}"))
	}

	ms_cl_free(c)
	return ok(obj)
}
