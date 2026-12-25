"""The server of the tests: raw sockets, so that it can also answer wrongly. It prints its ports and the path of the test root as
one JSON line, and ends when its standard input closes, so nothing stays behind when the tests are over."""
import json, os, shutil, socket, ssl, subprocess, sys, tempfile, threading, time, urllib.parse

folder = tempfile.mkdtemp(prefix="clack-reqwest-")
BIG = bytes(range(256)) * 4096 * 5   # 5 MiB
open_ports = {}


def openssl(*args):
    done = subprocess.run(["/usr/bin/openssl", *args], cwd=folder, capture_output=True, text=True)
    if done.returncode:
        sys.exit(f"openssl {args[0]}: {done.stderr}")


def certificates():
    """A root of its own, and from it: a good one for localhost, one for another name, one that is over; and a self-signed one."""
    key = ["-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-pkeyopt", "ec_param_enc:named_curve", "-nodes"]
    with open(f"{folder}/ca.cnf", "w") as f:
        f.write("[req]\ndistinguished_name=dn\n[dn]\n[ca]\nbasicConstraints=critical,CA:TRUE\nkeyUsage=critical,keyCertSign,cRLSign\nsubjectKeyIdentifier=hash\n"
                "[ca_all]\ndatabase=index.txt\nserial=serial\nnew_certs_dir=.\ndefault_md=sha256\npolicy=any\n[any]\ncommonName=supplied\n")
        for name, host in (("good", "localhost"), ("other", "other.example"), ("old", "localhost"), ("self", "localhost")):
            f.write(f"[{name}]\nbasicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\nsubjectAltName=DNS:{host}\n")
    open(f"{folder}/index.txt", "w").close()
    with open(f"{folder}/serial", "w") as f:
        f.write("1000\n")
    openssl("req", "-x509", *key, "-keyout", "ca.key", "-out", "ca.pem", "-days", "30", "-subj", "/CN=Clack test root", "-config", "ca.cnf", "-extensions", "ca")
    openssl("req", "-x509", *key, "-keyout", "self.key", "-out", "self.pem", "-days", "30", "-subj", "/CN=localhost", "-config", "ca.cnf", "-extensions", "self")
    stamp = lambda days: time.strftime("%y%m%d%H%M%SZ", time.gmtime(time.time() + days * 86400))
    for name, start, end in (("good", -2, 30), ("other", -2, 30), ("old", -20, -10)):
        openssl("req", "-new", *key, "-keyout", f"{name}.key", "-out", f"{name}.csr", "-subj", f"/CN={name}", "-config", "ca.cnf")
        openssl("ca", "-batch", "-notext", "-config", "ca.cnf", "-name", "ca_all", "-cert", "ca.pem", "-keyfile", "ca.key", "-in", f"{name}.csr",
                "-out", f"{name}.pem", "-extensions", name, "-startdate", stamp(start), "-enddate", stamp(end))


def read_request(s):
    data = b""
    while b"\r\n\r\n" not in data:
        more = s.recv(65536)
        if not more:
            return None
        data += more
        if data[0] == 0x16:   # a TLS greeting on the plain port
            s.sendall(b"HTTP/1.1 400 Bad\r\n\r\n")
            return None
    head, body = data.split(b"\r\n\r\n", 1)
    lines = head.decode("latin-1").split("\r\n")
    length = next((int(l.split(":")[1]) for l in lines if l.lower().startswith("content-length:")), 0)
    while len(body) < length:
        more = s.recv(65536)
        if not more:
            return None
        body += more
    return lines, body


def tunnel(s, port):
    out = socket.create_connection(("127.0.0.1", port))
    s.sendall(b"HTTP/1.1 200 OK\r\n\r\n")

    def copy(a, b):
        try:
            while data := a.recv(65536):
                b.sendall(data)
            b.shutdown(socket.SHUT_WR)
        except OSError:
            pass
    other = threading.Thread(target=copy, args=(s, out), daemon=True)
    other.start()
    copy(out, s)
    other.join(5)


def answer(s):
    got = read_request(s)
    if not got:
        return
    lines, body = got
    method, target, _ = lines[0].split(" ")
    if method == "CONNECT":
        proxied.append(lines)
        return tunnel(s, int(target.rsplit(":", 1)[1]))
    if target.startswith("http://"):
        proxied.append(lines)
        target = "/" + target.split("/", 3)[3]
    path, _, query = target.partition("?")
    q = dict(urllib.parse.parse_qsl(query))

    def full(status, content, *headers):
        s.sendall("\r\n".join([f"HTTP/1.1 {status} Words", *headers, f"content-length: {len(content)}", "", ""]).encode("latin-1") + content)

    part = path.split("/")[1]
    if part == "echo":
        full(200, json.dumps({"lines": lines, "body": body.decode("latin-1")}).encode(), "content-type: application/json")
    elif part == "proxied":
        full(200, json.dumps(proxied).encode())
    elif part == "status":
        full(int(path.split("/")[2]), b'{"error":"no"}', "x-one: 1", "x-one: 2", "X-Mixed:   spaced \t")
    elif part == "redirect":
        full(int(path.split("/")[2]), b"moved", *([f"location: {q['to']}"] if "to" in q else []))
    elif part == "loop":
        n = int(path.split("/")[2])
        full(302, b"", f"location: /loop/{n + 1}")
    elif part == "steps":
        n = int(path.split("/")[2])
        full(302, b"", f"location: {n - 1}") if n else full(200, b"arrived")
    elif part == "chunked":
        s.sendall(b"HTTP/1.1 200 OK\r\ntransfer-encoding: chunked\r\n\r\n")
        for word in (b"one", b"two", b"three"):
            s.sendall(b"%x;ext=1\r\n%s\r\n" % (len(word), word))
            time.sleep(0.15)
        s.sendall(b"0\r\ntrailer: x\r\n\r\n")
    elif part == "big":
        full(200, BIG)
    elif part == "bigchunked":
        s.sendall(b"HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip, chunked\r\n\r\n")
        for i in range(0, len(BIG), 70001):
            piece = BIG[i:i + 70001]
            s.sendall(b"%X\r\n%s\r\n" % (len(piece), piece))
        s.sendall(b"0\r\n\r\n")
    elif part == "raw":
        s.sendall(q["say"].encode("latin-1"))
    elif part == "hang":
        time.sleep(4)
    elif part == "stall":
        s.sendall(b"HTTP/1.1 200 OK\r\ncontent-length: 100\r\n\r\npart")
        time.sleep(4)
    elif part == "drip":
        s.sendall(b"HTTP/1.1 200 OK\r\ncontent-length: 1000\r\n\r\n")
        for _ in range(50):
            s.sendall(b".")
            time.sleep(0.1)
    else:
        full(404, b"")


proxied = []


def serve(name, context=None, silent=False):
    listener = socket.create_server(("127.0.0.1", 0), backlog=64)
    open_ports[name] = listener.getsockname()[1]

    def one(s):
        try:
            if silent:
                time.sleep(4)
                return
            if context:
                s = context.wrap_socket(s, server_side=True)
            answer(s)
            if context:
                s = s.unwrap()
        except (OSError, ValueError):
            pass
        finally:
            s.close()

    def loop():
        while True:
            s, _ = listener.accept()
            threading.Thread(target=one, args=(s,), daemon=True).start()
    threading.Thread(target=loop, daemon=True).start()


try:
    certificates()
    serve("plain")
    serve("second")
    serve("silent", silent=True)
    for name in ("good", "other", "old", "self"):
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(f"{folder}/{name}.pem", f"{folder}/{name}.key")
        serve(name, context)
    closed = socket.create_server(("127.0.0.1", 0))
    open_ports["closed"] = closed.getsockname()[1]
    closed.close()
    print(json.dumps({**open_ports, "root": open(f"{folder}/ca.pem").read()}), flush=True)
    sys.stdin.read()
finally:
    shutil.rmtree(folder)
