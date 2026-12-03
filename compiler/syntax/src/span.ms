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
	// An edit that keeps the source text of `fix_span` and appends `fix_suffix`, in
	// parentheses when `fix_parens`; `attach_message_fixes` writes `fix_replacement`
	// once it can read the module source.
	fix_suffix String = ""
	fix_parens Bool = false
}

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

fn var StringTable.intern(text String) UInt32 {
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
