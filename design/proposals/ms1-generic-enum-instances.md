# ms1 generic enum instances

* Status: **Proposed** (stage 1 implemented; 2026-12-03, checked at `a074dc8a`); skeptical review: revise-then-approve (evidence holds; consumers, base-enum leakage, recursion order and stage scope added)
* Authors: Claude
* Implementation: not yet implemented
* Direction: "Take generic enum arguments, at the root" (owner, via coordinator, 2026-12-03)

## Summary

- Problem: ms1 gives a generic enum one type, so `Opt[String]` and `Opt[Int]` are the same type and a payload `T` means nothing.
- Change: an enum with type parameters gets one instance per argument list, as a generic struct already does.
- Decision requested: approve the shared-mechanism design (no new pass, one new cache).

## Motivation

C `ms check` rejects the program below. ms1 accepts it (`ms1 check --only types`), so the payload is read at the wrong type.

```ms
enum Opt[T] {
	Has(v T)
	None
}

fn show(o &Opt[String]) Int {
	return match o {
		Opt.Has(v) => v.length()
		Opt.None => 0
	}
}

fn main() Int {
	return show(Opt.Has(3))
}
```

C: `expected Opt[String], found Opt[Int] (in argument 'o' of show)`.

Fixtures that fail for this reason (all in `tests/selfhost-baseline.txt`):
- `diagnostics/types/generic-case-cannot-infer`: `Opt.None` with nothing fixing `T` must report MS3080.
- `diagnostics/types/testdiagnosticsstatecauseandfix-33` and `ms3000-pattern-belongs-to-a-different-alternative-qualify`: `Choice[String].Found(v)` against a `Choice[Int]`.
- `lang/generics/generic-case-infers-type-arguments` passes today only because every payload resolves to `Int`; it is the regression guard.

## Detailed design

Reuse the struct mechanism: `instantiate_struct` (`tools/ms1/hir/src/check_expr.ms`) with `cx.mono_structs`, `HirStruct.generic_base` and `type_args`.

- **Declaration.** `HirEnum` gains `generic_base UInt32?` and `type_args List[UInt32]`. The checker records each enum's declaring AST node and module (`enum_decl_nodes`, `enum_mod_ids`), like `struct_decl_nodes`.
- **Base enum.** A generic enum's own entry keeps its payload types as written (`T` unresolved) and is never a value's type once instantiated. A non-generic enum is unchanged.
- **Instance.** `instantiate_enum(cx, base_eid, targs)` reads `enum_decl_nodes[base]`, binds the type parameters in `cx.type_subst`, and calls `populate_enum_cases` for a new `HirEnum` named `<base>__M<targs_key>`. A cache `cx.mono_enums` keyed `base__targs_key` makes equal arguments one type, so type equality stays an id comparison.
- **Type use.** In `resolve_type_node`, a type reference with arguments to an enum calls `instantiate_enum`, beside the struct branch. Missing arguments, or an arity mismatch, report as for structs.
- **Case construction.** `Opt.Has(3)`, `Opt.None`, `Opt[Int].None`:
  1. `Opt[Int].X` names the instance.
  2. Otherwise the expected type, when it is an instance of the same base, names it.
  3. Otherwise each payload's written type is matched with the argument's type (`infer_type_bindings`, already used for calls and receiver patterns).
  4. A parameter still unbound reports MS3080 `cannot infer the type arguments of Opt for this case; annotate the binding or write them, e.g. Opt[Int].None` at the case. The constructed node gets `TY_ERROR`.
- **Patterns.** `Choice[String].Found(v)` is parsed (`parse_single_pattern` reads `[` type arguments after the first name) and names an instance. If it differs from the scrutinee's instance, MS3000 `pattern belongs to a different alternative; qualify arms with the matched type, Choice.<case>`. An unqualified `Choice.Found(v)` binds `v` at the scrutinee instance's payload type.
- **Calls.** `infer_generic_fn_call` already binds `T` through `infer_type_bindings`. Once a parameter `Opt[T]` is an instance with `type_args`, binding follows `generic_base`/`type_args` exactly as for structs. The workaround that silences unbound-parameter reports (`check_expr.ms`, "generic enum arguments bind nothing yet") is deleted.
- **Bookkeeping.** `instantiate_enum` mirrors `instantiate_struct`: it writes `mono_enums` before populating cases, saves and restores `cx.type_subst` and `cx.scope_mod`, and appends to the parallel lists (`enum_decl_nodes`, `enum_mod_ids`). `check_generic.ms` (which pre-instantiates structs) does the same for enums. `check_finite.ms` marks a non-finite generic enum in an `unbounded_enums` set, like `unbounded_structs`; such an enum stays uninstantiated.
- **Base enum.** A bare `Opt` (no arguments) in a signature reports the existing arity error; the base id is never a value's type. Emitters, `shape.ms` and the ownership pass skip an enum with `type_params` and no `type_args`.
- **Methods.** Method lookup (`check_project.ms`, `check_state.ms`, `check_methods.ms`) resolves an instance through `generic_base` to the base's methods and substitutes the parameters, as for struct instances.
- **Consumers.** Each reads `enums[enum_idx(ty)]` and gets a populated instance: `check_exhaust.ms`, `check_state.ms`, `resolve_diag.ms`, `own/src/check.ms` (Copy versus move), `emit/shape.ms`, `emit_llvm.ms`, `emit_cl/*`, `mir/boxing.ms`, `mir/lower.ms`, `opt/forward.ms`, `tooling/map_ownership.ms`, `lsp/completion.ms`. Stage 1 audits each with `grep -rn "enum_idx\|enums\[" compiler` and fixes any that assumes one entry per declaration.
- **Diagnostics.** `type_show` prints an instance as `Opt[String]` using `generic_base` and `type_args`, as it does for struct instances.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `tools/ms1/hir/src/hir.ms` | `HirEnum.generic_base`, `type_args` | `hir_test.ms` |
| `tools/ms1/hir/src/check_state.ms`, `check_project.ms`, `check_decl.ms` | record enum decl nodes; `mono_enums` | `hir_test.ms` |
| `tools/ms1/hir/src/check_expr.ms` | `instantiate_enum`, case inference, MS3080, MS3000 | the three fixtures above |
| `tools/ms1/syntax/src/parser.ms` | type arguments in a pattern | `parser_test.ms` |
| `tools/ms1/hir/src/type_show.ms`, `check_methods.ms`, `check_finite.ms`, `check_generic.ms` | print instance; methods; unbounded enums; pre-instantiate | `hir_test.ms` |
| backends, `own`, `mir`, `lsp` | skip base enums; audit | selfhost gate |

## Alternatives considered

- **Do nothing.** Keeps the false accept above and three baseline fixtures red; generic code over enums cannot be checked.
- **Check each case's payload against the written type only.** Catches `Opt.Has(3)` for a `Opt[String]` parameter but leaves `Opt[Int]` and `Opt[String]` the same type, so `==` on types, coercion and overload checks are still wrong. Rejected: it is a special case, not a type.
- **A type-argument side table on every value.** A new representation for one kind of type; instances reuse the existing one.

## Stages

1. `instantiate_enum`, type resolution, methods, `type_show`, consumer audit: instances exist and the false accept above is rejected. Gate: `generic-case-infers-type-arguments` still passes.
2. Case inference and MS3080. Gate: `generic-case-cannot-infer` passes.
3. Patterns with type arguments and MS3000. Gate: the two pattern fixtures pass.
4. Delete the unbound-parameter workaround.

Stage 1 alone fixes the false accept; stages 2 to 4 each turn one baseline fixture green. Each lands in its own PR; the proposal ships in the first.
