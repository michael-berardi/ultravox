#!/usr/bin/env python3
"""Writes the dispatcher of an app: src/dispatch.clack, from the functions marked #[command].

    python3 -I tools/commands.py app [--check] [--list]

What Tauri's #[command] and generate_handler! did:
- camelCase names for the arguments; what a page sends too much is ignored, as today
- State, AppHandle and window arguments are filled in
- `async fn` and #[command(async)] run on a thread of their own, all others on the main thread
- only WINDOWS may call, and only commands that exist

--check fails if the file is not up to date. --list prints the commands.
"""
import pathlib, re, sys

HERE = pathlib.Path(__file__).resolve().parent
# Labels that may call; "display-*" is every one that starts so.
WINDOWS = ("main", "meeting-reminder")
COMMAND = re.compile(r"((?:^[ \t]*#\[[^\n]*\]\n)*)^[ \t]*#\[command(\(async\))?\][ \t]*$", re.M)
# The public source is without Pro.
FEATURES = ("ultravox-pro",) if (HERE.parent / "app/src/pro").is_dir() else ()
FUNCTION = re.compile(r"\s*(?:#\[[^\n]*\]\s*|//[^\n]*\n\s*)*(?:pub(?:\([^)]*\))?\s+)?(async\s+)?fn\s+(\w+)\s*(<[^(]*>)?\(")
MODULE = re.compile(r'((?:[ \t]*#\[[^\n]*\]\n)*)[ \t]*(?:pub(?:\([^)]*\))?\s+)?mod\s+(\w+)\s*;')


class Wrong(Exception):
    pass


def blank(text):
    """The same text, with comments and what is inside quotes as spaces: places stay, brackets can be counted."""
    out, i = list(text), 0
    pattern = re.compile(r'//[^\n]*|/\*.*?\*/|b?r(#*)".*?"\1|"(?:\\.|[^"\\])*"|\'(?:\\.[^\']*|[^\'\\])\'', re.S)
    for m in pattern.finditer(text):
        for i in range(m.start(), m.end()):
            if out[i] != "\n":
                out[i] = " "
    return "".join(out)


def closing(text, at):
    """Where the bracket at `at` closes."""
    pairs, depth = {"(": ")", "[": "]", "{": "}"}, 0
    for i in range(at, len(text)):
        if text[i] in pairs:
            depth += 1
        elif text[i] in pairs.values():
            depth -= 1
            if not depth:
                return i
    raise Wrong("a bracket is not closed")


def pieces(text):
    """Splits at the commas that are in no bracket."""
    parts, depth, start = [], 0, 0
    for i, c in enumerate(text):
        if c in "([{<":
            depth += 1
        elif c in ")]}" or (c == ">" and text[i - 1] != "-"):
            depth -= 1
        elif c == "," and not depth:
            parts.append(text[start:i])
            start = i + 1
    return [p.strip() for p in parts + [text[start:]] if p.strip()]


def settle(text, features):
    """The same code with its features decided: a package of Clack sees none. all() is true and any() is false."""
    return re.sub(r'\bfeature\s*=\s*"([^"]+)"', lambda m: "all()" if m[1] in features else "any()", text)


def left_in(marks, features):
    """Whether the #[cfg(..)] in these attributes hold in the app."""
    words = {"all": lambda *a: all(a), "any": lambda *a: any(a), "not_": lambda a: not a, "true": True,
             "unix": True, "target_os": "macos", "target_arch": "aarch64", "debug_assertions": False, "test": False, "windows": False}
    for m in re.finditer(r"#\[cfg\((.*)\)\]", settle(marks, features)):
        if not eval(re.sub(r"\bnot\(", "not_(", re.sub(r"\s=\s", " == ", m[1])), {"__builtins__": {}}, words):
            return False
    return True


def modules(entry, features=FEATURES):
    """(path, file) of the crate root and each module below it."""
    todo = [("crate", entry, entry.parent)]
    while todo:
        path, file, folder = todo.pop(0)
        yield path, file
        text = file.read_text()
        clean = blank(text)
        for m in MODULE.finditer(clean):
            marks, name = text[m.start(1):m.end(1)], m[2]
            if not left_in(marks, features) or (path, name) == ("crate", "dispatch"):
                continue
            given = re.search(r'#\[path\s*=\s*"([^"]+)"\]', marks)
            tries = [file.parent / given[1]] if given else [folder / f"{name}.clack", folder / name / "mod.clack"]
            found = next((t for t in tries if t.is_file()), None)
            if not found:
                raise Wrong(f"{file}: there is no file for mod {name}")
            below = found.parent if given or found.name == "mod.clack" else folder / name
            todo.append((f"{path}::{name}", found, below))


def camel(name):
    first, *rest = [w for w in name.removeprefix("r#").split("_") if w]
    return first + "".join(w[:1].upper() + w[1:] for w in rest)


def last_name(kind):
    """`&tauri::State<'_, X>` -> State"""
    return kind.lstrip("&").split("<")[0].split("::")[-1].strip()


INLINE = re.compile(r"\bmod\s+(\w+)\s*\{")


def inside(clean, at):
    """`::name` for each module written in the file itself that is around this place."""
    return "".join(f"::{m[1]}" for m in INLINE.finditer(clean, 0, at) if closing(clean, m.end() - 1) > at)


def commands(entry, features=FEATURES):
    found = {}
    for path, file in modules(entry, features):
        text = file.read_text()
        clean = blank(text)
        for m in COMMAND.finditer(clean):
            if not left_in(text[m.start(1):m.end(1)], features):
                continue
            line = clean.count("\n", 0, m.end()) + 1
            f = FUNCTION.match(clean, m.end())
            if not f:
                raise Wrong(f"{file}:{line}: #[command] belongs on a function")
            if f[3]:
                raise Wrong(f"{file}:{line}: a command cannot have type parameters")
            end = closing(clean, f.end() - 1)
            body = clean.index("{", end)
            result = clean[end + 1:body].strip().removeprefix("->").strip()
            args = []
            for part in pieces(clean[f.end():end]):
                name, colon, kind = part.partition(":")
                if not colon:
                    raise Wrong(f"{file}:{line}: cannot read the argument `{part}`")
                args.append((name.strip().removeprefix("mut ").strip(), " ".join(kind.split())))
            name = f[2]
            if name in found:
                raise Wrong(f"{file}:{line}: there are two commands named {name}")
            found[name] = dict(path=f"{path}{inside(clean, m.start())}::{name}", file=file, line=line, args=args, result=" ".join(result.split()),
                               future=bool(f[1]), threaded=bool(f[1] or m[2]))
    return found


def wrapper(name, c):
    given = []
    for arg, kind in c["args"]:
        what = last_name(kind)
        if what == "State":
            value = "desktop::handle().state()"
        elif what == "AppHandle":
            value = "desktop::handle()"
        elif what in ("WebviewWindow", "Webview", "Window"):
            value = "desktop::WebviewWindow::new(&call.window)"
        else:
            value = f'ipc::{"optional" if what == "Option" else "arg"}(call, "{camel(arg)}")?'
        given.append(value)
    run = f"{c['path']}({', '.join(given)})"
    if c["future"]:
        run = f"desktop::async_runtime::block_on({run})"
    kind = c["result"]
    inner = re.fullmatch(r"(?:std::result::)?Result<(.*)>", kind)
    if inner:
        nothing = pieces(inner[1])[0] == "()"
        good = 'Ok(_) => Ok("null".to_string())' if nothing else "Ok(value) => ipc::json(value)"
        body = [f"    match {run} {{", f"        {good},", "        Err(error) => Err(ipc::error(error)),", "    }"]
    elif kind in ("", "()"):
        body = [f"    {run};", '    Ok("null".to_string())']
    else:
        body = [f"    ipc::json({run})"]
    return "\n".join([f"pub fn {name}(call: &Call) -> Result<String, String> {{", *body, "}"])


def dispatcher(found, labels):
    allowed = " || ".join(f'window.starts_with("{l[:-1]}")' if l.endswith("*") else f'window == "{l}"' for l in labels)
    arms = [f'        "{n}" => ' + (f"ipc::later(call, {n})," if c["threaded"] else f"ipc::now({n}(&call)),") for n, c in sorted(found.items())]
    return "\n".join([
        "// Written by tools/commands.py from the functions marked #[command]. Do not edit.",
        "use desktop::ipc::{self, Call};",
        "",
        "#[no_mangle]",
        'pub extern "C" fn desktop_app_command(window: String, command: String, payload: String) -> String {',
        f"    if !({allowed}) {{",
        '        return format!("!Command {} not allowed on window {}", command, window);',
        "    }",
        "    // C only lends these texts, and the compiler does not know: hand on copies.",
        "    let call = match ipc::call(window.clone(), command.clone(), payload.clone()) {",
        "        Ok(call) => call,",
        '        Err(why) => return format!("!{}", why),',
        "    };",
        "    match call.command.as_str() {",
        *arms,
        '        _ => format!("!Command {} not found", call.command),',
        "    }",
        "}",
        "",
        *(wrapper(n, c) + "\n" for n, c in sorted(found.items())),
    ])


def main(argv):
    flags = {a for a in argv if a.startswith("--")}
    names = [a for a in argv if not a.startswith("--")]
    if len(names) != 1 or flags - {"--check", "--list", "--open-source"}:
        print(__doc__, file=sys.stderr)
        return 2
    features = () if "--open-source" in flags else FEATURES
    app = pathlib.Path(names[0]).resolve()
    try:
        found = commands(app / "src" / "lib.clack")
        text = dispatcher(found, WINDOWS)
    except (Wrong, OSError) as error:
        print(f"commands.py: {error}", file=sys.stderr)
        return 1
    if "--list" in flags:
        for name, c in sorted(found.items()):
            print(name, "thread" if c["threaded"] else "main", c["path"], ", ".join(camel(a) for a, k in c["args"] if last_name(k) not in ("State", "AppHandle", "WebviewWindow", "Webview", "Window")))
        return 0
    out = app / "src" / "dispatch.clack"
    old = out.read_text() if out.exists() else None
    if "--check" in flags:
        if old != text:
            print(f"commands.py: {out} is not up to date; run tools/commands.py {names[0]}", file=sys.stderr)
            return 1
        return 0
    if old != text:
        out.write_text(text)
    print(f"{len(found)} commands, {sum(c['threaded'] for c in found.values())} of them on a thread")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
