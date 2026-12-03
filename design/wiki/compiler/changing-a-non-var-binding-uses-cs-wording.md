# Changing a non-var binding uses C's wording

A change through a binding that is not `var` (a field assignment, an index
assignment, a mutating method call) reports at the root name, quoting the whole
written place (`report_immutable_change`, from the module text kept in
`Checker.sources`):

- a parameter: `cannot change `p.count`: parameter `p` is not declared var; write
  `var p <Type>` in the signature`, with the fix `var ` before the parameter;
- a receiver: `...this method does not change its receiver; write `fn var`...`,
  with the fix `var ` after `fn `;
- a `:=` local or loop variable (MS3060): `...`x` is an immutable binding,
  immutable including its contents; declare it `var x` to change it`, with the
  fix of the declaration.

A binding whose type is already an error reports nothing. Borrow-based "cannot
change ... while ... borrows it" messages belong to the ownership pass.
