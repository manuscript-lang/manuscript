// ms: allow_effect std.fs.read

// Names the prelude and the intrinsics own, and the reuse diagnostics for them.
import (
	Checker from "./check_state.ms",
	Diagnostic, Span from "@syntax/span.ms",
)

// Exact MS_PRELUDE_TYPES list from src/abi/prelude.h.
export fn is_prelude_type_name(name String) Bool {
	return (
		name == "Equal"
		or name == "Stringable"
		or name == "Comparable"
		or name == "Hashable"
		or name == "Clonable"
		or name == "Optional"
		or name == "Result"
		or name == "Error"
		or name == "List"
		or name == "Map"
		or name == "Set"
		or name == "ListEntry"
		or name == "MapEntry"
	)
}

export fn is_intrinsic_name(name String) Bool {
	return (
		name == "Bool"
		or name == "Int"
		or name == "Float"
		or name == "Int8"
		or name == "Int16"
		or name == "Int32"
		or name == "Int64"
		or name == "UInt8"
		or name == "UInt16"
		or name == "UInt32"
		or name == "UInt64"
		or name == "Float32"
		or name == "Float64"
		or name == "String"
		or name == "Void"
		or name == "Never"
	)
}

export fn report_intrinsic_reuse(var cx Checker, move span Span, name String) Void {
	pt := Span(span.file, span.start, span.start)
	cx.hir.diags.append(
		Diagnostic(
			"resolution",
			pt,
			f"duplicate or intrinsic name {name}; this name is already declared, imported, or built in, so rename one of them",
			code: "MS2001",
		)
	)
}

// The prelude's constructor names: a declaration cannot reuse one.
export fn is_prelude_constructor_name(name String) Bool {
	return name == "some" or name == "null" or name == "ok" or name == "error"
}

export fn report_constructor_reuse(var cx Checker, move span Span, name String) Void {
	pt := Span(span.file, span.start, span.start)
	cx.hir.diags.append(
		Diagnostic(
			"resolution",
			pt,
			f"declaration {name} reuses a prelude constructor name; rename it, because {name} always refers to the prelude case",
			code: "MS2001",
		)
	)
}

export fn report_prelude_reuse(var cx Checker, move span Span, name String) Void {
	pt := Span(span.file, span.start, span.start)
	cx.hir.diags.append(
		Diagnostic(
			"resolution",
			pt,
			f"declaration {name} reuses a prelude name; rename it, because {name} always refers to the standard declaration",
			code: "MS2001",
		)
	)
}
