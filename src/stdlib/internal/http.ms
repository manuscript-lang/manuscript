import (
	Bytes from "@std/bytes.ms",
	HttpHeaders, HttpServerOptions from "@std/net/http.ms",

	NativeConnection, NativeNetwork from "@std/internal/net.ms",
)

export extern type NativeHttpClient

export extern type NativeCurlTransfer

export extern type NativeExchange

export extern type NativeServing

export extern type NativeWorkerSpec

export extern type NativeWorker

export extern type NativeAccepted

export extern fn msstd_http_client_close(handle NativeHttpClient) Void

export extern fn msstd_http_client_share(handle NativeHttpClient) NativeHttpClient

export extern fn msstd_curl_client_open(
	net NativeNetwork,
	limit_redirects Bool,
	max_redirects Int,
	limit_idle Bool,
	max_idle,
	max_header_bytes Int,
	expire_idle Bool,
	idle_timeout_ns Int,
	decompress,
	cookies Bool,
	roots_pem,
	cert_pem,
	key_pem String,
) NativeHttpClient!

export extern fn msstd_curl_client_detach(net NativeNetwork, c NativeHttpClient) Void

export extern fn msstd_curl_client_is_closed(c NativeHttpClient) Bool

export extern fn msstd_curl_client_host_allowed(c NativeHttpClient, host String) Bool

export extern fn msstd_curl_client_max_redirects(c NativeHttpClient) Int

export extern fn msstd_curl_client_decompress(c NativeHttpClient) Bool

export extern fn msstd_curl_transfer_start(
	c NativeHttpClient,
	method,
	url,
	host String,
	header_lines List[String],
	body Bytes,
	send_body,
	has_deadline Bool,
	deadline_ns Int,
) NativeCurlTransfer!

export extern fn msstd_curl_transfer_head(t NativeCurlTransfer) Bytes

export extern fn msstd_curl_transfer_read(t NativeCurlTransfer, max Int) Bytes?!

export extern fn msstd_curl_transfer_discard(t NativeCurlTransfer) Void

export extern fn msstd_curl_transfer_close(t NativeCurlTransfer) Void

export extern fn msstd_http_serving_new(
	address String,
	options HttpServerOptions,
	handler fn(move NativeExchange) Int
) NativeServing!

// Another handle on the same serving, for a connection promise to own.
// What one worker needs from the serving, as plain data a worker promise owns.
export extern fn msstd_http_serving_spec(serving NativeServing) NativeWorkerSpec

export extern fn msstd_http_serving_address(serving NativeServing) String

// The next connection, owned by the returned handle until a worker adopts it.
export extern fn msstd_http_serving_accept(serving NativeServing) NativeAccepted!

// A worker engine on the calling thread; it adopts connections and serves them from the
// poller.
export extern fn msstd_http_serving_worker(spec NativeWorkerSpec) NativeWorker!

// Takes the connection out of `accepted`; a closed worker leaves it there to close with
// the handle.
export extern fn msstd_http_worker_adopt(
	worker NativeWorker,
	accepted NativeAccepted,
) Void

// Drains the worker's connections and ends it.
export extern fn msstd_http_worker_close(worker NativeWorker) Void

export extern fn msstd_http_serving_release(serving NativeServing) Void

export extern fn msstd_http_exchange_close(handle NativeExchange) Void

export extern fn msstd_http_exchange_headers(handle NativeExchange) HttpHeaders

export extern fn msstd_http_exchange_method(handle NativeExchange) String

export extern fn msstd_http_exchange_path(handle NativeExchange) String

export extern fn msstd_http_exchange_protocol(handle NativeExchange) String

export extern fn msstd_http_exchange_query(handle NativeExchange) String

export extern fn msstd_http_exchange_read(handle NativeExchange, max_bytes Int?) Bytes?!

export extern fn msstd_http_exchange_send_headers(
	handle NativeExchange,
	status Int,
	headers HttpHeaders,
) Void!

export extern fn msstd_http_exchange_send(
	handle NativeExchange,
	status Int,
	headers HttpHeaders,
	body Bytes,
) Void!

export extern fn msstd_http_exchange_write(handle NativeExchange, data String) Void!

export extern fn msstd_http_exchange_write_bytes(
	handle NativeExchange,
	data Bytes,
) Void!

export extern fn msstd_http_exchange_share(handle NativeExchange) NativeExchange

export extern fn msstd_http_exchange_hijacked(handle NativeExchange) NativeConnection?!

export extern fn msstd_http_exchange_upgrade_flags(handle NativeExchange) Int

export extern fn msstd_http_exchange_reject_upgrade(
	handle NativeExchange,
	response Bytes,
) Void

export extern fn msstd_http_exchange_hijack(
	handle NativeExchange,
	response Bytes,
) NativeConnection!

export extern fn msstd_http_exchange_take_leftover(handle NativeExchange) Bytes

export extern fn msstd_http_headers_append(
	headers HttpHeaders,
	name String,
	value Bytes,
) Void!

export extern fn msstd_http_headers_values(value HttpHeaders, name String) List[Bytes]?

export extern fn msstd_http_headers_names(value HttpHeaders) List[String]

export extern fn msstd_http_headers_remove(value HttpHeaders, name String) Bool

export extern fn msstd_http_headers_clone(value HttpHeaders) HttpHeaders

export extern fn msstd_http_headers_new() HttpHeaders

// The scheduler threads the runtime starts at most.
export extern fn msrt_runtime_limit() Int
