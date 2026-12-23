# Copyright 2026 Google LLC
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""High-speed Android device driver backed by `scrcpy --agent-api`.

Replaces slow `adb shell input`, `screencap -p` (~1.2s), `uiautomator dump`
(~2.2s), and fixed `sleep(0.3)` settling with a persistent scrcpy control +
video + warm UiAutomation session (~10ms full observation, ~1.2ms input ACK).

Falls back cleanly to `AndroidAdbDriver` for shell/stop_app/recording or if
scrcpy-agent is unavailable.
"""

from __future__ import annotations

import asyncio
import base64
import os
import sys
from typing import Any, Literal

from adbutils import AdbClient
from artemis.drivers.android.adb_driver import ANDROID_KEYCODE_MAP, AndroidAdbDriver
from artemis.drivers.base import KeyCode, ScreenData, SwipeDirection
from artemis.utils.ui_filter import filter_ui_hierarchy
from third_party.mobile_use.utils.logger import get_logger

logger = get_logger(__name__)

def _load_agent_client_cls():
    candidates = [
        os.environ.get("SCRCPY_AGENT_MCP_DIR", ""),
        os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "..", "scrcpy", "agent_mcp"),
        os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "agent_mcp"),
    ]
    for mcp_dir in candidates:
        if mcp_dir and os.path.isdir(mcp_dir):
            if mcp_dir not in sys.path:
                sys.path.insert(0, mcp_dir)
            break
    from scrcpy_agent_client import ScrcpyAgentClient

    return ScrcpyAgentClient


def _compact_nodes_to_elements(nodes: list[Any]) -> list[dict[str, Any]]:
    """Convert scrcpy-agent compact array nodes to ARTEMIS element dicts.

    Input format per node:
        [idx, text, desc, resource_id, class_short, [x1, y1, x2, y2], flags]
    """
    elements: list[dict[str, Any]] = []
    for n in nodes:
        if not isinstance(n, list) or len(n) < 7:
            continue
        _, text, desc, rid, cls_name, bounds, flags = n[:7]
        if not isinstance(bounds, list) or len(bounds) != 4:
            continue
        x1, y1, x2, y2 = bounds
        flags_i = int(flags)
        elements.append(
            {
                "text": text or "",
                "content_description": desc or "",
                "resource_id": rid or "",
                "class": cls_name or "",
                "bounds": f"[{x1},{y1},{x2},{y2}]",
                "center": [(x1 + x2) // 2, (y1 + y2) // 2],
                "clickable": bool(flags_i & 1),
                "scrollable": bool(flags_i & 2),
                "editable": bool(flags_i & 4),
                "checkable": bool(flags_i & 8),
                "checked": bool(flags_i & 16),
                "focused": bool(flags_i & 32),
                "enabled": bool(flags_i & 64),
            }
        )
    return elements


class ScrcpyDriver(AndroidAdbDriver):
    """Turbo Android driver using `scrcpy --agent-api` with ADB fallback."""

    def __init__(
        self,
        device_id: str,
        adb_client: AdbClient,
        ui_adb_client: Any = None,
        width: int = 1080,
        height: int = 2400,
    ):
        super().__init__(
            device_id=device_id,
            adb_client=adb_client,
            ui_adb_client=ui_adb_client,
            width=width,
            height=height,
        )
        self._agent: Any = None
        self._last_frame_id: int | None = None
        self._lock = asyncio.Lock()

    def _ensure_agent_sync(self):
        if self._agent is not None:
            return self._agent
        cls = _load_agent_client_cls()
        port = int(os.environ.get("SCRCPY_AGENT_PORT", "27185"))
        token = os.environ.get("SCRCPY_AGENT_TOKEN") or None
        if token and os.environ.get("SCRCPY_AGENT_ATTACH") == "1":
            self._agent = cls("127.0.0.1", port, token)
        else:
            self._agent = cls.spawn(
                serial=self._device_id,
                port=port,
                token=token,
                headless=os.environ.get("SCRCPY_WINDOW") != "1",
                sandbox=os.environ.get("SCRCPY_SANDBOX") == "1",
                allow_packages=os.environ.get("SCRCPY_ALLOW_PACKAGES") or None,
                deny_packages=os.environ.get("SCRCPY_DENY_PACKAGES") or None,
            )
        info = self._agent.device_info()
        if info.get("width"):
            self._width = int(info["width"])
        if info.get("height"):
            self._height = int(info["height"])
        logger.info(
            f"[ScrcpyDriver] Connected to {self._device_id} "
            f"({self._width}x{self._height}) via --agent-api"
        )
        return self._agent

    async def connect(self) -> None:
        await super().connect()
        try:
            async with self._lock:
                await asyncio.to_thread(self._ensure_agent_sync)
        except Exception as e:
            logger.warning(
                f"[ScrcpyDriver] Failed to start --agent-api ({e}); falling back to ADB"
            )
            self._agent = None

    async def disconnect(self) -> None:
        async with self._lock:
            if self._agent is not None:
                try:
                    await asyncio.to_thread(self._agent.close)
                except Exception:
                    pass
                self._agent = None
        await super().disconnect()

    async def get_screen_data(self, skip_settling: bool = False) -> ScreenData:
        async with self._lock:
            if self._agent is not None:
                try:
                    quiet_ms = 0 if skip_settling else 120
                    obs = await asyncio.to_thread(
                        self._agent.observe,
                        settle_quiet_ms=quiet_ms,
                        settle_timeout_ms=1500,
                        quality=80,
                        include_ui=True,
                    )
                    self._last_frame_id = obs.get("frame_id")
                    img_bytes = obs["image_bytes"]
                    w = int(obs.get("width") or self._width)
                    h = int(obs.get("height") or self._height)
                    self._width, self._height = w, h

                    ui_tree = obs.get("ui_tree") or {}
                    raw_elements = _compact_nodes_to_elements(ui_tree.get("nodes", []))
                    clean_elements = filter_ui_hierarchy(
                        raw_elements, screen_width=w, screen_height=h
                    )

                    return ScreenData(
                        screenshot_bytes=img_bytes,
                        screenshot_base64=base64.b64encode(img_bytes).decode("utf-8"),
                        ui_hierarchy_xml=None,
                        ui_elements=clean_elements,
                        width=w,
                        height=h,
                        platform="android",
                    )
                except Exception as e:
                    logger.warning(f"[ScrcpyDriver] observe failed ({e}), falling back to ADB")
        return await super().get_screen_data(skip_settling=skip_settling)

    async def tap(
        self,
        x: int,
        y: int,
        duration_ms: int = 100,
        times: int = 1,
        delay_ms: int = 100,
    ) -> bool:
        async with self._lock:
            if self._agent is not None:
                try:
                    await asyncio.to_thread(
                        self._agent.tap,
                        x,
                        y,
                        duration_ms=duration_ms,
                        times=times,
                        delay_ms=delay_ms,
                        sync=True,
                    )
                    return True
                except Exception as e:
                    logger.warning(f"[ScrcpyDriver] tap failed ({e}), falling back to ADB")
        return await super().tap(x, y, duration_ms=duration_ms, times=times, delay_ms=delay_ms)

    async def swipe(
        self,
        start_x: int,
        start_y: int,
        end_x: int,
        end_y: int,
        duration_ms: int = 800,
    ) -> bool:
        async with self._lock:
            if self._agent is not None:
                try:
                    await asyncio.to_thread(
                        self._agent.swipe,
                        start_x,
                        start_y,
                        end_x,
                        end_y,
                        duration_ms=duration_ms,
                        sync=True,
                    )
                    return True
                except Exception as e:
                    logger.warning(f"[ScrcpyDriver] swipe failed ({e}), falling back to ADB")
        return await super().swipe(start_x, start_y, end_x, end_y, duration_ms=duration_ms)

    async def input_text(self, text: str, clear_existing: bool = True) -> bool:
        async with self._lock:
            if self._agent is not None:
                try:
                    norm = text.replace(r"\r\n", "\n").replace(r"\n", "\n").replace(r"\r", "\n")
                    await asyncio.to_thread(self._agent.input_text, norm, clear=clear_existing)
                    return True
                except Exception as e:
                    logger.warning(f"[ScrcpyDriver] input_text failed ({e}), falling back to ADB")
        return await super().input_text(text, clear_existing=clear_existing)

    async def press_key(self, key: KeyCode | str | int) -> bool:
        async with self._lock:
            if self._agent is not None:
                try:
                    keycode_val: int | str = key
                    if isinstance(key, (KeyCode, str)):
                        key_name = str(key).lower().replace("keycode.", "")
                        keycode_val = ANDROID_KEYCODE_MAP.get(key_name, key)
                    await asyncio.to_thread(self._agent.press_key, int(keycode_val), sync=True)
                    return True
                except Exception as e:
                    logger.warning(f"[ScrcpyDriver] press_key failed ({e}), falling back to ADB")
        return await super().press_key(key)

    async def launch_app(self, package_name: str) -> bool:
        async with self._lock:
            if self._agent is not None:
                try:
                    await asyncio.to_thread(self._agent.start_app, package_name)
                    return True
                except Exception as e:
                    logger.warning(f"[ScrcpyDriver] launch_app failed ({e}), falling back to ADB")
        return await super().launch_app(package_name)

    async def get_current_package(self) -> str | None:
        async with self._lock:
            if self._agent is not None:
                try:
                    _, ui_tree = await asyncio.to_thread(
                        self._agent.ui_dump, max_nodes=8, max_depth=3
                    )
                    pkg = ui_tree.get("pkg")
                    if pkg:
                        return str(pkg)
                except Exception as e:
                    logger.debug(f"[ScrcpyDriver] get_current_package fallback: {e}")
        return await super().get_current_package()
