# A literal takes the type it is written for

`m Map[String, Int?] := {"a": 1, "b": null}` is a `Map[String, Int?]`: a map
literal given a map type checks its keys and values against that type's parts
(`check_map_lit`, called from `check_expr_expected`), as a list literal does.
Without a written type the literal takes the types of its first entry.
