// Structural rewrites for the Manuscript formatter:
// compound assignment compaction, redundant T!Error removal, block normalization,
// grouped names, and import grouping/sorting/wrapping.
import (
	FMT_WIDTH,
	FTK_BLOCK_CLOSE,
	FTK_BLOCK_OPEN,
	FmtEdit,
	FmtTok,
	INDENT_STEP,
	fmt_apply_edits,
	fmt_chars,
	fmt_indent_of,
	fmt_is_blank,
	fmt_is_close,
	fmt_is_open,
	fmt_is_string_kind,
	fmt_slice,
	fmt_spaces,
	fmt_split_lines,
	fmt_trim_end_ws,
	fmt_trim_start_spaces from "./fmt_text.ms",
	AST_NONE,
	Ast,
	BOP_ADD,
	BOP_DIV,
	BOP_MOD,
	BOP_MUL,
	BOP_SUB,
	NK_ASSIGN,
	NK_ASSIGN_TARGET,
	NK_BINARY,
	NK_IDENT,
	NK_INDEX,
	NK_INT_LIT,
	NK_MEMBER,
	NK_STR_LIT,
	NK_TYPE_REF from "@syntax/ast.ms",
	TK_DOT,
	TK_ELLIPSIS,
	TK_ELSE,
	TK_EOF,
	TK_IDENT,
	TK_IMPORT,
	TK_LPAREN,
	TK_NEWLINE from "@syntax/token.ms",
)

// --- Compaction (src/compiler/syntax/format_compact.c) ---

fn binary_op_symbol(op UInt32) String? {
	if op == BOP_ADD { return "+" }
	if op == BOP_SUB { return "-" }
	if op == BOP_MUL { return "*" }
	if op == BOP_DIV { return "/" }
	if op == BOP_MOD { return "%" }

	return null
}

fn is_plain_index_expr(ast &Ast, id UInt32) Bool {
	tag := ast.tag(id)
	if tag == NK_IDENT or tag == NK_INT_LIT or tag == NK_STR_LIT {
		return true
	}
	if tag == NK_MEMBER {
		return is_plain_index_expr(ast, ast.lhs(id))
	}

	return false
}

fn squeeze_spaces(s &String) String {
	bs := s.view_bytes()
	var parts = List[String]()
	var seg = 0
	var i = 0
	n := bs.length()

	while i < n.to_int_wrapping() {
		b := bs[i]

		if b == 32 or b == 9 or b == 10 or b == 13 {
			if i > seg {
				parts.append(fmt_slice(s, seg, i))
			}
			seg = i + 1
		}

		i += 1
	}

	if seg < n.to_int_wrapping() {
		parts.append(fmt_slice(s, seg, n.to_int_wrapping()))
	}
	return parts.join("")
}

fn valid_utf8_boundary(src &String, offset Int) Bool {
	bs := src.view_bytes()
	n := bs.length()
	if offset < 0 or offset > n.to_int_wrapping() {
		return false
	}
	if offset == n.to_int_wrapping() {
		return true
	}

	b := bs[offset].to_int()
	return b < 0x80 or b >= 0xC0
}

export fn fmt_compact(ast &Ast, src &String) String? {
	var edits = List[FmtEdit]()
	n := ast.tags.length()
	var i = 1

	while i < n.to_int_wrapping() {
		id := i.to_uint32() or 0
		tag := ast.tag(id)

		if tag == NK_ASSIGN or tag == NK_ASSIGN_TARGET {
			if tag == NK_ASSIGN_TARGET {
				tgt := ast.lhs(id)

				if ast.tag(tgt) == NK_INDEX {
					if (
						not is_plain_index_expr(ast, ast.lhs(tgt))
						or not is_plain_index_expr(ast, ast.rhs(tgt))
					) {
						i += 1
						continue
					}
				}
			}

			rhs := ast.rhs(id)

			if rhs != AST_NONE and ast.tag(rhs) == NK_BINARY {
				sym := binary_op_symbol(ast.lhs(rhs))

				if sym != null {
					right := ast.extra[ast.rhs(rhs).to_int() + 1]
					from := ast.span(id).start.to_int()
					to := ast.span(right).start.to_int()

					if (
						from < to and valid_utf8_boundary(src, from)
						and valid_utf8_boundary(src, to)
					) {
						head := fmt_slice(src, from, to)
						eq := head.index_of("=")

						if (
							eq != null and not head.contains("//")
							and not head.contains("/*")
						) {
							target := fmt_trim_end_ws(
								fmt_slice(
									head, 0, eq.to_int_wrapping()
								)
							)

							if not target.is_empty() {
								squeezed := squeeze_spaces(head)
								expected := f"{target}={target}{sym}"
								if squeezed == expected {
									edits.append(FmtEdit(from, to, f"{target} {sym}= "))
								}
							}
						}
					}
				}
			}
		}

		i += 1
	}

	if edits.is_empty() {
		return null
	}

	return fmt_apply_edits(src, edits)
}

// --- Redundant T!Error removal (src/compiler/syntax/format_syntax.c:77-92) ---

export fn fmt_drop_default_error(ast &Ast, src &String) String? {
	var edits = List[FmtEdit]()
	n := ast.tags.length()
	var i = 1

	while i < n.to_int_wrapping() {
		id := i.to_uint32() or 0

		if ast.tag(id) == NK_TYPE_REF and ast.lhs(id) == 0 {
			ex := ast.rhs(id).to_int()

			if ex + 2 < ast.extra.length().to_int_wrapping() and ast.extra[ex] == 3 {
				var err_ty = ast.extra[ex + 2]

				while (
					err_ty != AST_NONE and ast.tag(err_ty) == NK_TYPE_REF
					and ast.lhs(err_ty) == 0
				) {
					eex := ast.rhs(err_ty).to_int()

					if (
						eex + 1 < ast.extra.length().to_int_wrapping()
						and ast.extra[eex] == 2
					) {
						err_ty = ast.extra[eex + 1]
					} else {
						break
					}
				}

				if err_ty != AST_NONE and ast.tag(err_ty) == NK_TYPE_REF {
					name_id := ast.lhs(err_ty)

					if name_id != 0 and ast.strings.get(name_id) == "Error" {
						eex := ast.rhs(err_ty).to_int()
						has_args := (
							eex + 1 < ast.extra.length().to_int_wrapping()
							and ast.extra[eex + 1] != 0
						)

						if not has_args {
							sp := ast.span(err_ty)
							lo := sp.start.to_int()
							if fmt_slice(src, lo, lo + 5) == "Error" {
								edits.append(FmtEdit(lo, lo + 5, ""))
							}
						}
					}
				}
			}
		}

		i += 1
	}

	if edits.is_empty() {
		return null
	}

	return fmt_apply_edits(src, edits)
}

// --- Block normalization (src/compiler/syntax/format_blocks.c) ---

type BlockEdge {
	open, close, chain Int
}

fn pair_blocks(tokens &List[FmtTok]) List[BlockEdge]? {
	var edges = List[BlockEdge]()
	var stack = List[Int]()
	var is_blk = List[Bool]()
	var pending = -1
	var pending_depth = 0
	var i = 0
	n := tokens.length()

	while i < n.to_int_wrapping() {
		k := tokens[i].kind

		if k == FTK_BLOCK_OPEN {
			var chain = edges.length()

			if pending >= 0 and pending_depth == stack.length().to_int_wrapping() {
				chain = edges[pending].chain.to_uint64_wrapping()
				pending = -1
			}

			stack.append(edges.length().to_int_wrapping())
			is_blk.append(true)
			edges.append(BlockEdge(i, 0, chain.to_int_wrapping()))
		} else if fmt_is_open(k) {
			stack.append(i)
			is_blk.append(false)
		} else if k == FTK_BLOCK_CLOSE {
			if stack.is_empty() or not is_blk[is_blk.length() - 1] {
				return null
			}

			edge := stack[stack.length() - 1]
			stack.pop()
			is_blk.pop()
			edges[edge.to_uint64_wrapping()] = BlockEdge(
				edges[edge].open, i, edges[edge].chain
			)

			if i + 1 < n.to_int_wrapping() and tokens[i + 1].kind == TK_ELSE {
				pending = edge
				pending_depth = stack.length().to_int_wrapping()
			}
		} else if fmt_is_close(k) {
			if stack.is_empty() or is_blk[is_blk.length() - 1] {
				return null
			}

			stack.pop()
			is_blk.pop()
		}

		i += 1
	}

	if not stack.is_empty() {
		return null
	}

	return edges
}

fn split_blocks(text &String, tokens &List[FmtTok], edges &List[BlockEdge]) String? {
	n := edges.length()
	var chain_multi = List[Bool]()
	var c = 0

	while c <= n.to_int_wrapping() {
		chain_multi.append(false)
		c += 1
	}

	var e = 0

	while e < n.to_int_wrapping() {
		edge := edges[e]
		if tokens[edge.open].line != tokens[edge.close].line {
			chain_multi[edge.chain.to_uint64_wrapping()] = true
		}
		e += 1
	}

	bs := text.view_bytes()
	var parts = List[String]()
	var copied = 0
	var changed = false
	var idx = 0

	while idx < n.to_int_wrapping() {
		edge := edges[idx]

		if not chain_multi[edge.chain] {
			idx += 1
			continue
		}

		open := tokens[edge.open]
		close := tokens[edge.close]
		after := edge.open + 1
		nonempty := edge.close != after
		is_ellipsis := (
			nonempty and tokens[after].kind == TK_ELLIPSIS and edge.close == after + 1
		)

		if (
			nonempty and tokens[after].kind != TK_NEWLINE
			and tokens[after].line == open.line and not is_ellipsis
		) {
			ohi := open.hi.to_int()

			if ohi >= copied {
				parts.append(fmt_slice(text, copied, ohi))
				parts.append("\n")
				copied = ohi
				changed = true
			}
		}

		before := edge.close - 1

		if (
			nonempty and tokens[before].kind != TK_NEWLINE
			and tokens[before].end_line == close.line and not is_ellipsis
		) {
			clo := close.lo.to_int()
			var cut = clo
			while cut > copied and bs[cut - 1] == 32 {
				cut -= 1
			}

			if cut >= copied {
				parts.append(fmt_slice(text, copied, cut))
				parts.append("\n")
				copied = clo
				changed = true
			}
		}

		idx += 1
	}

	if not changed {
		return null
	}

	parts.append(fmt_slice(text, copied, bs.length().to_int_wrapping()))
	return parts.join("")
}

fn reindent_blocks(text &String, tokens &List[FmtTok]) String? {
	lines := fmt_split_lines(text)
	nlines := lines.length()
	var want = List[Int]()
	var known = List[Bool]()
	var shift = List[Int]()
	var z = 0

	while z < (nlines + 2).to_int_wrapping() {
		want.append(0)
		known.append(false)
		shift.append(0)
		z += 1
	}

	var stack = List[Int]()
	var blocks = List[Int]()
	var stmts = List[Int]()
	var stmt_line = 0
	var last_line = 0
	var i = 0

	while i < tokens.length().to_int_wrapping() {
		t := tokens[i]
		k := t.kind

		if k == TK_NEWLINE or k == TK_EOF {
			i += 1
			continue
		}

		line := t.line.to_int()
		first := line != last_line
		last_line = line

		at_block := stack.is_empty() or stack[stack.length() - 1] == 1

		if first and line >= 1 and line <= nlines.to_int_wrapping() {
			orig := fmt_indent_of(lines[line - 1])
			continues := k == TK_DOT

			if at_block and not continues {
				var base = 0

				if not blocks.is_empty() {
					opener := blocks[blocks.length() - 1]
					base = if known[opener] {
						want[opener]
					} else {
						fmt_indent_of(lines[opener - 1])
					}
					if k != FTK_BLOCK_CLOSE {
						base += INDENT_STEP
					}
				}

				want[line.to_uint64_wrapping()] = base
				known[line.to_uint64_wrapping()] = true
				stmt_line = line
			} else {
				s := if stmt_line == 0 { line } else { stmt_line }
				s_orig := fmt_indent_of(lines[s - 1])
				s_want := if known[s] { want[s] } else { s_orig }
				var base = orig + (s_want - s_orig)
				if continues and at_block {
					base = s_want + INDENT_STEP
				}
				want[line.to_uint64_wrapping()] = if base < 0 { 0 } else { base }
				known[line.to_uint64_wrapping()] = true
			}
		}

		if k == FTK_BLOCK_OPEN {
			stack.append(1)
			blocks.append(line)
			stmts.append(stmt_line)
			stmt_line = 0
		} else if fmt_is_open(k) {
			stack.append(0)
		} else if k == FTK_BLOCK_CLOSE {
			if not stack.is_empty() { stack.pop() }
			if not blocks.is_empty() { blocks.pop() }

			if not stmts.is_empty() {
				stmt_line = stmts[stmts.length() - 1]
				stmts.pop()
			}
		} else if fmt_is_close(k) and not stack.is_empty() {
			stack.pop()
		}

		i += 1
	}

	var next_shift = 0
	var have_shift = false
	var ln = nlines

	while ln >= 1 {
		if known[ln] {
			next_shift = want[ln] - fmt_indent_of(lines[ln - 1])
			have_shift = true
			shift[ln] = next_shift
		} else if not fmt_is_blank(lines[ln - 1]) and have_shift {
			shift[ln] = next_shift
		}

		ln -= 1
	}

	var changed = false
	var out = List[String]()
	var row = 1

	while row <= nlines.to_int_wrapping() {
		content := lines[row - 1]

		if fmt_is_blank(content) or shift[row] == 0 {
			out.append(content.clone())
		} else {
			ind := fmt_indent_of(content) + shift[row]
			nind := if ind < 0 { 0 } else { ind }
			out.append(fmt_spaces(nind) + fmt_trim_start_spaces(content))
			changed = true
		}

		row += 1
	}

	if not changed {
		return null
	}

	return out.join("\n")
}

export fn fmt_normalize_blocks(text &String, tokens &List[FmtTok]) String? {
	edges := pair_blocks(tokens)

	if edges != null {
		split := split_blocks(text, tokens, edges)
		if split != null {
			return split
		}
	}

	return reindent_blocks(text, tokens)
}

// --- Imports (src/compiler/syntax/format_import.c) ---

export fn fmt_import_section(path &String) Int {
	if path.starts_with("\"@std/internal/") {
		return 1
	}
	if path.starts_with("\"@std/") {
		return 0
	}

	return 2
}

type ImportClause {
	names List[String]
	path String
}

type ImportStmt {
	lo, hi Int
	clauses List[ImportClause]
	commented Bool
}

fn sort_and_dedup_strings(items &List[String]) List[String] {
	arr := items.sorted()
	var out = List[String]()
	var m = 0

	while m < arr.length().to_int_wrapping() {
		if out.is_empty() or out[out.length() - 1] != arr[m] {
			out.append(arr[m].clone())
		}
		m += 1
	}

	return out
}

fn render_merged_imports(merged &List[ImportClause]) String {
	count := merged.length()
	if count == 0 {
		return ""
	}

	if count == 1 {
		names := merged[0].names
		path := merged[0].path
		joined := names.join(", ")
		flat := f"import {joined} from {path}"
		if fmt_chars(flat) <= FMT_WIDTH {
			return flat
		}

		var out = List[String]()
		out.append("import (\n")

		var i = 0

		while i < names.length().to_int_wrapping() {
			out.append(f"    {names[i]},\n")
			i += 1
		}

		out.append(f") from {path}")
		return out.join("")
	}

	var out = List[String]()
	out.append("import (\n")

	var k = 0

	while k < count.to_int_wrapping() {
		names := merged[k].names
		path := merged[k].path
		joined := names.join(", ")
		flat := f"    {joined} from {path},"

		if fmt_chars(flat) <= FMT_WIDTH {
			out.append(flat)
			out.append("\n")
		} else {
			var i = 0

			while i < names.length().to_int_wrapping() {
				if i + 1 == names.length().to_int_wrapping() {
					out.append(f"    {names[i]} from {path},\n")
				} else {
					out.append(f"    {names[i]},\n")
				}

				i += 1
			}
		}

		k += 1
	}

	out.append(")")
	return out.join("")
}

fn read_import_stmt(src &String, tokens &List[FmtTok], first, end Int) ImportStmt {
	lo := tokens[first].lo.to_int()
	hi := tokens[end - 1].hi.to_int()
	var names = List[String]()
	var clauses = List[ImportClause]()
	var at = first + 1

	while at < end {
		t := tokens[at]
		txt := fmt_slice(src, t.lo.to_int(), t.hi.to_int())
		clause_end := (
			t.kind == TK_IDENT and txt == "from"
			and at + 1 < tokens.length().to_int_wrapping()
			and fmt_is_string_kind(tokens[at + 1].kind)
		)

		if clause_end {
			p := fmt_slice(src, tokens[at + 1].lo.to_int(), tokens[at + 1].hi.to_int())
			clauses.append(ImportClause(names, p))
			names = List[String]()
			at += 2
			continue
		}

		if (
			t.kind == TK_IDENT
			and at + 2 < end
			and tokens[at + 1].kind == TK_IDENT
			and fmt_slice(
				src, tokens[at + 1].lo.to_int(), tokens[at + 1].hi.to_int()
			) == "as"
		) {
			local := fmt_slice(
				src, tokens[at + 2].lo.to_int(), tokens[at + 2].hi.to_int()
			)
			names.append(f"{txt} as {local}")
			at += 3
			continue
		}

		if t.kind == TK_IDENT {
			names.append(txt)
		}
		at += 1
	}

	commented := fmt_slice(src, lo, hi).contains("//")
	return ImportStmt(lo, hi, clauses, commented)
}

fn clause_compare(a, b &ImportClause) Int {
	by_section := fmt_import_section(a.path).compare(fmt_import_section(b.path))
	if by_section != 0 { return by_section }

	return a.path.compare(b.path)
}

fn render_import_run(stmts &List[ImportStmt], from, to Int) String {
	var paths = List[String]()
	var by_path = Map[String, List[String]]()
	var s = from

	while s < to {
		var c = 0

		while c < stmts[s].clauses.length().to_int_wrapping() {
			cl := stmts[s].clauses[c]
			existing := by_path.get(cl.path)
			var list = List[String]()

			if existing != null {
				var e = 0

				while e < existing.length().to_int_wrapping() {
					list.append(existing[e].clone())
					e += 1
				}
			} else {
				paths.append(cl.path.clone())
			}

			var n = 0

			while n < cl.names.length().to_int_wrapping() {
				list.append(cl.names[n].clone())
				n += 1
			}

			by_path[cl.path.clone()] = list
			c += 1
		}

		s += 1
	}

	var merged = List[ImportClause]()
	var p = 0

	while p < paths.length().to_int_wrapping() {
		path := paths[p]
		raw := by_path.get(path) or List[String]()
		merged.append(ImportClause(sort_and_dedup_strings(raw), path.clone()))
		p += 1
	}

	// Sort merged clauses by (section, path)
	merged.sort(clause_compare)
	return render_merged_imports(merged)
}

fn import_gap_blank(src &String, lo, hi Int) Bool {
	bs := src.view_bytes()
	var i = lo

	while i < hi and i < bs.length().to_int_wrapping() {
		b := bs[i]
		if b != 32 and b != 9 and b != 10 and b != 13 {
			return false
		}

		i += 1
	}

	return true
}

export fn fmt_group_imports(src &String, tokens &List[FmtTok]) String? {
	var stmts = List[ImportStmt]()
	var i = 0
	ntok := tokens.length()

	while i < ntok.to_int_wrapping() {
		if tokens[i].kind != TK_IMPORT {
			i += 1
			continue
		}

		var end = i + 1
		while (
			end < ntok.to_int_wrapping() and tokens[end].kind != TK_NEWLINE
			and tokens[end].kind != TK_EOF
		) {
			end += 1
		}
		stmts.append(read_import_stmt(src, tokens, i, end))
		i = end
	}

	if stmts.is_empty() {
		return null
	}

	var parts = List[String]()
	var copied = 0
	var changed = false
	var k = 0

	while k < stmts.length().to_int_wrapping() {
		first := k
		var run = first + 1
		while (
			run < stmts.length().to_int_wrapping()
			and import_gap_blank(src, stmts[run - 1].hi, stmts[run].lo)
		) {
			run += 1
		}
		k = run

		var commented = false
		var s = first

		while s < run {
			if stmts[s].commented {
				commented = true
			}
			s += 1
		}

		if commented {
			continue
		}

		start := stmts[first].lo
		end := stmts[run - 1].hi
		rendered := render_import_run(stmts, first, run)

		if fmt_slice(src, start, end) != rendered {
			parts.append(fmt_slice(src, copied, start))
			parts.append(rendered)
			copied = end
			changed = true
		}
	}

	if not changed {
		return null
	}

	parts.append(fmt_slice(src, copied, src.length().to_int_wrapping()))
	return parts.join("")
}

export fn fmt_wrap_import(parts &List[FmtTok], flat, src &String) String? {
	n := parts.length()
	if (
		n < 2 or parts[0].kind != TK_IMPORT or parts[1].kind == TK_LPAREN
		or fmt_chars(flat) <= FMT_WIDTH
	) {
		return null
	}

	var path = 0
	while path < n.to_int_wrapping() and not fmt_is_string_kind(parts[path].kind) {
		path += 1
	}
	if path == n.to_int_wrapping() or path == 0 {
		return null
	}

	from := path - 1
	if (
		from == 0
		or fmt_slice(src, parts[from].lo.to_int(), parts[from].hi.to_int()) != "from"
		or from + 1 >= n.to_int_wrapping()
	) {
		return null
	}

	indent := parts[0].col.to_int() - 1
	var out = List[String]()
	out.append(fmt_spaces(indent))
	out.append("import (\n")

	var i = 1

	while i < from {
		if parts[i].kind == TK_IDENT {
			out.append(fmt_spaces(indent + 4))
			out.append(fmt_slice(src, parts[i].lo.to_int(), parts[i].hi.to_int()))
			out.append(",\n")
		}

		i += 1
	}

	out.append(fmt_spaces(indent))
	out.append(") from ")
	out.append(fmt_slice(src, parts[from + 1].lo.to_int(), parts[from + 1].hi.to_int()))
	return out.join("")
}
