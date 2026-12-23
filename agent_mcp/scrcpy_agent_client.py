"""Zero-dependency Python SDK client for `scrcpy --agent-api`.

Connects to a running scrcpy-agent TCP NDJSON+binary endpoint, or can spawn
and manage the `scrcpy.exe` daemon lifecycle automatically.
"""

from __future__ import annotations

import json
import os
from pathlib import Path
import re
import socket
import subprocess
import time
from typing import Any

def _find_scrcpy_exe() -> str:
    env_exe = os.environ.get("SCRCPY_AGENT_EXE")
    if env_exe and os.path.isfile(env_exe):
        return env_exe
    repo_root = Path(__file__).resolve().parent.parent
    candidates = [
        repo_root / "build-agent" / "app" / "scrcpy.exe",
        repo_root / "build-agent" / "app" / "scrcpy",
        repo_root / "scrcpy.exe",
        repo_root / "scrcpy",
    ]
    for c in candidates:
        if c.is_file():
            return str(c)
    import shutil

    return shutil.which("scrcpy") or str(repo_root / "build-agent" / "app" / "scrcpy.exe")


DEFAULT_EXTRA_PATHS = [
    r"C:\msys64\ucrt64\bin",
    os.path.join(os.environ.get("LOCALAPPDATA", ""), r"Android\Sdk\platform-tools"),
]

_READY_RE = re.compile(r"AGENT_API_READY\s+port=(\d+)\s+token=(\S+)")


class AgentApiError(RuntimeError):
    """Raised when scrcpy --agent-api returns an error response."""

    def __init__(self, response: dict[str, Any]):
        self.response = response
        self.code = response.get("error", "UNKNOWN")
        super().__init__(f"{self.code}: {response}")


class ScrcpyAgentClient:
    """Thread-unsafe (single-caller) client for `scrcpy --agent-api`."""

    def __init__(self, host: str = "127.0.0.1", port: int = 27185, token: str = "", timeout: float = 10.0):
        self.host = host
        self.port = port
        self.token = token
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.sock.settimeout(timeout)
        self._buf = b""
        self._next_id = 1
        self.events: list[dict[str, Any]] = []
        self._proc: subprocess.Popen[str] | None = None
        self._spawn_kwargs: dict[str, Any] | None = None
        self._timeout = timeout

        if token:
            self.session_info = self.call("auth", token=token, _allow_reconnect=False)
        else:
            self.session_info = {}

    @classmethod
    def spawn(
        cls,
        *,
        scrcpy_exe: str | None = None,
        serial: str | None = None,
        port: int = 27185,
        token: str | None = None,
        headless: bool = True,
        sandbox: bool = False,
        sandbox_size: str = "720x1280/280",
        allow_packages: str | None = None,
        deny_packages: str | None = None,
        extra_args: list[str] | None = None,
        startup_timeout: float = 15.0,
    ) -> "ScrcpyAgentClient":
        """Spawn scrcpy with --agent-api and return an authenticated client."""
        exe = scrcpy_exe or _find_scrcpy_exe()
        args = [
            exe,
            f"--agent-api=127.0.0.1:{port}",
            "--no-audio",
        ]
        if serial:
            args += ["--serial", serial]
        if token:
            args += ["--agent-token", token]
        if headless:
            args.append("--no-window")
        if sandbox:
            args += [f"--new-display={sandbox_size}", "--display-ime-policy=local"]
        if allow_packages:
            args += [f"--agent-allow-packages={allow_packages}"]
        if deny_packages:
            args += [f"--agent-deny-packages={deny_packages}"]
        if extra_args:
            args += extra_args

        env = os.environ.copy()
        prefix = [p for p in DEFAULT_EXTRA_PATHS if p and os.path.isdir(p)]
        if prefix:
            env["PATH"] = os.pathsep.join(prefix + [env.get("PATH", "")])

        proc = subprocess.Popen(
            args,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            encoding="utf-8",
            errors="replace",
            env=env,
        )

        deadline = time.monotonic() + startup_timeout
        ready_port = port
        ready_token = token or ""
        recent_lines: list[str] = []
        assert proc.stdout is not None

        while time.monotonic() < deadline:
            if proc.poll() is not None:
                tail = "\n".join(recent_lines[-20:])
                raise RuntimeError(f"scrcpy exited early (code={proc.returncode}):\n{tail}")
            line = proc.stdout.readline()
            if not line:
                time.sleep(0.05)
                continue
            recent_lines.append(line.rstrip())
            m = _READY_RE.search(line)
            if m:
                ready_port = int(m.group(1))
                ready_token = m.group(2)
                break
        else:
            proc.terminate()
            tail = "\n".join(recent_lines[-20:])
            raise TimeoutError(f"Timed out waiting for AGENT_API_READY:\n{tail}")

        # Wait briefly for the first decoded frame so width/height are populated
        client = cls("127.0.0.1", ready_port, ready_token)
        client._proc = proc
        client._spawn_kwargs = {
            "scrcpy_exe": scrcpy_exe,
            "serial": serial,
            "port": port,
            "token": token,
            "headless": headless,
            "sandbox": sandbox,
            "sandbox_size": sandbox_size,
            "allow_packages": allow_packages,
            "deny_packages": deny_packages,
            "extra_args": extra_args,
            "startup_timeout": startup_timeout,
        }
        end_wait = time.monotonic() + 3.0
        while time.monotonic() < end_wait:
            info = client.device_info()
            if info.get("has_frame"):
                client.session_info.update(info)
                break
            time.sleep(0.05)
        return client

    def _read_line(self) -> dict[str, Any]:
        while True:
            idx = self._buf.find(b"\n")
            if idx != -1:
                raw = self._buf[:idx]
                self._buf = self._buf[idx + 1 :]
                return json.loads(raw.decode("utf-8"))
            chunk = self.sock.recv(65536)
            if not chunk:
                raise ConnectionError("scrcpy --agent-api closed connection")
            self._buf += chunk

    def _read_exact(self, n: int) -> bytes:
        while len(self._buf) < n:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise ConnectionError("scrcpy --agent-api closed during binary read")
            self._buf += chunk
        data = self._buf[:n]
        self._buf = self._buf[n:]
        return data

    def reconnect(self) -> None:
        """Reconnect to the daemon (respawning if we own the process and it exited)."""
        try:
            self.sock.close()
        except OSError:
            pass
        self._buf = b""

        if self._proc is not None and self._proc.poll() is not None and self._spawn_kwargs is not None:
            fresh = ScrcpyAgentClient.spawn(**self._spawn_kwargs)
            self.sock = fresh.sock
            self.port = fresh.port
            self.token = fresh.token
            self._proc = fresh._proc
            self.session_info = fresh.session_info
            return

        self.sock = socket.create_connection((self.host, self.port), timeout=self._timeout)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.sock.settimeout(self._timeout)
        if self.token:
            self.session_info = self.call("auth", token=self.token, _allow_reconnect=False)

    def call(
        self,
        cmd: str,
        *,
        raise_on_error: bool = True,
        _allow_reconnect: bool = True,
        **kwargs: Any,
    ) -> dict[str, Any]:
        cid = self._next_id
        self._next_id += 1
        payload = {"id": cid, "cmd": cmd, **kwargs}
        raw_req = (json.dumps(payload, ensure_ascii=False) + "\n").encode("utf-8")
        try:
            self.sock.sendall(raw_req)
            while True:
                msg = self._read_line()
                if msg.get("id") == cid:
                    if raise_on_error and not msg.get("ok"):
                        raise AgentApiError(msg)
                    return msg
                if "event" in msg:
                    self.events.append(msg)
                    if len(self.events) > 200:
                        del self.events[:-100]
        except (ConnectionError, OSError):
            if not _allow_reconnect:
                raise
            self.reconnect()
            return self.call(cmd, raise_on_error=raise_on_error, _allow_reconnect=False, **kwargs)

    # --- High-level API ---

    def device_info(self) -> dict[str, Any]:
        return self.call("device.info")

    def grab_frame(self, fmt: str = "mjpeg", quality: int = 80) -> tuple[dict[str, Any], bytes]:
        resp = self.call("frame.grab", format=fmt, quality=quality)
        data = self._read_exact(int(resp["binary_len"]))
        return resp, data

    def ui_dump(
        self,
        max_nodes: int = 250,
        max_depth: int = 20,
        include_invisible: bool = False,
        timeout_ms: int = 3000,
    ) -> tuple[dict[str, Any], dict[str, Any]]:
        resp = self.call(
            "ui.dump",
            max_nodes=max_nodes,
            max_depth=max_depth,
            include_invisible=include_invisible,
            timeout_ms=timeout_ms,
        )
        raw = self._read_exact(int(resp["binary_len"])) if resp.get("binary_len") else b"{}"
        return resp, json.loads(raw.decode("utf-8"))

    def observe(
        self,
        *,
        settle_quiet_ms: int = 0,
        settle_timeout_ms: int = 1500,
        quality: int = 80,
        max_nodes: int = 250,
        max_depth: int = 20,
        include_ui: bool = True,
    ) -> dict[str, Any]:
        """Atomic-ish fast observation: optional smart settle + JPEG frame + compact UI tree."""
        if settle_quiet_ms > 0:
            self.wait_stable(quiet_ms=settle_quiet_ms, timeout_ms=settle_timeout_ms)
        frame_meta, frame_bytes = self.grab_frame("mjpeg", quality=quality)
        ui_meta: dict[str, Any] = {}
        ui_tree: dict[str, Any] = {}
        if include_ui:
            ui_meta, ui_tree = self.ui_dump(max_nodes=max_nodes, max_depth=max_depth)
        return {
            "frame_id": frame_meta.get("frame_id"),
            "width": frame_meta.get("width"),
            "height": frame_meta.get("height"),
            "changed_ratio": frame_meta.get("changed_ratio"),
            "roi": frame_meta.get("roi"),
            "image_bytes": frame_bytes,
            "ui_meta": ui_meta,
            "ui_tree": ui_tree,
        }

    def wait_change(self, since_frame_id: int, timeout_ms: int = 2000, min_diff: float = 0.005) -> dict[str, Any]:
        return self.call("frame.wait_change", since_frame_id=since_frame_id, timeout_ms=timeout_ms, min_diff=min_diff)

    def wait_stable(self, quiet_ms: int = 150, timeout_ms: int = 3000, max_diff: float = 0.01) -> dict[str, Any]:
        return self.call("frame.wait_stable", quiet_ms=quiet_ms, timeout_ms=timeout_ms, max_diff=max_diff)

    def wait_ready(
        self,
        *,
        expect_package: str | None = None,
        min_nodes: int = 8,
        quiet_ms: int = 200,
        timeout_ms: int = 8000,
        poll_interval: float = 0.15,
    ) -> dict[str, Any]:
        """Wait until both UI content is populated (not a splash screen) and pixels settle."""
        deadline = time.monotonic() + (timeout_ms / 1000.0)
        last_meta: dict[str, Any] = {}
        last_tree: dict[str, Any] = {}
        while time.monotonic() < deadline:
            last_meta, last_tree = self.ui_dump(max_nodes=250, max_depth=25)
            pkg = last_tree.get("pkg", "")
            cnt = int(last_tree.get("count", 0))
            pkg_ok = (expect_package is None) or (pkg == expect_package)
            if pkg_ok and cnt >= min_nodes:
                self.wait_stable(quiet_ms=quiet_ms, timeout_ms=1200, max_diff=0.015)
                last_meta, last_tree = self.ui_dump(max_nodes=250, max_depth=25)
                return {"ready": True, "package": last_tree.get("pkg", ""), "count": last_tree.get("count", 0), "ui_meta": last_meta, "ui_tree": last_tree}
            time.sleep(poll_interval)
        return {"ready": False, "package": last_tree.get("pkg", ""), "count": last_tree.get("count", 0), "ui_meta": last_meta, "ui_tree": last_tree}

    def action_sync(self, timeout_ms: int = 2000) -> dict[str, Any]:
        return self.call("action.sync", timeout_ms=timeout_ms)

    def tap(
        self,
        x: int,
        y: int,
        *,
        duration_ms: int = 40,
        times: int = 1,
        delay_ms: int = 60,
        expect_frame_id: int | None = None,
        sync: bool = False,
    ) -> dict[str, Any]:
        kwargs: dict[str, Any] = {"x": int(x), "y": int(y), "duration_ms": int(duration_ms), "times": int(times), "delay_ms": int(delay_ms)}
        if expect_frame_id is not None:
            kwargs["expect_frame_id"] = int(expect_frame_id)
        resp = self.call("input.tap", **kwargs)
        if sync:
            resp["ack"] = self.action_sync()
        return resp

    def swipe(
        self,
        x1: int,
        y1: int,
        x2: int,
        y2: int,
        duration_ms: int = 300,
        *,
        expect_frame_id: int | None = None,
        sync: bool = False,
    ) -> dict[str, Any]:
        kwargs: dict[str, Any] = {"x1": int(x1), "y1": int(y1), "x2": int(x2), "y2": int(y2), "duration_ms": int(duration_ms)}
        if expect_frame_id is not None:
            kwargs["expect_frame_id"] = int(expect_frame_id)
        resp = self.call("input.swipe", **kwargs)
        if sync:
            resp["ack"] = self.action_sync()
        return resp

    def input_text(self, text: str, clear: bool = False, method: str = "auto") -> dict[str, Any]:
        if clear:
            return self.call("input.replace_text", text=text)
        return self.call("input.text", text=text, clear=False, method=method)

    def press_key(self, keycode: int, meta_state: int = 0, sync: bool = False) -> dict[str, Any]:
        resp = self.call("input.key", keycode=int(keycode), meta_state=int(meta_state))
        if sync:
            resp["ack"] = self.action_sync()
        return resp

    def start_app(self, package: str) -> dict[str, Any]:
        return self.call("app.start", package=package)

    def set_clipboard(self, text: str, paste: bool = False) -> dict[str, Any]:
        return self.call("clip.set", text=text, paste=paste)

    def rotate_display(self) -> dict[str, Any]:
        return self.call("display.rotate")

    def resize_display(self, width: int, height: int) -> dict[str, Any]:
        return self.call("display.resize", width=int(width), height=int(height))

    def set_screen_power(self, on: bool) -> dict[str, Any]:
        return self.call("screen.power", on=bool(on))

    def pause(self) -> dict[str, Any]:
        """Pause agent actions (same state as human clicking the mirror window)."""
        return self.call("agent.pause")

    def resume(self) -> dict[str, Any]:
        """Resume agent actions after a pause or human takeover."""
        return self.call("agent.resume")

    def assert_state(
        self,
        *,
        expect_package: str | None = None,
        expect_text: str | None = None,
        expect_changed_since: int | None = None,
    ) -> dict[str, Any]:
        """Deterministic verifier to close the 'done' vs 'actually done' gap."""
        obs = self.observe(include_ui=True)
        ui_tree = obs["ui_tree"]
        pkg = ui_tree.get("pkg", "")
        checks: dict[str, bool] = {}

        if expect_package is not None:
            checks["package_match"] = pkg == expect_package

        if expect_text is not None:
            needle = expect_text.lower()
            found = any(
                needle in str(n[1]).lower() or needle in str(n[2]).lower() or needle in str(n[3]).lower()
                for n in ui_tree.get("nodes", [])
                if isinstance(n, list) and len(n) >= 4
            )
            checks["text_present"] = found

        if expect_changed_since is not None:
            checks["frame_changed"] = int(obs["frame_id"] or 0) > expect_changed_since

        ok = all(checks.values()) if checks else True
        return {
            "ok": ok,
            "checks": checks,
            "frame_id": obs["frame_id"],
            "package": pkg,
            "sparse_tree": ui_tree.get("sparse", False),
            "node_count": ui_tree.get("count", 0),
        }

    def close(self) -> None:
        try:
            self.sock.close()
        except OSError:
            pass
        if self._proc is not None:
            try:
                self._proc.terminate()
                self._proc.wait(timeout=3.0)
            except Exception:
                try:
                    self._proc.kill()
                except Exception:
                    pass
            self._proc = None

    def __enter__(self) -> "ScrcpyAgentClient":
        return self

    def __exit__(self, *_: Any) -> None:
        self.close()
