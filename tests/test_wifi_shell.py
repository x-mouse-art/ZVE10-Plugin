from __future__ import annotations

from pathlib import Path
import socket
import sys
import threading
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from tools.wifi_shell import WifiShellClient


def test_wifi_shell_client_roundtrip(tmp_path: Path) -> None:
    stored: dict[str, bytes] = {}
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.bind(("127.0.0.1", 0))
    srv.listen(2)
    port = srv.getsockname()[1]

    def server_loop() -> None:
        conn, _ = srv.accept()
        f = conn.makefile("rwb", buffering=0)
        try:
            while True:
                raw = f.readline()
                if not raw:
                    break
                line = raw.decode("utf-8").strip()
                if line == "PING":
                    f.write(f"OK PONG ip=127.0.0.1 if=lo port={port} cmds=1\n".encode("utf-8"))
                elif line.startswith("EXEC "):
                    out = f"ran:{line[5:]}\n".encode("utf-8")
                    f.write(f"OUT {len(out)}\n".encode("utf-8"))
                    f.write(out)
                    f.write(b"EXIT 0\n")
                elif line.startswith("PUT "):
                    _, rpath, s_sz, s_crc = line.split()
                    sz = int(s_sz)
                    f.write(b"READY\n")
                    blob = f.read(sz)
                    calc = zlib.crc32(blob) & 0xFFFFFFFF
                    assert f"{calc:08x}" == s_crc
                    stored[rpath] = blob
                    f.write(f"OK {sz} {calc:08x}\n".encode("utf-8"))
                elif line.startswith("GET "):
                    rpath = line[4:].strip()
                    blob = stored[rpath]
                    calc = zlib.crc32(blob) & 0xFFFFFFFF
                    f.write(f"OUT {len(blob)}\n".encode("utf-8"))
                    f.write(blob)
                    f.write(f"END {len(blob)} {calc:08x}\n".encode("utf-8"))
                elif line == "QUIT":
                    f.write(b"OK bye\n")
                    break
        finally:
            f.close()
            conn.close()
            srv.close()

    t = threading.Thread(target=server_loop, daemon=True)
    t.start()

    src = tmp_path / "payload.bin"
    payload = b"ZVE10_WIFI_SHELL_TEST_" * 128
    src.write_bytes(payload)
    dst = tmp_path / "downloaded.bin"

    with WifiShellClient("127.0.0.1", port, timeout=5.0) as cli:
        pong = cli.ping()
        assert pong.startswith("OK PONG ip=127.0.0.1")

        rc, out = cli.exec_cmd("uname -a")
        assert rc == 0
        assert out == b"ran:uname -a\n"

        sz, crc = cli.put_file(src, "/log/payload.bin")
        assert sz == len(payload)
        assert crc == (zlib.crc32(payload) & 0xFFFFFFFF)

        got, got_crc = cli.get_file("/log/payload.bin", dst)
        assert got == payload
        assert got_crc == crc
        assert dst.read_bytes() == payload

    t.join(timeout=3.0)
