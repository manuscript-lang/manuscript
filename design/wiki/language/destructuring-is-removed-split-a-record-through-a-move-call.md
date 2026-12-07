# Destructuring is removed; split a record through a `move` call

Decision (2026-12-07, Chinmay): pipes, `range_by`/`RangeOptions` and destructuring are cut. To take a record with several resources apart, pass it to a function that takes it with `move`, and hand each field on in one call at the record's last use: `fn split(move socket WebSocket) Void! { return relay(socket.input, socket.output) }` (`tests/lang/stdlib/chat-room.ms`).

Verified failure: moving two fields one after another out of a `var` holder (`var a := r.x` then `r.y` at the call) crashes the C `ms` at run time (the refilled field is an uninitialized slot that scope-end closes); the self-hosted compiler runs it correctly. The checker rejects a field move while another field of the record is still used later, so this is the only supported split. A removed fixture is not an answer: restore coverage in a form the C `ms` runs.
