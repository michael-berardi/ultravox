# keychain

Reads, saves and deletes passwords and secrets in the system's own store, by service and account: the Keychain on macOS, the Secret Service on Linux, the Credential Manager on Windows.

Items are the same ones the Rust `keyring` crate (3.x) makes there.

## Example

```
keychain::set("com.example.app", "access-key", "s3cret").unwrap();
if let Some(value) = keychain::get("com.example.app", "access-key").unwrap() {
    println!("{}", value.len());
}
keychain::delete("com.example.app", "access-key").unwrap();
```

## Functions

- `get(service, account) -> Result<Option<String>, String>`: `None` when there is no such item.
- `set(service, account, password) -> Result<(), String>`: makes the item or replaces what it holds.
- `delete(service, account) -> Result<bool, String>`: `false` when there was none.
- `get_secret` and `set_secret`: the same with `Vec<u8>`.
- `wipe(&mut secret)`: overwrites the bytes with zeros. The copies the package makes are wiped; the `String` that `get` returns cannot be, so use `get_secret` for keys.
- `login()` and `at(path)`: a `Keychain` with the first five as methods, on the default keychain or on one keychain file. Files are of macOS only.

Errors name the service, the account and the system's status, never the secret.

## Good to know

- macOS decides by code signature who may read an item without asking. A program that takes over items from an older one must be signed with the same team and identifier, or the user is asked.
- While the keychain is locked, or the user has to be asked, a call waits for the answer, and so do calls from other threads: they run one at a time. Do not call from a thread that must not stop.
- An empty service or account is refused, because the system reads it as "any".
- One entry of Windows's Credential Manager holds 2560 bytes. A longer secret, up to 640 KiB, is kept in several entries that belong together; other programs cannot read it.
- It uses the `SecKeychain` calls, which Apple marks deprecated. They are what reads the login keychain's file items.
- The tests make their own keychain file with `/usr/bin/security` and delete it.

## Licence

Apache-2.0, as Clack itself.
