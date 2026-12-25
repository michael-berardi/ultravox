# reqwest

What UltraTerm calls of the Rust crate reqwest 0.12.28 (built there with `rustls-tls` and `json`, so HTTP/1.1 and no compression), with the same names and meaning. `src/url.clack` stands for the url crate.

HTTPS goes through macOS's Network.framework, not through the libcurl that Clack's `std::http` uses: that one comes with a LibreSSL without hybrid ML-KEM. Network.framework offers X25519MLKEM768 and AES-256-GCM first, TLS 1.2 or 1.3, and here the 1.2 suites are only those with forward secrecy and AES-256 or ChaCha20. Certificate and host name are always checked against the system's trust; there is no way to turn that off.

## What differs from the crate

- An error text shows scheme, host and port of the address and not its path or query, which can hold a token. `error.url()` has all of it.
- A redirect to another scheme, host or port takes only `accept`, `accept-language`, `user-agent` and `range` along. The crate only drops `authorization` and `cookie`. A 307 or 308 that would send a body there is an error, and there is no `referer`.
- A JSON error names the place but does not quote what was found there.
- Trust is the system's, not the list of webpki-roots. `certificate` errors keep rustls's words: `invalid peer certificate: UnknownIssuer`, `NotValidForName`, `Expired`, `Revoked`.
- Every request has its own connection (`connection: close`).
- `error.source()` gives a `Cause`, with `source()` and `downcast_ref::<std::io::Error>()`, and not a `dyn Error`.
- `chunk()` and `bytes()` give a `Vec<u8>`. `HeaderMap::iter()` and `Url::query_pairs()` give copies.
- An `http://` proxy from the environment is used as in the crate. One with another scheme is an error and not left out silently. HTTPS to this computer itself never goes through a proxy.
- `resolve` and `resolve_to_addrs` take any `Display` IP address with a port (such as `std::net::SocketAddr`). What is not an IP address with a port is an error of `build()`, so that a pinned name is never asked of DNS.
- Not there, because UltraTerm does not use it: `multipart`, `bytes_stream`, `redirect::Policy::custom`, `Proxy`, cookies, `read_timeout`, `min_tls_version` and the `danger_` settings.
- Where the url crate leaves the URL standard (some `file:` addresses, `///host` as a link), this follows the standard.

## Test

    (cd tests && clack test)

`tests/server.py` is the server and makes its own certificates. `tests/urls.jsonl` has 249 addresses with the answers of url 2.5.8.
