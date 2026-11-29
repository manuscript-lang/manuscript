[Wiki](../index.md) › [Language](index.md)

# Mutable data uses explicit copying

Decision (owner): ordinary `type` fields and collections are mutable. The owner rejected immutable replacement APIs and instance freezing in favor of explicit duplication via `.clone()`. `:=` binds immutably and `var` binds mutably; do not manufacture copies of sockets, files, locks, or other native service handles.

Apply when: changing fields, collection updates, copies, or equality.
Evidence: [named types](../../../documentation/core-language/types/named-types.md#mutation-and-cloning), [collections](../../../documentation/core-language/types/collections.md#mutation-and-copies), [mutation fixture](../../../tests/lang/mutation/mutation.ms).
Verify: a `fn var` method updates `self.val` in place; `.clone()` is independent of its source; cloning a native resource is rejected.
