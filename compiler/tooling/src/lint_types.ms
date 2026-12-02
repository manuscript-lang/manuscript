// The checker's type of the expression written at a source span: the rules that ask
// what a receiver is (`s.length() == 0` on a String) read it here, as the C lint reads
// the type facts of the checked program (src/tooling/lint.c).
import (
	HirModule from "@hir/hir.ms",
	type_show from "@hir/type_show.ms",
)

// The type of the last HIR node written at each span of one source file, as shown. The
// checker gives every node it builds for an expression (an inlined standard function,
// a conversion) the span of the expression, and the last one is its value.
export type TypeIndex {
	names Map[Int, String]
	tags Map[Int, UInt8] = Map[Int, UInt8]()
}

fn span_key(start, end UInt32) Int => start.to_int() * 4294967296 + end.to_int()

// One index per module of the checked project, by module index.
export fn type_indexes(hir HirModule) List[TypeIndex] {
	var files = List[TypeIndex]()
	var shown = Map[Int, String]()

	for i in 1..hir.tags.length() {
		span := hir.spans[i]
		while files.length() <= span.file.to_int() {
			files.append(TypeIndex(Map[Int, String]()))
		}

		key := span_key(span.start, span.end)

		if span.end > span.start {
			ty := hir.tys[i].to_int()
			if not shown.contains(ty) { shown[ty] = type_show(hir, hir.tys[i]) }
			files[span.file.to_int()].names[key] = shown[ty].clone()
			files[span.file.to_int()].tags[key] = hir.tags[i]
		}
	}

	return files
}

// The type written `[start, end)` as the checker shows it, or "" when it recorded none.
export fn type_at(index TypeIndex, start, end UInt32) String {
	return (index.names.get(span_key(start, end)) or "").clone()
}

// The kind of the last HIR node written `[start, end)`, or 0 when the checker recorded
// none.
export fn tag_at(index TypeIndex, start, end UInt32) UInt8 {
	return index.tags.get(span_key(start, end)) or 0
}
