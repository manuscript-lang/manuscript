// Child enumeration over the packed AST (layouts are in @syntax/ast.ms), shared by the
// lint rules.
import (
	min from "@std/math/math.ms",

	Ast,
	NK_ASSIGN,
	NK_ASSIGN_TARGET,
	NK_BINARY,
	NK_BLOCK,
	NK_CALL,
	NK_CALL_EXPR,
	NK_CONST_DECL,
	NK_EXPR_STMT,
	NK_FN_DECL,
	NK_FOR,
	NK_IF,
	NK_INDEX,
	NK_INTERFACE_DECL,
	NK_LAMBDA,
	NK_LET,
	NK_LIST_LIT,
	NK_MAP_LIT,
	NK_MATCH,
	NK_MEMBER,
	NK_NAMED_ARG,
	NK_RANGE,
	NK_RETURN,
	NK_TEST_DECL,
	NK_TRY,
	NK_TYPED_BIND,
	NK_TYPE_APPLY,
	NK_UNARY,
	NK_VAR,
	NK_VOID_STMT,
	NK_WHILE from "@syntax/ast.ms",
	TK_NEWLINE from "@syntax/token.ms",
)

// The extra-pool entries `[from, from + count)` of `ast`.
export fn extras(ast &Ast, from, count Int) List[UInt32] {
	end := min(from + count, ast.extra.length().to_int_wrapping())
	return (from..end).map(i => ast.extra[i].clone())
}

// The child nodes of `id`, in source order (layouts are in @syntax/ast.ms).
export fn children(ast &Ast, id UInt32) List[UInt32] {
	tag := ast.tag(id)
	a := ast.lhs(id)
	b := ast.rhs(id)
	bi := b.to_int()
	if tag == NK_BLOCK { return extras(ast, a.to_int(), bi) }
	if tag == NK_LIST_LIT { return extras(ast, a.to_int(), bi) }
	if tag == NK_MAP_LIT { return extras(ast, a.to_int(), bi * 2) }
	if (
		tag == NK_RETURN or tag == NK_EXPR_STMT or tag == NK_VOID_STMT
		or tag == NK_MEMBER or tag == NK_TRY
	) {
		return [a]
	}
	if (
		tag == NK_LET or tag == NK_VAR or tag == NK_ASSIGN or tag == NK_UNARY
		or tag == NK_NAMED_ARG
	) {
		return [b]
	}
	if tag == NK_WHILE or tag == NK_ASSIGN_TARGET or tag == NK_INDEX or tag == NK_RANGE {
		return [a, b]
	}
	if tag == NK_TYPE_APPLY { return [a] }
	if tag == NK_LAMBDA { return [b] }
	if tag == NK_TEST_DECL { return [b] }
	if tag == NK_FOR { return extras(ast, bi, 2) }
	if tag == NK_BINARY { return extras(ast, bi, 2) }
	if tag == NK_IF {
		return [a].concat(extras(ast, bi, 2))
	}
	if tag == NK_TYPED_BIND { return extras(ast, bi + 2, 1) }
	if tag == NK_CONST_DECL { return extras(ast, bi + 2, 1) }

	if tag == NK_CALL or tag == NK_CALL_EXPR {
		count := ast.extra[bi].to_int()
		args := extras(ast, bi + 1, count)
		return if tag == NK_CALL_EXPR {
			[a].concat(args)
		} else {
			args
		}
	}

	if tag == NK_MATCH {
		count := ast.extra[bi].to_int()
		return [a].concat(extras(ast, bi + 1, count * 2))
	}

	if tag == NK_INTERFACE_DECL {
		return extras(ast, bi + 2, ast.extra[bi + 1].to_int())
	}

	if tag == NK_FN_DECL {
		count := ast.extra[bi + 2].to_int()
		return extras(ast, bi + 3 + count * 2, 1)
	}

	return []
}

fn is_name_char(b UInt8) Bool {
	return (
		(b >= 97 and b <= 122) or (b >= 65 and b <= 90) or (b >= 48 and b <= 57)
		or b == 95
	)
}

// The identifier words written inside the `{...}` interpolations of an f-string's text.
export fn interpolation_words(text &String) List[String] {
	bs := text.view_bytes()
	var words = List[String]()
	var depth = 0
	var i = 0

	while i < bs.length().to_int_wrapping() {
		b := bs[i]

		if b == 92 {
			i += 2
			continue
		}

		if b == 123 { depth += 1 }
		if b == 125 and depth > 0 { depth -= 1 }

		if depth > 0 and is_name_char(b) {
			var j = i
			while j < bs.length().to_int_wrapping() and is_name_char(bs[j]) {
				j += 1
			}
			words.append(
				bs.view(
					i.to_uint64_wrapping(), j.to_uint64_wrapping()
				).decode_utf8() or ""
			)
			i = j
			continue
		}

		i += 1
	}

	return words
}

// The exact end of a node spanning [start, span_end): the parser ends most spans at the
// end of the token after the node (a node that is one token ends at its own end), so
// the node ends at the token before that one, newlines aside.
export fn exact_end(
	starts, ends &List[UInt32], kinds &List[UInt8], start, span_end UInt32
) UInt32 {
	var low = 0
	var high = ends.length()

	while low < high.to_int_wrapping() {
		middle := low + (high.to_int_wrapping() - low) / 2

		if ends[middle] < span_end {
			low = middle + 1
		} else {
			high = middle.to_uint64_wrapping()
		}
	}

	if low >= ends.length().to_int_wrapping() or ends[low] != span_end {
		return span_end
	}

	// A zero-width token (a newline) ends where the token before it does; the node's
	// span ends at the last of them.
	while low + 1 < ends.length().to_int_wrapping() and ends[low + 1] == span_end {
		low += 1
	}

	// The node is the single token it ends at.
	if starts[low] >= start and (low == 0 or starts[low - 1] < start) {
		return span_end
	}

	var k = low - 1
	while k > 0 and kinds[k] == TK_NEWLINE {
		k -= 1
	}
	return if k >= 0 { ends[k] } else { span_end }
}
