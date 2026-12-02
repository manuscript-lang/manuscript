// The format-1 JSON documents of diagnostics, as typed records that `render` encodes
// with the standard-library encoder. Optional fields follow the required ones.
import (
	Data from "@std/core.ms",
	StringifyOptions, stringify from "@std/data/json.ms",
)

// A place in a source file.
export type JsonPos {
	file String
	line, column, offset Int
}

// The edit a diagnostic offers.
export type JsonFix {
	position, end JsonPos
	replacement String
}

// The text a command would have printed, for `--json` results that carry both.
export type JsonText {
	stdout, stderr String
}

// A diagnostic: a phase's (with a subcode when it has one) or a lint finding's (with a
// severity).
export type JsonEntry {
	code, message String
	position JsonPos
	phase, severity, subcode String?
	end JsonPos?
	fix JsonFix?
}

// The document of `ms lint --json` and the diagnostics of `ms fmt --json`.
export type FindingsDocument {
	format Int
	diagnostics List[JsonEntry]
	text JsonText? = null
}

// `value` as indented JSON, the layout every command document uses.
export fn render[T Data](value T) String {
	return stringify(value, StringifyOptions(indent: 2)).get()
}
