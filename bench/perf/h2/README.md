# HTTP/2 requests

One keep-alive HTTP/2 connection to a Manuscript server: 200 small POSTs, then 200 one-megabyte responses; prints requests per second for each.

```sh
ms run bench/perf/h2/h2_requests.ms --build-type release
```

Compare only runs from the same machine. The numbers recorded when HTTP/2 moved behind the C shim (small requests about 22.6 req/s before `TCP_NODELAY`, large responses 40 to 137 req/s, noisy) are in [`design/proposals/http2-session-in-c.md`](../../../design/proposals/http2-session-in-c.md); a fresh run belongs here as a dated section.
