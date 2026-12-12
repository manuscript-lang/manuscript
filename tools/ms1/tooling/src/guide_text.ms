// Written declarations of the standard library read back from the syntax tree: types,
// parameters and `fn` headers, as the API reference prints them (src/tooling/guide.c).
import (
	SourceLines, source_lines from "./effect_directives.ms",
	extras from "./lint_walk.ms",
	AST_NONE,
	Ast,
	NK_IDENT,
	NK_TYPE_FN,
	NK_TYPE_REF,
	TypeParamInfo from "@syntax/ast.ms",
	lex from "@syntax/lexer.ms",
	TK_COMMA,
	TK_EQ,
	TK_LBRACE,
	TK_LBRACKET,
	TK_LPAREN,
	TK_NEWLINE,
	TK_RBRACE,
	TK_RBRACKET,
	TK_RPAREN from "@syntax/token.ms",
)

// One parsed standard-library file with the token offsets needed to spell defaults.
export type GuideFile {
	path, source String
	ast Ast
	starts List[UInt32]
	kinds List[UInt8]
	// The source's lines, split once for the comments and effects read above
	// declarations.
	lines SourceLines
	mixed, inherent_body Bool = false
}

// The name standing for the receiver while documenting a shared operation of a
// primitive (`T` of `IntegerOperations[T]`), and the text printed instead.
export type Receiver {
	var_name, text String = ""
}

export fn guide_file(path, source &String, ast Ast) GuideFile {
	lexed := lex(0, source)
	return GuideFile(
		path: path.clone(), source: source.clone(), ast: ast,
		starts: lexed.tokens.starts.clone(), kinds: lexed.tokens.kinds.clone(),
		lines: source_lines(source)
	)
}

export fn name_of(ast &Ast, id UInt32) String => ast.strings.get(id).clone()

fn type_list(file &GuideFile, nodes &List[UInt32], recv &Receiver) String {
	return nodes.map(n => type_text(file, n, recv)).join(", ")
}

fn mode_prefix(mode UInt32) String {
	var out = ""
	if mode % 2 == 1 { out = "move " }
	if mode / 4 == 1 { out += "var " }
	return out
}

// The written type of `node` (`Void` when there is none).
export fn type_text(file &GuideFile, node UInt32, recv &Receiver) String {
	if node == AST_NONE { return "Void" }

	ast := file.ast
	tag := ast.tag(node)
	ex := ast.rhs(node).to_int()

	if tag == NK_TYPE_FN {
		fex := ast.lhs(node).to_int()
		count := ast.extra[fex].to_int()
		var params = List[String]()

		for i in 0..count {
			mode := if fex + 1 + count + i < ast.extra.length().to_int_wrapping() {
				ast.extra[fex + 1 + count + i]
			} else {
				0
			}
			params.append(
				mode_prefix(mode) + type_text(
					file, ast.extra[fex + 1 + i], recv
				)
			)
		}

		return f"fn({params.join(", ")}) {type_text(file, ast.rhs(node), recv)}"
	}

	if tag != NK_TYPE_REF { return "Void" }

	name_id := ast.lhs(node)

	if name_id == 0 {
		head := ast.extra[ex]
		inner := type_text(file, ast.extra[ex + 1], recv)

		if head == 2 {
			is_fn := ast.tag(ast.extra[ex + 1]) == NK_TYPE_FN
			return if is_fn { f"({inner})?" } else { f"{inner}?" }
		}

		if head == 3 {
			err := if ast.extra[ex + 2] == AST_NONE {
				"Error"
			} else {
				type_text(file, ast.extra[ex + 2], recv)
			}
			return f"Result[{inner}, {err}]"
		}

		return inner
	}

	var name = name_of(ast, name_id)
	if name == recv.var_name and not recv.text.is_empty() { name = recv.text.clone() }

	argc := ast.extra[ex + 1].to_int()
	args := extras(ast, ex + 2, argc)

	if name == "Nullable" and argc == 1 {
		is_fn := ast.tag(args[0]) == NK_TYPE_FN
		inner := type_text(file, args[0], recv)
		return if is_fn { f"({inner})?" } else { f"{inner}?" }
	}

	if argc == 0 { return name }

	return f"{name}[{type_list(file, args, recv)}]"
}

fn type_parameter(file &GuideFile, info &TypeParamInfo, recv &Receiver) String {
	var text = info.name.clone()
	var first = true

	for b in info.bounds {
		text = text + (if first { " " } else { " & " }) + type_text(file, b, recv)
		first = false
	}

	if info.default != AST_NONE {
		text = text + " = " + type_text(file, info.default, recv)
	}
	return text
}

// `[T Bound & Other = Default, ...]` for the type parameters of `decl` after the first
// `skip` (a method's receiver ones), or nothing.
export fn type_parameters(
	file &GuideFile, decl UInt32, skip Int, recv &Receiver
) String {
	infos := file.ast.type_param_info_after(decl, skip)
	if infos.is_empty() { return "" }

	return f"[{infos.map(i => type_parameter(file, i, recv)).join(", ")}]"
}

// `[T, U]` naming the type parameters of `decl` without bounds.
export fn type_arguments(file &GuideFile, decl UInt32) String {
	infos := file.ast.type_param_info(decl)
	if infos.is_empty() { return "" }

	return f"[{infos.map(i => i.name.clone()).join(", ")}]"
}

fn trimmed(text &String) String {
	var from = 0
	var to = text.length()
	bytes := text.view_bytes()
	while from < to.to_int_wrapping() and is_blank(bytes[from]) {
		from += 1
	}
	while to.to_int_wrapping() > from and is_blank(bytes[to - 1]) {
		to -= 1
	}
	return text.slice(from.to_uint64_wrapping(), to)
}

fn is_blank(b UInt8) Bool => b == 32 or b == 9 or b == 10 or b == 13

// A default written as more than a name keeps its source spelling, up to the delimiter
// that ends the parameter.
export fn default_text(file &GuideFile, name_start, default_node UInt32) String {
	if default_node != AST_NONE and file.ast.tag(default_node) == NK_IDENT {
		return name_of(file.ast, file.ast.lhs(default_node))
	}

	count := file.kinds.length()
	var first = 0
	while first < count.to_int_wrapping() and file.starts[first] < name_start {
		first += 1
	}

	var i = first

	while i < count.to_int_wrapping() {
		if file.kinds[i] != TK_EQ {
			i += 1
			continue
		}

		if i + 1 >= count.to_int_wrapping() { break }

		begin := file.starts[i + 1].to_int()
		var depth = 0

		for j in (i + 1)..count.to_int_wrapping() {
			kind := file.kinds[j]
			at := file.starts[j].to_int()

			if kind == TK_LPAREN or kind == TK_LBRACKET or kind == TK_LBRACE {
				depth += 1
			} else if kind == TK_RPAREN or kind == TK_RBRACKET or kind == TK_RBRACE {
				if depth == 0 {
					return trimmed(file.source.slice(
						begin.to_uint64_wrapping(), at.to_uint64_wrapping()
					))
				}

				depth -= 1
			} else if (kind == TK_COMMA or kind == TK_NEWLINE) and depth == 0 {
				return trimmed(file.source.slice(
					begin.to_uint64_wrapping(), at.to_uint64_wrapping()
				))
			}
		}

		break
	}

	return "..."
}

// Whether the written type is optional (`T?`), which makes a parameter or field default
// to `null`.
export fn is_optional_type(file &GuideFile, node UInt32) Bool {
	if node == AST_NONE or file.ast.tag(node) != NK_TYPE_REF { return false }

	ast := file.ast
	if ast.lhs(node) == 0 {
		return (not ast.is_union_type(node) and ast.extra[ast.rhs(node).to_int()] == 2)
	}

	return name_of(ast, ast.lhs(node)) == "Nullable"
}

// `(a T, move b U = default)` for the parameters of the function `decl`.
export fn parameters(file &GuideFile, decl UInt32, recv &Receiver) String {
	ast := file.ast
	ex := ast.rhs(decl).to_int()
	pcount := ast.extra[ex + 2].to_int()
	var parts = List[String]()

	for i in 0..pcount {
		var text = ""
		mode := ast.fn_param_mode(decl, i)
		if mode % 2 == 1 { text = "move " }
		if ast.extra[ex + 6 + pcount * 3 + i] != 0 { text += "var " }
		text = text + name_of(ast, ast.extra[ex + 3 + 2 * i]) + " "

		type_node := ast.extra[ex + 6 + 2 * pcount + i]
		if type_node != AST_NONE { text += type_text(file, type_node, recv) }

		def := ast.extra[ex + 6 + 4 * pcount + i]

		if def != AST_NONE {
			text = text + " = " + default_text(file, ast.fn_param_start(decl, i), def)
		} else if is_optional_type(file, type_node) {
			text += " = null"
		}

		parts.append(text)
	}

	return f"({parts.join(", ")})"
}
