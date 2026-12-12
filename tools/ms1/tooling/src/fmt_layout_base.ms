// Token classes and the layout tree types the formatter shares.
import (
	FTK_COMMENT, FmtTok, fmt_indent_of, fmt_slice from "./fmt_text.ms",
	AST_NONE, Ast, NK_BLOCK, NK_IF, NK_LAMBDA, NK_MATCH, NK_UNARY from "@syntax/ast.ms",
	TK_BANG_EQ,
	TK_EOF,
	TK_EQ_EQ,
	TK_GT,
	TK_GT_EQ,
	TK_LT,
	TK_LT_EQ,
	TK_MINUS,
	TK_NEWLINE,
	TK_CARET,
	TK_PERCENT,
	TK_SHL,
	TK_SHR,
	TK_USHR,
	TK_PLUS,
	TK_SLASH,
	TK_STAR from "@syntax/token.ms",
)

export fn is_layout_token(k UInt8) Bool {
	return k == TK_NEWLINE or k == TK_EOF
}

export fn is_arith(k UInt8) Bool {
	return (
		k == TK_PLUS or k == TK_MINUS or k == TK_STAR or k == TK_SLASH
		or k == TK_PERCENT or k == TK_CARET or k == TK_SHL or k == TK_SHR or k == TK_USHR
	)
}

export fn is_comparison(k UInt8) Bool {
	return (
		k == TK_EQ_EQ or k == TK_BANG_EQ or k == TK_LT or k == TK_GT or k == TK_LT_EQ
		or k == TK_GT_EQ
	)
}

export fn is_block_lambda(ast &Ast, id UInt32) Bool {
	if id == AST_NONE or ast.tag(id) != NK_LAMBDA {
		return false
	}

	body := ast.rhs(id)
	if body == AST_NONE or ast.tag(body) != NK_BLOCK {
		return false
	}

	return ast.rhs(body).to_int() > 1
}

export fn is_suite_expr(ast &Ast, id UInt32) Bool {
	var cur = id
	while cur != AST_NONE and ast.tag(cur) == NK_UNARY {
		cur = ast.rhs(cur)
	}
	if cur == AST_NONE {
		return false
	}

	tag := ast.tag(cur)
	return tag == NK_LAMBDA or tag == NK_MATCH or tag == NK_IF
}

// --- Group-tree expression layout (format_layout.c, format_tree.c, format_render.c) ---

export type LayNode {
	tok FmtTok
	space Bool
	group Int?
}

export type LayGroup {
	open, close FmtTok
	nodes List[LayNode]
	force, parameters, items, callee, is_list Bool
}

export type Layout {
	src String
	lines List[String]
	groups List[LayGroup]
	by_open Map[Int, Int]
	by_item Map[Int, Int]
}

export fn lay_is_trivia(node &LayNode) Bool {
	return is_layout_token(node.tok.kind) or node.tok.kind == FTK_COMMENT
}

export fn lay_tok_text(l &Layout, tok &FmtTok) String {
	return fmt_slice(l.src, tok.lo.to_int(), tok.hi.to_int())
}

export fn lay_line_indent(l &Layout, line UInt32) Int {
	idx := line.to_int() - 1
	if idx < 0 or idx >= l.lines.length().to_int_wrapping() {
		return 0
	}

	return fmt_indent_of(l.lines[idx])
}
