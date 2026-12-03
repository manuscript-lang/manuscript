# A match on an unknown name reads no names in its arms

C resolves names in its own pass, which skips the arms of a `match` whose scrutinee is a call of an unknown name or an unknown name: the arms cannot be understood, so their unknown bindings are not reported again. `check_match` checks the arms for their types and drops the "unknown binding" diagnostics they add. `self` is a known name everywhere (C's `always_known`): outside a method `report_unknown_binding` says nothing and the use reports its own error.
