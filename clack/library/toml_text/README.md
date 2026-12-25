# toml

Reads TOML 1.0 text into the standard library's `Json` value, and writes a `Json` object as TOML. Use it for configuration files.

```
fn main() {
    let text = "title = \"Example\"\nport = 8_080\n\n[owner]\nname = \"Ada\"\nborn = 1979-05-27T07:32:00-08:00\n\n[[servers]]\nname = \"alpha\"\nip = \"10.0.0.1\"\n\n[[servers]]\nname = \"beta\"\ntags = [\n  \"a\", # first\n  \"b\",\n]\nlimits = { cpu = 2, mem.mb = 512 }\n";
    let cfg = toml::parse(text).unwrap();
    println!("title: {}", cfg.get("title").as_str().unwrap());
    println!("port: {}", cfg.get("port").as_i64().unwrap());
    println!("servers: {}", cfg.get("servers").len());
    println!("json: {}", cfg.stringify());
    print!("{}", toml::write(&cfg).unwrap());
    match toml::parse("a = 1\nb = 2\na = 3\n") {
        Ok(_) => println!("no error"),
        Err(e) => println!("error: {}", e),
    }
    let mut obj = Json::object();
    obj.set("x", Json::null());
    match toml::write(&obj) {
        Ok(_) => println!("no error"),
        Err(e) => println!("error: {}", e),
    }
}
```

Output:

```
title: Example
port: 8080
servers: 2
json: {"title":"Example","port":8080,"owner":{"name":"Ada","born":"1979-05-27T07:32:00-08:00"},"servers":[{"name":"alpha","ip":"10.0.0.1"},{"name":"beta","tags":["a","b"],"limits":{"cpu":2,"mem":{"mb":512}}}]}
title = "Example"
port = 8080

[owner]
name = "Ada"
born = "1979-05-27T07:32:00-08:00"

[[servers]]
name = "alpha"
ip = "10.0.0.1"

[[servers]]
name = "beta"
tags = [ "a", "b" ]

[servers.limits]
cpu = 2

[servers.limits.mem]
mb = 512
error: line 3: key `a` is defined twice
error: `x`: null has no form in TOML
```

## Functions

- `parse(text) -> Result<Json, String>`: the TOML text as a Json object.
- `write(&json) -> Result<String, String>`: a Json object as TOML.

## What is read

Tables, arrays of tables, inline tables, dotted keys, arrays over several lines, comments, basic, literal and multi-line strings with all escapes, integers with `_` and `0x`, `0o`, `0b`, floats, `inf` and `nan`, booleans. A byte order mark is skipped.
Dates and times are kept as text (a Json string). A key that is defined twice, a table that is defined twice and a dotted key into a table that is not its own are errors.

## Errors

Every error starts with `line N:` and says what is wrong, for example `line 3: key `a` is defined twice`. Nesting deeper than 100 values and key paths longer than 200 parts are errors, not crashes.

## What it does not do

- Dates are not checked beyond their characters, and they are written back as strings.
- Integers are 64 bit. Out of range is an error.
- `write` has no form for `null` and returns an error that names the key. Json does not tell integers from floats on the way out: a float such as `1.0` may come back as `1`.
- `write` puts every value of a table before its sub-tables and writes arrays of objects as `[[tables]]`; it keeps the key order of the Json value, not the order of the source file.
- A table with about 100,000 keys is slow, because the runtime's Json object looks for a key one by one (see the note on the compiler). Many small tables are fast.
