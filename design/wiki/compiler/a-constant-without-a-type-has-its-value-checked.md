# A constant without a written type has its value checked

`check_const_values` checks the value of `X := nope` as well as typed constants, so an unknown name in it is reported where the constant is declared. A constant the walker already rejected (MS3070) is not checked further, as in C. A reference to a non-integer constant inlines its value; that inline drops its diagnostics, because the declaration reports them once.
