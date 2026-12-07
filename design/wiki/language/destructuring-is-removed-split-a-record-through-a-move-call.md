# Destructuring is removed; split a record through a `move` call

Decision (2026-12-07, Chinmay): pipes, `range_by`/`RangeOptions` and destructuring are cut. To take a record with several resources apart, pass it to a function that takes it with `move`, and hand each field on in one call at the record's last use: `fn split(move socket WebSocket) Void! { return relay(socket.input, socket.output) }` (`tests/lang/stdlib/chat-room.ms`).

Verified failure (C `ms`): moving two fields one after another out of a `var` holder crashes at run time (the refilled field is an uninitialized slot that scope-end closes). The self-hosted compiler handles it correctly (checked 2026-12-07), so the single-call split above is the form that works on both. Fixing this in the C compiler is open work; once it is fixed, sequential field moves are a supported pattern again, so add a fixture for them then. Never delete a fixture to hide the crash: restore coverage in a form the C `ms` runs.
