# A Data bound walks a type for what cannot be sent

`check_data.mn` ports C's `data_walk`: a type is Data unless a part of it is a function, a resource (`needs_close`), a Set or a Map whose key is not a String, Never, or an unbounded type variable. A struct or enum is walked field by field (the message names the first blocking field path); a type with its own `to_json` is Data.

- Call-site bounds (`report_unmet_type_bounds`) use it through `satisfies(.., "Data")`.
- Not ported: opaque and native-handle blockers (the HIR does not record them), the interface-value blocker (a bounded type parameter's stand-in is its interface), and checking a used generic's body once with its type variable (`data-unbounded`): ms1 checks only instances, plus the stand-in for unused generics.
