// The `effects:` and `permits:` lines of a function's hover. A bundled function names
// its effects in `// ms: effect NAME` comments above it; a project function has those
// of the standard functions it reaches (`@tooling/map_calls.ms`).
import (
	is_extern_flag from "@hir/check_helpers.ms",
	HirModule from "@hir/hir.ms",
	AST_NONE, Ast, NK_FN_DECL from "@syntax/ast.ms",
	ProjectGraph from "@syntax/graph.ms",
	declared_effects from "@tooling/doc_comment.ms",
	map_project from "@tooling/map_calls.ms",
)

// The names a file permits in its leading `// ms: allow_effect NAME` comments.
fn permitted(source String) List[String] {
	var out = List[String]()

	for line in source.split("\n") {
		text := line.trim()
		if text.is_empty() { continue }
		if not text.starts_with("//") { break }

		prefix := "// ms: allow_effect "
		if text.starts_with(prefix) {
			out.append(text.slice(prefix.length(), text.length()).trim().clone())
		}
	}

	return out
}

fn relative(root, path String) String {
	prefix := if root.ends_with(
		"/"
	) { root.clone() } else { root + "/" }
	if path.starts_with(prefix) {
		return path.slice(prefix.length(), path.length()).clone()
	}

	return path.clone()
}

fn is_extern_function(ast Ast, at Int) Bool {
	for decl in ast.decls {
		span := ast.span(decl)
		if ast.tag(
			decl
		) != NK_FN_DECL or at < span.start.to_int() { continue }
		if at >= span.end.to_int() { continue }

		ex := ast.rhs(decl).to_int()
		body := ast.extra[ex + 3 + ast.extra[ex + 2].to_int() * 2]
		return (
			body == AST_NONE
			or ast.rhs(body) == 0
			or is_extern_flag(ast.extra[ex + 1])
		)
	}

	return false
}

// The start of the function declared around `at`, or -1.
fn function_start(ast Ast, at Int) Int {
	for decl in ast.decls {
		span := ast.span(decl)
		if ast.tag(
			decl
		) != NK_FN_DECL { continue }
		if at >= span.start.to_int() and at < span.end.to_int() {
			return span.start.to_int()
		}
	}

	return -1
}

// The effects of the function declared at `at` of the module `path`: the lines the
// hover shows below its signature, or empty for a declaration that is not a function.
export fn effects_block(
	graph ProjectGraph,
	hir HirModule,
	root,
	path,
	source String,
	ast Ast,
	at Int,
) String {
	start := function_start(ast, at)
	if start < 0 { return "" }

	var standard = false
	for module in graph.modules {
		if module.path == path and module.is_stdlib { standard = true }
	}

	var names = List[String]()

	if standard {
		names = declared_effects(source, start)
	} else {
		model := map_project(graph, hir, root)
		file := relative(root, path)

		for fact in model.facts {
			is_callable := fact.kind == "fn" or fact.kind == "method"
			if (
				fact.file == file
				and is_callable
				and fact.from <= start
				and start < fact.to
			) {
				names = fact.effects.clone()
			}
		}
	}

	return render(names, source)
}

// The effects block of the bundled function declared at `at`, read from its comments;
// empty for a function the runtime provides (`extern`, or written `{ ... }`).
export fn bundled_effects(source String, ast Ast, at Int) String {
	start := function_start(ast, at)
	if start < 0 or is_extern_function(ast, at) { return "" }

	return render(declared_effects(source, start), source)
}

// The effects block of a function of `source` that declares or reaches `names`.
fn render(names List[String], source String) String {
	var out = (
		"effects: "
		+ (
			if names.is_empty() {
				"pure (ambient authority only)"
			} else {
				names.join(", ")
			}
		)
	)
	permits := permitted(source)
	if not permits.is_empty() { out += "  \npermits: " + permits.join(", ") }
	return out
}

// `text` (a declaration's hover) with the effects block between its signature and its
// documentation.
export fn with_effects(text, block String) String {
	if block.is_empty() { return text.clone() }

	open := text.slice(3, text.length()).index_of("\n```")
	if open == null { return text.clone() }

	cut := 3 + open + 4
	return text.slice(0, cut) + "\n\n" + block + text.slice(cut, text.length())
}
