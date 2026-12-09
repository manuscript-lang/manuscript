# Splitting a stateful module uses free functions and driver requests

Inherent methods must live in the module that declares the type, and modules cannot import each other in a loop. To split a large parser (`data/html.ms` into `internal/html_*.ms`):

- Turn methods into free functions `fn name(var p Parser, ...)`; callers pass `p` plainly.
- Break call cycles between layers with requests on the state: a mode that must call upward sets `p.delegate_im` or `p.implied_ty` (`delegate`, `imply`) and returns false; the top module's `service` runs the request.
- Prove no behaviour change with a differential test against the untouched original on random token soup, plus the recorded oracle.
- Prefer tables indexed by id (atom sets, rule classes) to long `match` chains; check parse speed with callgrind instruction counts.
