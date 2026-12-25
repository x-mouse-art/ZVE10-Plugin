#!/usr/bin/env python3
"""
Sony ZV-E10 Wi-Fi Debug Shell 客户端 (TCP 9023)。

用于在相机处于 PC Remote (054C:0D97) 等占用 USB 端口的开发模式下，
通过相机自建 AP (192.168.122.1) 或局域网 STA IP 进行无线 sh、推 .so、拉日志与重启。

用法示例:
  uv run python tools/wifi_shell.py --host 192.168.122.1 ping
  uv run python tools/wifi_shell.py --host 192.168.122.1 sh "dmesg | tail -n 30"
  uv run python tools/wifi_shell.py --host 192.168.122.1 push build-arm/libzve10plugin.so --reboot --wait
  uv run python tools/wifi_shell.py --host 192.168.122.1 pull /log/zve10plugin.log
  uv run python tools/wifi_shell.py --host 192.168.122.1          # 交互 Shell
"""

from __future__ import annotations

import argparse
from pathlib import Path
import socket
import subprocess
import sys
import time
import zlib

DEFAULT_HOST = "192.168.122.1"
DEFAULT_PORT = 9023


class WifiShellClient:
    def __init__(self, host: str = DEFAULT_HOST, port: int = DEFAULT_PORT, timeout: float = 15.0) -> None:
        self.host = host
        self.port = port
        self.timeout = timeout
        self.sock: socket.socket | None = None
        self._rx_buf = bytearray()

    def __enter__(self) -> WifiShellClient:
        self.connect()
        return self

    def __exit__(self, *args) -> None:
        self.close()

    def connect(self) -> None:
        self.sock = socket.create_connection((self.host, self.port), timeout=self.timeout)
        self.sock.settimeout(self.timeout)
        self._rx_buf.clear()

    def close(self) -> None:
        if self.sock is not None:
            try:
                self.sock.sendall(b"QUIT\n")
            except OSError:
                pass
            try:
                self.sock.close()
            except OSError:
                pass
            self.sock = None

    def _readline(self) -> str:
        assert self.sock is not None
        while True:
            idx = self._rx_buf.find(b"\n")
            if idx != -1:
                line = bytes(self._rx_buf[:idx]).decode("utf-8", errors="replace").rstrip("\r")
                del self._rx_buf[: idx + 1]
                return line
            chunk = self.sock.recv(4096)
            if not chunk:
                if self._rx_buf:
                    rem = bytes(self._rx_buf).decode("utf-8", errors="replace").rstrip("\r")
                    self._rx_buf.clear()
                    return rem
                raise ConnectionError("remote closed connection")
            self._rx_buf.extend(chunk)

    def _read_exact(self, n: int) -> bytes:
        assert self.sock is not None
        while len(self._rx_buf) < n:
            chunk = self.sock.recv(max(4096, n - len(self._rx_buf)))
            if not chunk:
                raise ConnectionError(f"short read: got {len(self._rx_buf)}/{n}")
            self._rx_buf.extend(chunk)
        data = bytes(self._rx_buf[:n])
        del self._rx_buf[:n]
        return data

    def ping(self) -> str:
        assert self.sock is not None
        self.sock.sendall(b"PING\n")
        resp = self._readline()
        if not resp.startswith("OK PONG"):
            raise RuntimeError(f"PING failed: {resp}")
        return resp

    def exec_cmd(self, cmd: str, stream_out: bool = False) -> tuple[int, bytes]:
        assert self.sock is not None
        self.sock.sendall(f"EXEC {cmd.strip()}\n".encode("utf-8"))
        chunks: list[bytes] = []
        while True:
            hdr = self._readline()
            if hdr.startswith("OUT "):
                n = int(hdr.split()[1])
                data = self._read_exact(n)
                chunks.append(data)
                if stream_out:
                    sys.stdout.buffer.write(data)
                    sys.stdout.buffer.flush()
            elif hdr.startswith("EXIT "):
                return int(hdr.split()[1]), b"".join(chunks)
            elif hdr.startswith("ERR "):
                raise RuntimeError(f"EXEC error: {hdr}")
            else:
                raise RuntimeError(f"unexpected EXEC reply: {hdr!r}")

    def put_file(self, local_path: Path, remote_path: str) -> tuple[int, int]:
        assert self.sock is not None
        data = local_path.read_bytes()
        crc = zlib.crc32(data) & 0xFFFFFFFF
        self.sock.sendall(f"PUT {remote_path} {len(data)} {crc:08x}\n".encode("utf-8"))
        ready = self._readline()
        if ready != "READY":
            raise RuntimeError(f"PUT rejected: {ready}")
        self.sock.sendall(data)
        resp = self._readline()
        if not resp.startswith("OK "):
            raise RuntimeError(f"PUT failed: {resp}")
        parts = resp.split()
        return int(parts[1]), int(parts[2], 16)

    def get_file(self, remote_path: str, local_path: Path | None = None) -> tuple[bytes, int]:
        assert self.sock is not None
        self.sock.sendall(f"GET {remote_path}\n".encode("utf-8"))
        parts: list[bytes] = []
        while True:
            hdr = self._readline()
            if hdr.startswith("OUT "):
                n = int(hdr.split()[1])
                parts.append(self._read_exact(n))
            elif hdr.startswith("END "):
                toks = hdr.split()
                exp_len = int(toks[1])
                exp_crc = int(toks[2], 16)
                blob = b"".join(parts)
                calc_crc = zlib.crc32(blob) & 0xFFFFFFFF
                if len(blob) != exp_len or calc_crc != exp_crc:
                    raise RuntimeError(
                        f"GET verify mismatch: len={len(blob)}/{exp_len}, crc={calc_crc:08x}/{exp_crc:08x}"
                    )
                if local_path is not None:
                    local_path.parent.mkdir(parents=True, exist_ok=True)
                    local_path.write_bytes(blob)
                return blob, calc_crc
            elif hdr.startswith("ERR "):
                raise RuntimeError(f"GET error: {hdr}")
            else:
                raise RuntimeError(f"unexpected GET reply: {hdr!r}")

    def reboot(self) -> str:
        assert self.sock is not None
        self.sock.sendall(b"REBOOT\n")
        return self._readline()


def wait_for_camera(host: str, port: int, max_wait_s: float = 45.0) -> str:
    deadline = time.monotonic() + max_wait_s
    time.sleep(3.0)
    last_err: Exception | None = None
    while time.monotonic() < deadline:
        try:
            with WifiShellClient(host, port, timeout=3.0) as cli:
                return cli.ping()
        except Exception as exc:
            last_err = exc
            time.sleep(1.0)
    raise TimeoutError(f"camera {host}:{port} not back within {max_wait_s:.0f}s: {last_err}")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="ZV-E10 Wi-Fi Debug Shell 客户端")
    parser.add_argument("--host", default=DEFAULT_HOST, help=f"相机 IP (默认 {DEFAULT_HOST})")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT, help=f"端口 (默认 {DEFAULT_PORT})")
    parser.add_argument("--timeout", type=float, default=15.0, help="超时秒数")

    sub = parser.add_subparsers(dest="subcmd")
    sub.add_parser("ping", help="测试 Wi-Fi Shell 连通性")

    p_sh = sub.add_parser("sh", help="执行单条 Shell 命令")
    p_sh.add_argument("command", help="要执行的 Shell 命令")

    sub.add_parser("repl", help="进入交互式 Shell")

    p_push = sub.add_parser("push", help="推送本地文件至相机 (libzve10plugin*.so 默认推至 /log/libzve10plugin.so)")
    p_push.add_argument("local_file", type=Path)
    p_push.add_argument("remote_path", nargs="?", default=None)
    p_push.add_argument("--no-verify", action="store_true", help="跳过 .so ELF/ABI 校验")
    p_push.add_argument("--reboot", action="store_true", help="推送后重启相机")
    p_push.add_argument("--wait", action="store_true", help="重启后等待 Wi-Fi 重连")

    p_pull = sub.add_parser("pull", help="从相机拉取文件")
    p_pull.add_argument("remote_path")
    p_pull.add_argument("local_file", nargs="?", type=Path, default=None)

    p_reb = sub.add_parser("reboot", help="重启相机")
    p_reb.add_argument("--wait", action="store_true", help="等待重启后重连")

    args = parser.parse_args(argv)

    if args.subcmd == "ping":
        with WifiShellClient(args.host, args.port, args.timeout) as cli:
            print(cli.ping())
        return 0

    if args.subcmd == "sh":
        with WifiShellClient(args.host, args.port, args.timeout) as cli:
            rc, _ = cli.exec_cmd(args.command, stream_out=True)
        return rc

    if args.subcmd == "push":
        lp: Path = args.local_file
        if not lp.is_file():
            raise FileNotFoundError(f"local file not found: {lp}")
        rp = args.remote_path
        if rp is None:
            if lp.name.startswith("libzve10plugin") and lp.suffix == ".so":
                rp = "/log/libzve10plugin.so"
            else:
                rp = f"/tmp/{lp.name}"
        if lp.suffix == ".so" and not args.no_verify:
            verifier = Path(__file__).resolve().parent / "verify_elf_abi.py"
            if verifier.is_file():
                subprocess.run([sys.executable, str(verifier), str(lp)], check=True)
        t0 = time.perf_counter()
        with WifiShellClient(args.host, args.port, args.timeout) as cli:
            sz, crc = cli.put_file(lp, rp)
            dt = max(1e-6, time.perf_counter() - t0)
            print(f"{lp} -> {rp} ({sz} B, crc32={crc:08x}, {sz / 1048576.0 / dt:.2f} MB/s)")
            if args.reboot:
                print(cli.reboot())
        if args.reboot and args.wait:
            print(wait_for_camera(args.host, args.port))
        return 0

    if args.subcmd == "pull":
        with WifiShellClient(args.host, args.port, args.timeout) as cli:
            blob, crc = cli.get_file(args.remote_path, args.local_file)
            if args.local_file is None:
                sys.stdout.buffer.write(blob)
                sys.stdout.buffer.flush()
            else:
                print(f"{args.remote_path} -> {args.local_file} ({len(blob)} B, crc32={crc:08x})")
        return 0

    if args.subcmd == "reboot":
        with WifiShellClient(args.host, args.port, args.timeout) as cli:
            print(cli.reboot())
        if args.wait:
            print(wait_for_camera(args.host, args.port))
        return 0

    # 默认交互 REPL
    with WifiShellClient(args.host, args.port, args.timeout) as cli:
        print(cli.ping())
        while True:
            try:
                line = input("zve10# ").strip()
            except (EOFError, KeyboardInterrupt):
                print()
                break
            if not line:
                continue
            if line in ("exit", "quit"):
                break
            rc, _ = cli.exec_cmd(line, stream_out=True)
            if rc != 0:
                print(f"[exit={rc}]")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as exc:
        print(f"error: {exc}", file=sys.stderr)
        raise SystemExit(1)
