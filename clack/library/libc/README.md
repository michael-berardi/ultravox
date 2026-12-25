# libc

The C library's calls, constants and structs for programs that need them, named as in Rust's `libc` crate, for macOS and Linux on arm64 and x86_64.

```sh
clack add libc
```

```rust
fn main() {
    let mut st = libc::stat::zeroed();
    unsafe {
        if libc::stat("/etc/hosts", &mut st) != 0 {
            println!("error {}", libc::errno());
            return;
        }
    }
    println!("{} bytes", st.st_size);
}
```

Every call needs `unsafe`.

Where it differs from Rust:

- `*mut T` and `*const T` are addresses that only C follows, and there is no `*p` of one. `strlen` and `memcpy` read what is there, `is_null()` and `std::ptr::null_mut()` work as in Rust, and `d_name(entry)` gives the name of a `dirent`.
- Where C takes a text or a buffer, pass `&str` or `&mut Vec<u8>` of the length you say. `buffer.as_mut_ptr() as *mut libc::c_void` and `&mut st as *mut libc::stat` mean the same, right in the call.
- `open` and `openat` always take a mode, and `fcntl` an argument.
- `errno()` and `set_errno(..)` read and set `errno`. Read it right after the call that failed.
- `signal` takes the name of a function: `libc::signal(libc::SIGTERM, on_term)`. As in C, a handler must not allocate memory or print; Clack does not check this.
- `statfs` and `sockaddr_un` have the fields that programs use, not those of C. The `ri_uuid` of `rusage_info_v2` is the two numbers `ri_uuid0` and `ri_uuid1`.
