// Grouped-name rewriting for the formatter.
import (
	FTK_BLOCK_CLOSE,
	FTK_BLOCK_OPEN,
	FmtEdit,
	FmtTok,
	fmt_apply_edits,
	fmt_is_close,
	fmt_is_open,
	fmt_slice from "./fmt_text.ms",
	TK_COMMA,
	TK_DOT,
	TK_ENUM,
	TK_EOF,
	TK_EQ,
	TK_EXPORT,
	TK_FN,
	TK_IDENT,
	TK_LBRACKET,
	TK_LPAREN,
	TK_NEWLINE,
	TK_RBRACKET,
	TK_TYPE,
	TK_VAR from "@syntax/token.ms",
)

// --- Grouped names (src/compiler/syntax/format_names.c) ---

GROUP_LIMIT Int := 32

type NameItem {
	names List[Int]
	lo, hi, mod_lo, mod_hi, rest_lo, rest_hi Int
}

fn name_opens(k UInt8) Bool {
	return fmt_is_open(k) or k == FTK_BLOCK_OPEN
}

fn name_closes(k UInt8) Bool {
	return fmt_is_close(k) or k == FTK_BLOCK_CLOSE
}

fn is_type_start(k UInt8) Bool {
	return k == TK_IDENT or k == TK_FN or k == TK_LPAREN
}

fn tok_word_is(text &String, tokens &List[FmtTok], idx Int, word &String) Bool {
	if tokens[idx].kind != TK_IDENT {
		return false
	}
	return fmt_slice(text, tokens[idx].lo.to_int(), tokens[idx].hi.to_int()) == word
}

fn read_name_item(text &String, tokens &List[FmtTok], a, b Int) NameItem? {
	var names = List[Int]()
	var mod_lo = 0
	var mod_hi = 0
	var i = a

	if b >= a + 2 {
		is_var := tokens[a].kind == TK_VAR
		is_mh := (
			(
				tok_word_is(text, tokens, a, "move")
				or tok_word_is(text, tokens, a, "hold")
			)
			and tokens[a + 1].kind == TK_IDENT
			and is_type_start(tokens[a + 2].kind)
		)

		if is_var or is_mh {
			mod_lo = tokens[a].lo.to_int()
			mod_hi = tokens[a].hi.to_int()
			i += 1
		}
	}

	while (
		i <= b and tokens[i].kind == TK_IDENT
		and names.length().to_int_wrapping() < GROUP_LIMIT
	) {
		names.append(i)
		i += 1

		if i < b and tokens[i].kind == TK_COMMA {
			i += 1
			continue
		}

		break
	}

	if (
		names.is_empty() or i > b or not is_type_start(tokens[i].kind)
		or tokens[i - 1].kind == TK_COMMA
	) {
		return null
	}

	return NameItem(
		names, tokens[a].lo.to_int(), tokens[b].hi.to_int(), mod_lo, mod_hi,
		tokens[i].lo.to_int(), tokens[b].hi.to_int()
	)
}

fn name_gap_clean(text &String, from, to Int, is_list Bool) Bool {
	bs := text.view_bytes()
	var commas = 0
	var newlines = 0
	var i = from

	while i < to and i < bs.length().to_int_wrapping() {
		ch := bs[i]

		if ch == 44 {
			commas += 1
		} else if ch == 10 {
			newlines += 1
		} else if ch != 32 and ch != 9 {
			return false
		}

		i += 1
	}

	if is_list {
		return commas == 1
	}

	return commas == 0 and newlines == 1
}

fn name_mergeable(text &String, a, b &NameItem, is_list Bool) Bool {
	if (a.names.length() + b.names.length()).to_int_wrapping() > GROUP_LIMIT {
		return false
	}
	if not name_gap_clean(text, a.hi, b.lo, is_list) {
		return false
	}
	if fmt_slice(text, a.rest_lo, a.rest_hi) != fmt_slice(text, b.rest_lo, b.rest_hi) {
		return false
	}

	return fmt_slice(text, a.mod_lo, a.mod_hi) == fmt_slice(text, b.mod_lo, b.mod_hi)
}

fn emit_name_run(
	text &String, tokens &List[FmtTok], items &List[NameItem], first, last Int,
	var edits &List[FmtEdit]
) Void {
	if last == first {
		return
	}
	if fmt_slice(text, items[first].lo, items[last].hi).contains("/*") {
		return
	}

	var parts = List[String]()

	if items[first].mod_hi > items[first].mod_lo {
		parts.append(fmt_slice(text, items[first].mod_lo, items[first].mod_hi))
		parts.append(" ")
	}

	var any = false
	var k = first

	while k <= last {
		var n = 0

		while n < items[k].names.length().to_int_wrapping() {
			t := tokens[items[k].names[n]]
			if any {
				parts.append(", ")
			}
			parts.append(fmt_slice(text, t.lo.to_int(), t.hi.to_int()))
			any = true
			n += 1
		}

		k += 1
	}

	parts.append(" ")
	parts.append(fmt_slice(text, items[first].rest_lo, items[first].rest_hi))
	edits.append(FmtEdit(items[first].lo, items[last].hi, parts.join("")))
}

fn join_name_items(
	text &String, tokens &List[FmtTok], items &List[NameItem], is_list Bool,
	var edits &List[FmtEdit]
) Void {
	var first = 0
	var k = 1

	while k <= items.length().to_int_wrapping() {
		if (
			k < items.length().to_int_wrapping()
			and name_mergeable(text, items[k - 1], items[k], is_list)
		) {
			k += 1
			continue
		}

		emit_name_run(text, tokens, items, first, k - 1, edits)
		first = k
		k += 1
	}
}

fn join_name_list(
	text &String, tokens &List[FmtTok], open Int, var edits &List[FmtEdit]
) Int {
	var items = List[NameItem]()
	var pending_names = List[Int]()
	var pending_lo = 0
	var depth = 0
	var seg = open + 1
	var i = open + 1
	ntok := tokens.length()

	while i < ntok.to_int_wrapping() {
		k := tokens[i].kind

		if name_opens(k) {
			depth += 1
		} else if name_closes(k) and depth > 0 {
			depth -= 1
		} else if (k == TK_COMMA and depth == 0) or (name_closes(k) and depth == 0) {
			if i > seg {
				a := seg
				b := i - 1

				if a == b and tokens[a].kind == TK_IDENT {
					if pending_names.length().to_int_wrapping() < GROUP_LIMIT {
						if pending_names.is_empty() {
							pending_lo = tokens[a].lo.to_int()
						}
						pending_names.append(a)
					}
				} else {
					item := read_name_item(text, tokens, a, b)

					if item != null and not pending_names.is_empty() {
						if (
							item.mod_hi == item.mod_lo
							and (
								pending_names.length() + item.names.length()
							).to_int_wrapping() <= GROUP_LIMIT
						) {
							var combined = List[Int]()
							var p = 0

							while p < pending_names.length().to_int_wrapping() {
								combined.append(pending_names[p])
								p += 1
							}

							var q = 0

							while q < item.names.length().to_int_wrapping() {
								combined.append(item.names[q])
								q += 1
							}

							items.append(NameItem(
								combined, pending_lo, item.hi, item.mod_lo, item.mod_hi,
								item.rest_lo, item.rest_hi
							))
						}

						pending_names = List[Int]()
					} else {
						pending_names = List[Int]()
						if item != null {
							items.append(item.clone())
						}
					}
				}
			}

			seg = i + 1
			if k != TK_COMMA {
				break
			}
		} else if k == TK_NEWLINE or k == TK_EOF {
			break
		}

		i += 1
	}

	join_name_items(text, tokens, items, true, edits)
	return i
}

fn join_name_block(
	text &String, tokens &List[FmtTok], open Int, payloads Bool,
	var edits &List[FmtEdit]
) Int {
	var items = List[NameItem]()
	var depth = 0
	var seg = open + 1
	var i = open + 1
	ntok := tokens.length()

	while i < ntok.to_int_wrapping() {
		k := tokens[i].kind

		if k == TK_NEWLINE and depth == 0 {
			seg = i + 1
			i += 1
			continue
		}

		if (
			payloads and depth == 0 and i > seg and k == TK_LPAREN and i == seg + 1
			and tokens[seg].kind == TK_IDENT and tokens[i].lo == tokens[seg].hi
		) {
			i = join_name_list(text, tokens, i, edits)
			i += 1
			continue
		}

		if name_opens(k) {
			depth += 1
			i += 1
			continue
		}

		if name_closes(k) and depth > 0 {
			depth -= 1
			i += 1
			continue
		}

		if k == FTK_BLOCK_CLOSE and depth == 0 {
			break
		}

		at_line_end := (
			i + 1 < ntok.to_int_wrapping()
			and (
				tokens[i + 1].kind == TK_NEWLINE
				or tokens[i + 1].kind == FTK_BLOCK_CLOSE
			)
		)

		if depth == 0 and i > seg and at_line_end and not payloads {
			item := read_name_item(text, tokens, seg, i)
			if item != null {
				items.append(item)
			}
		}

		i += 1
	}

	if not payloads {
		join_name_items(text, tokens, items, false, edits)
	}
	return i
}

fn at_stmt_start(tokens &List[FmtTok], i Int) Bool {
	if i == 0 {
		return true
	}

	p := tokens[i - 1].kind
	return (
		p == TK_NEWLINE or p == FTK_BLOCK_OPEN or p == FTK_BLOCK_CLOSE or p == TK_EXPORT
	)
}

fn fn_params_open(tokens &List[FmtTok], i Int) Int? {
	var depth = 0
	var j = i + 1

	while j < tokens.length().to_int_wrapping() {
		k := tokens[j].kind

		if k == TK_LBRACKET {
			depth += 1
		} else if k == TK_RBRACKET and depth > 0 {
			depth -= 1
		} else if depth == 0 and k == TK_LPAREN {
			return j
		} else if depth == 0 and k != TK_IDENT and k != TK_DOT and k != TK_VAR {
			return null
		}

		j += 1
	}

	return null
}

fn type_body_open(tokens &List[FmtTok], i Int) Int? {
	var depth = 0
	var j = i + 1

	while j < tokens.length().to_int_wrapping() {
		k := tokens[j].kind
		if k == FTK_BLOCK_OPEN and depth == 0 {
			return j
		}

		if k == TK_LBRACKET {
			depth += 1
		} else if k == TK_RBRACKET and depth > 0 {
			depth -= 1
		} else if k == TK_NEWLINE or k == TK_EOF or k == TK_EQ {
			return null
		}

		j += 1
	}

	return null
}

export fn fmt_group_names(text &String, tokens &List[FmtTok]) String? {
	var edits = List[FmtEdit]()
	var i = 0

	while i < tokens.length().to_int_wrapping() {
		k := tokens[i].kind

		if k == TK_FN {
			open := fn_params_open(tokens, i)
			if open != null {
				void join_name_list(text, tokens, open, edits)
			}
		} else if (k == TK_TYPE or k == TK_ENUM) and at_stmt_start(tokens, i) {
			open := type_body_open(tokens, i)
			if open != null {
				void join_name_block(text, tokens, open, k == TK_ENUM, edits)
			}
		}

		i += 1
	}

	if edits.is_empty() {
		return null
	}

	return fmt_apply_edits(text, edits)
}
