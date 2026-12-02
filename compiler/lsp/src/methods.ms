// ms: allow_effect std.fs.read
// ms: allow_effect std.env.read

// The methods a value can be called with, for completion: the functions declared on its
// type in the project and the bundled modules, and the operations of the built-in types
// that `core/intrinsics.ms` declares.
import (
	read_file from "@std/os/fs.ms",

	function_detail from "./declaration_text.ms",
	receiver_name from "./members.ms",
	MethodSite, StdIndex, receiver_of from "./std_index.ms",
	line_starts, position_at from "./text.ms",
	read_fn_param_default from "@hir/check_helpers.ms",
	Ast, NK_FN_DECL, NK_INTERFACE_DECL from "@syntax/ast.ms",
	ProjectGraph from "@syntax/graph.ms",
	parse from "@syntax/parser.ms",
	declaration_comment from "@tooling/doc_comment.ms",
	find_name from "@tooling/occurrences.ms",
)

export type MethodItem {
	name, detail, docs String
	labels List[String]
	skip List[Bool]
}

// A method's receiver split into its name and top-level type arguments.
fn split_type(text String) List[String] {
	open := text.index_of("[")
	if open == null { return [text.clone()] }

	var parts = [text.slice(0, open).clone()]
	var depth = 0
	var from = open + 1
	bytes := text.view_bytes()

	for i in open..bytes.length() {
		b := bytes.get(i)
		if b == 91 { depth += 1 }
		if b == 93 { depth -= 1 }

		if (b == 44 and depth == 1) or (b == 93 and depth == 0) {
			parts.append(text.slice(from, i).trim().clone())
			from = i + 1
		}
	}

	return parts
}

// Whether the receiver written as `pattern`, whose own type parameters are `params`,
// takes a value of type `shown`.
fn unify(pattern, shown String, params List[String]) Bool {
	p := pattern.trim().clone()
	s := shown.trim().clone()
	if params.contains(p) { return true }

	if p.ends_with("?") or p.ends_with("!") {
		same := s.ends_with(p.slice(p.length() - 1, p.length()))
		cut_p := p.slice(0, p.length() - 1).clone()
		cut_s := s.slice(0, s.length() - 1).clone()
		return same and unify(cut_p, cut_s, params)
	}

	a := split_type(p)
	b := split_type(s)
	if a.length() != b.length() or a[0] != b[0] { return false }

	for i in 1..a.length() {
		if not unify(a[i], b[i], params) { return false }
	}
	return true
}

// The receiver written before the name of the method declared at `at`: `List[T]`.
fn receiver_text(source String, ast Ast, decl UInt32, at Int) String {
	start := ast.span(decl).start.to_int()
	var head = source.slice(start, at).trim().clone()
	for word in ["export ", "fn ", "var ", "hold "] {
		if head.starts_with(word) {
			head = head.slice(word.length(), head.length()).trim().clone()
		}
	}
	return if head.ends_with(".") {
		head.slice(0, head.length() - 1).clone()
	} else {
		head
	}
}

// Whether method `decl` takes a value of type `shown`.
fn fits(source String, ast Ast, decl UInt32, at Int, shown String) Bool {
	pattern := receiver_text(source, ast, decl, at)
	if not pattern.contains("[") { return true }

	own := ast.type_params(decl)
	count := ast.receiver_type_param_count(decl)
	params := (0..count).map(i => own[i].clone())
	return unify(pattern, shown, params)
}

fn item_of(source String, ast Ast, decl UInt32, at Int, name String) MethodItem {
	ex := ast.rhs(decl).to_int()
	count := ast.extra[ex + 2].to_int()
	var labels = List[String]()
	var skip = List[Bool]()

	for i in 0..count {
		labels.append(ast.strings.get(ast.extra[ex + 3 + i * 2]).clone())
		skip.append(read_fn_param_default(ast, ex, count, i) != 0)
	}

	var start = ast.span(decl).start.to_int()
	if start >= 7 and source.slice(
		start - 7,
		start,
	) == "export " { start -= 7 }

	line := position_at(source, line_starts(source), start).line + 1
	return MethodItem(
		name: name.clone(),
		detail: function_detail(source, at, name),
		docs: declaration_comment(source, start, line),
		labels: labels,
		skip: skip,
	)
}

// A bundled module read for its sites.
type Parsed {
	text String
	ast Ast
}

// The method written at `site`: an operation is a member of an interface, any other a
// function declaration. `null` when the type does not take it.
fn site_item(
	var files Map[String, Parsed],
	site MethodSite,
	name,
	shown String,
) MethodItem? {
	if not files.contains(site.path) {
		raw := read_file(site.path).wait()
		if raw.is_error() { return null }

		text := raw.get().into_string()
		if text == null { return null }

		files[site.path.clone()] = Parsed(text: text.clone(), ast: parse(0, text))
	}

	file := files.get(site.path)
	if file == null { return null }

	ast := file.ast

	for decl in ast.decls {
		tag := ast.tag(decl)

		if tag == NK_FN_DECL and not site.operation {
			if ast.strings.get(ast.lhs(decl)) != name { continue }
			if (
				find_name(
					file.text,
					ast.span(decl).start.to_int(),
					name,
				) != site.name_start
			) {
				continue
			}
			if not fits(file.text, ast, decl, site.name_start, shown) { return null }

			return item_of(file.text, ast, decl, site.name_start, name)
		}

		if tag != NK_INTERFACE_DECL or not site.operation { continue }

		ex := ast.rhs(decl).to_int()

		for k in 0..ast.extra[ex + 1].to_int() {
			member := ast.extra[ex + 2 + k]
			if ast.strings.get(ast.lhs(member)) != name { continue }
			if (
				find_name(
					file.text,
					ast.span(member).start.to_int(),
					name,
				) != site.name_start
			) {
				continue
			}

			return item_of(file.text, ast, member, site.name_start, name)
		}
	}

	return null
}

// Whether the bundled module at `path` is loaded into every program.
fn is_prelude(path String) Bool {
	return (
		path.contains("/stdlib/core/")
		or path.ends_with("/collections/collections.ms")
	)
}

// The methods of a value of type `shown`, the project's first.
export fn methods_of(graph ProjectGraph, std StdIndex, shown String) List[MethodItem] {
	base := receiver_name(shown)
	var out = List[MethodItem]()
	var seen = Set[String]()

	for module in graph.modules {
		for decl in module.ast.decls {
			if module.ast.tag(decl) != NK_FN_DECL { continue }
			if receiver_of(module.ast, decl) != base { continue }

			name := module.ast.strings.get(module.ast.lhs(decl)).clone()
			at := find_name(module.source, module.ast.span(decl).start.to_int(), name)
			if at < 0 or seen.contains(name) { continue }
			if not fits(module.source, module.ast, decl, at, shown) { continue }

			seen.add(name.clone())
			out.append(item_of(module.source, module.ast, decl, at, name))
		}
	}

	var files = Map[String, Parsed]()

	for e in std.methods.entries() {
		dot := e.key.index_of(".")
		if dot == null or not (e.value.operation or is_prelude(e.value.path)) { continue }

		receiver := e.key.slice(0, dot)
		if receiver != base and receiver != "*" { continue }

		name := e.key.slice(dot + 1, e.key.length()).clone()
		if seen.contains(name) { continue }

		item := site_item(files, e.value, name, shown)
		if item == null { continue }

		seen.add(name.clone())
		out.append(item)
	}

	return out
}
