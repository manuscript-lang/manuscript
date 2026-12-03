# A list method missing its bound asks for the next form's argument

When a list method fails the bound on its element (`sort()` on a type with no `compare`) and the standard library also declares a form with one more parameter, C resolves to that form and reports the missing argument (MS3003, `compare: fn(Plain, Plain) Int`). It does not say the member is unknown.

- `check_bounds.ms` `missing_member_parameter` reads the next form from `receiver_first_params` (`intrinsic_members.ms`) and puts the list's element type in place of the receiver's type parameter.
- A method with no such form (`max`, `sum`) still reports the unmet bound ([unknown member](an-unknown-member-hint-follows-cs-order.md) text).

`clone` follows the same rule (`unmet_clone`): a struct or enum that is or holds a Closeable has no `clone` (plain unknown member); an optional of one reports "clone requires Gate to be Clonable".
