# Generic bodies are checked where nothing calls them

C reports a mistake in a generic function or record whether or not the program uses it. ms1 checks a generic only where it is instantiated, so `check` used to stay silent about an unused one.

- `check_project_hir_opts` now specialises every generic of each non-stdlib module once after the reachable code is checked (`specialise_unused_generics`), and keeps what that reports. A tooling `focus` still specialises one module and drops its diagnostics.
- Each type parameter stands for the first primitive of its bound, else the first interface bound (its members are what the body may use), else a type variable with no members.
- A record's field default may name the fields before it. `instantiate_struct` checks defaults in a scope of its own and leaves one that reads a field to the call, as a declared record does.
- A method names the receiver's arguments its own way: `fn Box[U].get` binds `U` to the first argument, and `fn Box[Int].get` serves only a `Box[Int]`.
- Known gap: stdlib methods declared on built-in receivers (`List.to_set`) do not resolve at call sites yet, so a generic body that calls one reports it (`testnativemethodretainsgenericreceiverbounds-2`).
