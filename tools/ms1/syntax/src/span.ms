// Compact source spans, diagnostics, and a local per-file string interner.
// Using a per-file StringTable keeps lexing and parsing 100% lock-free across files.

export type Span {
	file, start, end UInt32
}

export fn span_none() Span => Span(0, 0, 0)

export type DiagNote {
	span Span
	message String
}

export type Diagnostic {
	phase String
	span Span
	message String
	code String = ""
	notes List[DiagNote] = []
	has_end, has_fix Bool = false
	fix_span Span = Span(0, 0, 0)
	fix_replacement String = ""
	// An edit that rewrites the source text of `fix_span` by a rule (`FIX_*`);
	// `attach_message_fixes` writes `fix_replacement` once it can read the module
	// source. `fix_literal` says the text is a number literal, `fix_atomic` that a
	// suffix binds to it without parentheses.
	fix_kind UInt8 = 0
	fix_literal, fix_atomic Bool = false
	// Reported by a pass C runs only on a program that has no other error (ownership),
	// so it is dropped when anything else is wrong.
	late Bool = false
}

// The rewrites a diagnostic can ask for.
export FIX_CALL UInt8 := 1  // `value` -> `value()`
export FIX_FLOAT_OPERAND UInt8 := 2  // `3` -> `3.0`, `n` -> `n.to_float()`; a literal that is not plain digits stays
export FIX_FLOAT_VALUE UInt8 := 3  // as above, but any literal gets `.to_float()`
export FIX_TEXT UInt8 := 4  // `3` -> `"3"`, `n` -> `f"{n}"`

export type StringTable {
	items List[String]
	index Map[String, UInt32]
}

export fn string_table_new() StringTable {
	var items = List[String]()
	var index = Map[String, UInt32]()
	items.append("")
	index[""] = 0
	return StringTable(items, index)
}

fn var StringTable.intern(text &String) UInt32 {
	found := self.index.get(text)
	if found != null { return found }

	id := self.items.length().to_uint32() or 0
	self.items.append(text.clone())
	self.index[text.clone()] = id
	return id
}

fn hold StringTable.get(id UInt32) &String {
	return self.items[id.to_int()]
}
