# syscrypto

Secure random bytes, SHA-256, HMAC, HKDF and base64url, done by the macOS system libraries. macOS only.

It is called `syscrypto` because the standard library already has a module named `crypto`.

## Example

```
let secret = syscrypto::random_bytes(32).unwrap();
let info: Vec<u8> = "session".bytes();
let salt: Vec<u8> = "my-app-v1".bytes();
let prk = syscrypto::hkdf_sha256_extract(&salt, &secret);
let key = syscrypto::hkdf_sha256_expand(&prk, &info, 32).unwrap();
println!("{}", syscrypto::base64url_encode(&key));
```

## Functions

- `random_bytes(n) -> Result<Vec<u8>, String>`: from the system's random source, at most 16 MiB.
- `sha256(&data) -> Vec<u8>`
- `hmac_sha256(&key, &message) -> Vec<u8>`
- `hkdf_sha256_extract(&salt, &secret) -> Vec<u8>` and `hkdf_sha256_expand(&prk, &info, length) -> Result<Vec<u8>, String>`: RFC 5869.
- `equal(&a, &b) -> bool`: compares secrets in constant time.
- `wipe(&mut secret)`: overwrites it with zeros.
- `base64url_encode(&data) -> String` and `base64url_decode(text) -> Result<Vec<u8>, String>`: URL-safe alphabet, no padding, one accepted form.

## Where the work is done

| What | Done by |
|---|---|
| SHA-256, HMAC | CommonCrypto |
| Random bytes | `getentropy` |
| Constant-time comparison | `timingsafe_bcmp` |
| HKDF | The two HMAC steps of RFC 5869, on CommonCrypto. macOS has no public C function for it |

## Does not do

- No Ed25519, X25519 or ChaCha20-Poly1305. macOS has no public C functions for them, and this package does not write its own.
- No password hashing.
- A key in a `Vec<u8>` is not wiped from memory when it is dropped: call `wipe`. The text that `base64url_encode` makes of a key cannot be wiped.

## Licence

Apache-2.0, as Clack itself.
