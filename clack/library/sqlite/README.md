# sqlite

SQLite on the system's `libsqlite3`. Values are always bound, never put into the SQL text.

## Example

```
fn save(path: &str, name: &str) -> Result<i64, sqlite::Error> {
    let db = sqlite::open(path)?;
    db.execute_batch("CREATE TABLE IF NOT EXISTS p (id INTEGER PRIMARY KEY, name TEXT)")?;
    db.execute("INSERT INTO p (name) VALUES (?)", &vec![sqlite::Value::Text(name.to_string())])?;
    let id = db.last_insert_rowid();
    db.close()?;
    Ok(id)
}
```

## Functions

- `open`, `open_read_only`, `open_in_memory`, `open_with_flags` with the `OPEN_*` flags. A new connection waits 5000 ms for a lock.
- `Db`: `close`, `busy_timeout`, `execute`, `execute_batch`, `execute_named`, `query`, `query_named`, `query_row`, `query_optional`, `exists`, `prepare`, `prepare_cached`, `pragma`, `set_pragma`, `begin`, `begin_immediate`, `begin_exclusive`, `changes`, `last_insert_rowid`, `is_autocommit`.
- `Stmt`: `bind`, `bind_named`, `execute_named`, `query_named`, `step`, `column`, `row`, `column_count`, `column_name`, `execute`, `query`, `reset`, `release`.
- `Value`: `Null`, `Int`, `Float`, `Text`, `Blob`.
- `named(":id", value)` makes a value for a parameter by name.
- `Row`: `int`, `float`, `text`, `blob`, `opt_int`, `opt_float`, `opt_text`, `opt_blob`, `is_null`, `index`. A value of another type is an error.
- `commit(t)`, `rollback(t)`.
- `Error`: `code`, `extended`, `message`, `is_busy`, `is_locked`, `is_constraint`, `is_no_rows`, `to_text`. `NO_ROWS` is -1.

## Closing and transactions

Clack runs no code when a value goes out of scope, so:

- Call `db.close()`. It frees every statement and rolls back an open transaction.
- End a transaction with `commit` or `rollback`. Write its type, `let t: sqlite::Transaction = db.begin()?;`, and a path that forgets it does not compile, a `?` before the end included. **Without the type the compiler does not notice**, and the transaction stays open until `close`.
- `rusqlite`'s rollback on drop therefore becomes an explicit `rollback` on each failing path.

## Does not do

- No savepoints, backup, user functions or extensions.
- A statement has to be the only one in its SQL text, except in `execute_batch`.
- Threads that share a connection wait for each other, call by call. A transaction, `changes` and `last_insert_rowid` belong to the connection and not to a thread, so give each thread its own.
- A released statement cannot be used again, a cached one included: `prepare_cached` gives a new one.
- Needs the SQLite library and `sqlite3.h` on the computer that builds. macOS has both; on Linux install the SQLite development package.

## Licence

Apache-2.0, as Clack itself. SQLite itself is not in the package: the system's library is used, and SQLite is in the public domain.
