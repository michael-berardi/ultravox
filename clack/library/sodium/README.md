# sodium

Ed25519 signatures, X25519 key exchange and ChaCha20-Poly1305 encryption, done by libsodium 1.0.23. Its source files are in the package, unchanged, so there is nothing to install.

## Example

```
let seed = syscrypto::random_bytes(32).unwrap();
let public_key = sodium::ed25519_public_key(&seed).unwrap();
let message: Vec<u8> = "hello".bytes();
let signature = sodium::ed25519_sign(&seed, &message).unwrap();
assert!(sodium::ed25519_verify(&public_key, &message, &signature));
```

## Functions

- `ed25519_public_key(&seed)` and `ed25519_sign(&seed, &message)`: the seed is the 32-byte private key of RFC 8032.
- `ed25519_verify(&public_key, &message, &signature) -> bool`
- `x25519_public_key(&secret)` and `x25519(&secret, &peer_public_key)`: RFC 7748. Put the shared bytes through HKDF.
- `chacha20poly1305_seal(&key, &nonce, &aad, &plaintext)` and `chacha20poly1305_open(&key, &nonce, &aad, &sealed)`: RFC 8439, 12-byte nonce, the 16-byte tag at the end.
- `wipe(&mut secret)`

All but `ed25519_verify` and `wipe` return `Result<Vec<u8>, String>`. Random keys come from the caller, for example `syscrypto::random_bytes`.

## Strict verification

Refused: a key or R of small order, an S of the group order or above, and an R that is not canonical. That is what `verify_strict` of ed25519-dalek refuses. One difference: a public key written in a form that is not canonical is refused here too, while ed25519-dalek reads it. No signature can be made for such a key, except for the small-order ones, which both refuse.

## Speed

Apple M-series, release build, next to ring 0.17.14 and ed25519-dalek 2.2.0 on the same computer.

| Operation | sodium | Rust crates |
|---|---|---|
| Ed25519 sign, 128 bytes | 12 µs | 8 µs (with the public key already computed) |
| Ed25519 strict verify | 20 µs | 20 µs |
| X25519 | 17 µs | 16 µs |
| ChaCha20-Poly1305 seal, 1 MiB | 1.3 ms (0.8 GB/s) | 0.47 ms (2.2 GB/s) |

Only libsodium's portable C is built, without its assembly or vector code.

## Secrets

The copies of private keys and shared bytes that the package and libsodium make on the way are wiped after use. A `Vec<u8>` of yours is not wiped when it is dropped: call `wipe`.

## Source

`UPSTREAM.txt` names the version, the origin, what was checked and the SHA-256 of each file. To update, take the same files from a newer release after checking its signature.

## Licence

The bindings are Apache-2.0, as Clack itself. libsodium 1.0.23 is under the ISC licence, which is in `LICENSE`; `license` in `clack.toml` names it.
