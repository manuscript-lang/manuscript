# src/compiler/hir

Polymorphic typed Place-CFG intermediate representation (`hir.h`). Lowered once per checked function body from `syntax` + `check` (`MsFacts`), with no monomorphization. Allowed includes: see `src/layers.txt`.

- `hir.h`: Place-CFG data structures (`HirPlace`, `HirOperand`, `HirRvalue`, `HirStmt`, `HirTerm`, `HirFunc`, `HirProgram`).
- `hir_build.c`: AST + `MsFacts` to polymorphic Place-CFG builder (`ms_hir_build_program`, `ms_hir_attach`).
- `hir_own.c`: single CFG backward liveness, forward 2-bit move-state lattice, drop-flag allocation, and direct drop elaboration (`ms_hir_own_program`).
- `hir_verify.c`: CFG/place/local structural verifier (`ms_hir_verify_program`) and text printer (`ms_hir_print_func`).
