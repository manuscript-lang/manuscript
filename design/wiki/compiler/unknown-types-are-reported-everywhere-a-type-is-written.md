# Unknown types are reported wherever a type is written

C reports an unknown type in every written type. ms1 reports it for:

- the error type of `T!E` (`check_type_node_unknowns` descends into both halves);
- generic function signatures: the function's own type parameters are known names while the signature is checked (`check_signature_unknowns`), so only a real unknown is reported;
- lambda parameter and result annotations.
