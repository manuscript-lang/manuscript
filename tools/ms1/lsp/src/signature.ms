// ms: allow_effect std.system.read
// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// `textDocument/signatureHelp`: the call the cursor is inside, found from the tokens,
// its callee resolved to a declaration, its parameters read from the declaration.
import (
	JsonValue from "@std/data/json.ms",

	function_detail from "./declaration_text.ms",
	import_target, node_text from "./hover.ms",
	Markup,
	ParameterInformation,
	SignatureHelp,
	SignatureInformation,
	encode,
	raw from "./protocol.ms",
	Position, line_starts, offset_at, position_at from "./text.ms",
	Ast, NK_FN_DECL, NK_TYPE_DECL from "@syntax/ast.ms",
	lex from "@syntax/lexer.ms",
	parse from "@syntax/parser.ms",
	TK_COLON,
	TK_COMMA,
	TK_DOT,
	TK_IDENT,
	TK_LBRACE,
	TK_LBRACKET,
	TK_LPAREN,
	TK_RBRACE,
	TK_RBRACKET,
	TK_RPAREN,
	TokenList from "@syntax/token.ms",
	declaration_comment from "@tooling/doc_comment.ms",
	OCC_IMPORT, find_name, occurrences from "@tooling/occurrences.ms",
)

// A call the cursor is inside.
type Call {
	// Where the callee is written, the end of its last name, the `(`'s token.
	start, name_end, end, open Int
}

fn is_close(
	kind UInt8
) Bool => (kind == TK_RPAREN or kind == TK_RBRACKET or kind == TK_RBRACE)

fn is_open(
	kind UInt8
) Bool => (kind == TK_LPAREN or kind == TK_LBRACKET or kind == TK_LBRACE)

// The index of the opener matching the closer at token `close`, or `close`.
fn matching_opener(tokens &TokenList, close Int) Int {
	var depth = 0
	var i = close

	while i >= 0 {
		kind := tokens.kinds[i]
		if is_close(kind) { depth += 1 }

		if is_open(kind) {
			depth -= 1
			if depth == 0 { return i }
		}

		i -= 1
	}

	return close
}

// The callee of the `(` at token `at` when it directly follows a name (`f(`), a name
// with type arguments (`first[Int](`), through `.` chains whose receiver may be
// parenthesised.
fn callee_of(tokens &TokenList, at Int) Call? {
	var name = at - 1
	var after = at

	if tokens.kinds[name] == TK_RBRACKET and tokens.ends[name] == tokens.starts[at] {
		bracket := matching_opener(tokens, name)
		if bracket == name or bracket == 0 { return null }

		after = bracket
		name = bracket - 1
	}

	if tokens.kinds[name] != TK_IDENT or tokens.ends[name] != tokens.starts[after] {
		return null
	}

	var first = name

	while first >= 2 and tokens.kinds[first - 1] == TK_DOT {
		before := first - 2
		if tokens.ends[before] != tokens.starts[first - 1] { break }

		if tokens.kinds[before] == TK_IDENT {
			first = before
		} else if tokens.kinds[before] == TK_RPAREN {
			group := matching_opener(tokens, before)
			if group != before { first = group }
			break
		} else {
			break
		}
	}

	return Call(
		start: tokens.starts[first].to_int(), name_end: tokens.ends[name].to_int(),
		end: tokens.ends[at - 1].to_int(), open: at
	)
}

// The innermost call still open at `offset`, when the cursor is directly inside its
// parentheses.
fn open_call(tokens &TokenList, offset Int) Call? {
	var stack = List[Call?]()

	for i in 0..tokens.kinds.length().to_int_wrapping() {
		if tokens.starts[i].to_int() >= offset { break }

		kind := tokens.kinds[i]

		if kind == TK_LPAREN {
			stack.append(if i > 0 { callee_of(tokens, i) } else { null })
		} else if kind == TK_LBRACKET or kind == TK_LBRACE {
			stack.append(null)
		} else if is_close(kind) and not stack.is_empty() {
			void stack.pop()
		}
	}

	if stack.is_empty() { return null }

	return stack[stack.length() - 1].clone()
}

// The argument the cursor is in: the position among the commas of the call, or the
// parameter a `name:` label names.
fn active_parameter(
	tokens &TokenList, source &String, call &Call, offset Int, names &List[String]
) Int {
	var depth = 0
	var index = 0
	var segment = call.open + 1
	var label = ""

	for i in call.open + 1..tokens.kinds.length().to_int_wrapping() {
		if tokens.starts[i].to_int() >= offset { break }

		kind := tokens.kinds[i]
		if is_open(kind) { depth += 1 }
		if is_close(kind) { depth -= 1 }

		if depth == 0 and kind == TK_COMMA {
			index += 1
			segment = i + 1
		}
	}

	if (
		segment + 1 < tokens.kinds.length().to_int_wrapping()
		and tokens.kinds[segment] == TK_IDENT and tokens.kinds[segment + 1] == TK_COLON
	) {
		label = source.slice(
			tokens.starts[segment].to_int().to_uint64_wrapping(),
			tokens.ends[segment].to_int().to_uint64_wrapping()
		).clone()
	}
	for i in 0..names.length().to_int_wrapping() {
		if names[i] == label { return i }
	}
	return index
}

// One label per parameter of `list` (`(a, b Int) Int`): the list split at its top-level
// commas, where a bare name shares the next segment's label (`low, high Int` labels
// both).
fn parameter_labels(list &String, count Int) List[String] {
	var labels = List[String]()
	var group_start = 1
	var group_size = 0
	var start = 1
	var depth = 0
	bytes := list.view_bytes()

	for i in 1..bytes.length().to_int_wrapping() {
		if labels.length().to_int_wrapping() >= count { break }

		c := bytes.get(i.to_uint64_wrapping())
		if c == 40 or c == 91 { depth += 1 }
		if c == 41 or c == 93 { depth -= 1 }
		if not (depth < 0 or (c == 44 and depth == 0)) { continue }

		var bare = true
		for k in start..i {
			if bytes.get(k.to_uint64_wrapping()) == 32 { bare = false }
		}
		group_size += 1

		if not bare or depth < 0 {
			text := list.slice(
				group_start.to_uint64_wrapping(), i.to_uint64_wrapping()
			).clone()
			for _n in 0..group_size {
				if labels.length().to_int_wrapping() < count {
					labels.append(text.clone())
				}
			}
			group_size = 0
			group_start = i + 2
		}

		start = i + 2
	}

	return labels
}

// What follows the type parameters at the start of `detail`.
fn parameter_list(detail &String) String {
	if not detail.starts_with("[") { return detail.clone() }

	close := detail.index_of("]") or 0
	return detail.slice(close + 1, detail.length()).clone()
}

// The documentation, or `null` written out when there is none.
fn documentation_of(docs &String) JsonValue => raw(
	if docs.is_empty() { "null" } else { encode(Markup("markdown", docs.clone())) }
)

fn result_json(label &String, labels &List[String], docs &String, active Int) String {
	return encode(SignatureHelp(
		[SignatureInformation(
			label.clone(), labels.map(l => ParameterInformation(l.clone())),
			documentation_of(docs)
		)],
		0,
		active,
	))
}

// The declaration `name` names in `ast`: a function, or a record type (constructed with
// its fields).
fn declared(ast &Ast, name &String) UInt32 {
	for decl in ast.decls {
		if ast.lhs(decl) == 0 or ast.strings.get(ast.lhs(decl)) != name { continue }

		tag := ast.tag(decl)
		if tag == NK_FN_DECL or tag == NK_TYPE_DECL { return decl }
	}

	return 0
}

// The `textDocument/signatureHelp` result.
export fn signature_help(
	path, source &String, overlay &Map[String, String], position &Position
) String {
	offset := offset_at(source, position, false)
	if offset == null { return "null" }

	tokens := lex(0, source).tokens
	call := open_call(tokens, offset)
	if call == null { return "null" }

	name := source.slice(
		call.start.to_uint64_wrapping(), call.name_end.to_uint64_wrapping()
	).clone()
	written := source.slice(
		call.start.to_uint64_wrapping(), call.end.to_uint64_wrapping()
	).clone()
	var last = name.clone()

	while last.contains(".") {
		dot := last.index_of(".") or 0
		last = last.slice(dot + 1, last.length()).clone()
	}

	var base = last.clone()
	open := last.index_of("[")
	if open != null { base = last.slice(0, open).clone() }

	ast := parse(0, source)
	var target_source = source.clone()
	var target_ast = ast.clone()
	var decl = declared(ast, base)

	if decl == 0 {
		for hit in occurrences(ast, source) {
			if hit.kind != OCC_IMPORT or hit.name != base { continue }

			target := import_target(path, source, overlay, ast, hit.def_start)
			if target == null { continue }

			target_source = target.source.clone()
			target_ast = target.ast.clone()
			decl = target.decl
		}
	}

	if decl == 0 { return "null" }

	var labels = List[String]()
	var names = List[String]()
	var label = ""
	var start = target_ast.span(decl).start.to_int()
	if (
		start >= 7
		and target_source.slice(
			(start - 7).to_uint64_wrapping(), start.to_uint64_wrapping()
		) == "export "
	) {
		start -= 7
	}

	ex := target_ast.rhs(decl).to_int()

	if target_ast.tag(decl) == NK_FN_DECL {
		count := target_ast.extra[ex + 2].to_int()
		for i in 0..count {
			names.append(
				target_ast.strings.get(
					target_ast.extra[ex + 3 + i * 2]
				).clone()
			)
		}

		detail := function_detail(
			target_source,
			find_name(target_source, target_ast.span(decl).start.to_int(), base), base
		)
		list := parameter_list(detail)
		labels = parameter_labels(list, count)

		// A call that names its type arguments keeps them; otherwise the declared ones.
		generic := detail.slice(0, detail.length() - list.length())
		label = if written.contains(
			"["
		) { written + list } else { written + generic + list }
	} else {
		var parts = List[String]()

		for i in 0..target_ast.extra[ex + 1].to_int() {
			field := target_ast.strings.get(target_ast.extra[ex + 2 + i * 3]).clone()
			shown := f"{field} {node_text(target_ast, target_source, target_ast.extra[ex + 3 + i * 3])}"
			names.append(field)
			labels.append(shown.clone())
			parts.append(shown)
		}

		label = f"{written}({parts.join(", ")}) {base}"
	}

	line := position_at(target_source, line_starts(target_source), start).line + 1
	docs := declaration_comment(target_source, start, line)
	active := active_parameter(tokens, source, call, offset, names)
	return result_json(label, labels, docs, active)
}
