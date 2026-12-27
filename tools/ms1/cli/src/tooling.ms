// ms: allow_effect std.fs.read

// Tooling passes: linter (nested match MSL107, shadowed payload MSL106), formatter,
// and stdlib/project symbol search.
import (
	GlobOptions, glob, read_file from "@std/os/fs.ms",
	TextWriter from "@std/text/writer.ms",

	Decl, Expr, Stmt from "./ast.ms",
	DiagBag from "./diag.ms",
	parse from "./parser.ms",
	LoadedProgram from "./project.ms",
)

export fn lint_program(prog &LoadedProgram, var diags &DiagBag) Void {
	for mod_id in prog.order {
		m := prog.modules[mod_id.to_uint64()]

		for d in m.decls {
			match d.kind {
				Fn(_, _, _, _, _, _, _, _, _, body, _, _) | TestDef(_, body) | BenchDef(
					_, body
				) => {
					lint_stmts(body, 0, diags)
				}
				_ => void
			}
		}
	}
}

fn lint_stmts(stmts &List[Stmt], match_depth Int, var diags &DiagBag) Void {
	for s in stmts {
		match s.kind {
			Bind(_, _, v, _) | Destructure(_, v, _) | ExprStmt(v, _) => lint_expr(
				v, match_depth, diags
			)
			Assign(t, _, v) => {
				lint_expr(t, match_depth, diags)
				lint_expr(v, match_depth, diags)
			}
			Return(v) => if v != null { lint_expr(v, match_depth, diags) }
			IfStmt(c, _, tb, eb) => {
				lint_expr(c, match_depth, diags)
				lint_stmts(tb, match_depth, diags)
				lint_stmts(eb, match_depth, diags)
			}
			WhileStmt(c, body) => {
				lint_expr(c, match_depth, diags)
				lint_stmts(body, match_depth, diags)
			}
			ForStmt(_, _, it, body) => {
				lint_expr(it, match_depth, diags)
				lint_stmts(body, match_depth, diags)
			}
			BreakStmt | ContinueStmt => void
		}
	}
}

fn lint_expr(e &Expr, match_depth Int, var diags &DiagBag) Void {
	match e.kind {
		MatchExpr(scrut, arms) => {
			if match_depth > 0 {
				diags.lint_err(
					"MSL107",
					e.span.clone(),
					"Nested match obscures control flow; extract a helper or use early returns",
				)
			}
			lint_expr(scrut, match_depth, diags)

			for arm in arms {
				for pat in arm.pats {
					for b in pat.bindings {
						if not b.is_empty() {
							fb := b.view_bytes()[0]
							if fb >= b'A' and fb <= b'Z' {
								diags.lint_err(
									"MSL106",
									pat.span.clone(),
									f"Match arm binding '{b}' starts with uppercase; rename to lowercase",
								)
							}
						}
					}
				}

				lint_stmts(arm.body, match_depth + 1, diags)

				av := arm.value
				if av != null { lint_expr(av, match_depth + 1, diags) }
			}
		}
		Unary(_, o) => lint_expr(o, match_depth, diags)
		Binary(_, l, r) | OrElse(l, r) => {
			lint_expr(l, match_depth, diags)
			lint_expr(r, match_depth, diags)
		}
		Member(o, _) => lint_expr(o, match_depth, diags)
		Index(o, i) => {
			lint_expr(o, match_depth, diags)
			lint_expr(i, match_depth, diags)
		}
		Call(c, _, args) => {
			lint_expr(c, match_depth, diags)
			for a in args { lint_expr(a.value, match_depth, diags) }
		}
		ListLit(items) => {
			for it in items { lint_expr(it, match_depth, diags) }
		}
		FStr(_, exprs) => {
			for sub in exprs { lint_expr(sub, match_depth, diags) }
		}
		IfExpr(c, _, tb, eb) => {
			lint_expr(c, match_depth, diags)
			lint_stmts(tb, match_depth, diags)
			lint_stmts(eb, match_depth, diags)
		}
		Lambda(_, _, body) => lint_stmts(body, match_depth, diags)
		_ => void
	}
}

export fn format_source(src &String) String {
	// Normalizes line endings, trims trailing whitespace, and ensures single trailing
	// newline.
	var w = TextWriter()
	for line in src.replace("\r\n", "\n").lines() {
		w.line(line.trim_end())
	}
	return w.finish()
}

export fn search_symbols(stdlib_dir, query &String) String {
	var w = TextWriter()
	if stdlib_dir.is_empty() { return "stdlib directory not found\n" }

	q := query.lower()
	entries := glob(stdlib_dir, GlobOptions(patterns: ["**/*.ms"])).get_or([])
	var shown = 0

	for ent in entries {
		if ent.path.starts_with("internal/") { continue }

		full := f"{stdlib_dir}/{ent.path}"
		raw := read_file(full).wait()
		if raw.is_error() { continue }

		src := raw.get().decode_utf8() or ""
		var diags = DiagBag()
		m := parse(full, src, diags)

		for d in m.decls {
			nm := decl_export_name(d)
			if nm.is_empty() { continue }

			if q.is_empty() or nm.lower().contains(q) or ent.path.lower().contains(q) {
				w.line(f"@std/{ent.path}: {nm}")
				shown += 1
				if shown >= 50 { return w.finish() }
			}
		}
	}

	if shown == 0 { w.line(f"no symbols matching '{query}'") }
	return w.finish()
}

fn decl_export_name(d &Decl) String {
	return match d.kind {
		Fn(nm, recv, _, _, _, _, _, _, _, _, is_exp, _) => if is_exp {
			if recv.is_empty() { f"fn {nm}" } else { f"fn {recv}.{nm}" }
		} else {
			""
		}
		TypeDef(nm, _, _, is_exp, _, _) => if is_exp { f"type {nm}" } else { "" }
		EnumDef(nm, _, _, is_exp, _) => if is_exp { f"enum {nm}" } else { "" }
		InterfaceDef(nm, _, _, is_exp) => if is_exp { f"interface {nm}" } else { "" }
		ConstDef(nm, _, _, is_exp) => if is_exp { f"const {nm}" } else { "" }
		_ => ""
	}
}
