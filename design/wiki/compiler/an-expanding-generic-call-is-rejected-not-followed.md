# An expanding generic call is rejected, not followed

`grow[T]` calling `grow[List[T]]` would make instances for ever, and the type
tables hold only 2,500 lists before their ids reach the maps' (a crash, not a
diagnostic). `instantiate_method` walks the instances that asked for this one
(`mono_parent`, from `active_fn`); if one is an instance of the same generic with
other type arguments it reports MS3040 at the call (`call_span`, set by the
callers that know it) and does not instantiate. Cycles through several generic
functions are caught by the same walk.
