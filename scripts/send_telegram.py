#!/usr/bin/env python3
"""Send build artifacts (APK / firmware .bin) or a status message to Telegram.

Reads TG_BOT_TOKEN and TG_CHAT_ID from environment variables or from `.env`
in the repository root (falling back to the main worktree's `.env` when run
from a secondary git worktree such as esp32p4-lite-split).

Usage:
    python scripts/send_telegram.py file1.bin [file2.apk ...] [-c "caption"]
    python scripts/send_telegram.py --message "Build ready"
"""

from __future__ import annotations

import argparse
import json
import mimetypes
import os
import subprocess
import sys
import urllib.error
import urllib.request
import uuid
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def _candidate_env_files() -> list[Path]:
    paths = [ROOT / ".env"]
    try:
        out = subprocess.check_output(
            ["git", "-C", str(ROOT), "rev-parse", "--git-common-dir"],
            stderr=subprocess.DEVNULL,
            text=True,
        ).strip()
        if out:
            common = Path(out)
            if not common.is_absolute():
                common = (ROOT / common).resolve()
            # Main worktree root is the parent of `.git`.
            main_root = common.parent if common.name == ".git" else common
            env_p = main_root / ".env"
            if env_p not in paths:
                paths.append(env_p)
    except Exception:
        pass
    return paths


def _load_env() -> dict[str, str]:
    vals: dict[str, str] = {}
    for p in _candidate_env_files():
        if not p.is_file():
            continue
        for raw in p.read_text(encoding="utf-8", errors="ignore").splitlines():
            line = raw.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            k, v = line.split("=", 1)
            k = k.strip()
            v = v.strip().strip('"').strip("'")
            if k and v and k not in vals:
                vals[k] = v
    for k in ("TG_BOT_TOKEN", "TG_CHAT_ID"):
        if os.environ.get(k):
            vals[k] = os.environ[k].strip()
    return vals


def _api_json(token: str, method: str, payload: dict | None = None) -> dict:
    url = f"https://api.telegram.org/bot{token}/{method}"
    data = json.dumps(payload).encode("utf-8") if payload is not None else None
    req = urllib.request.Request(
        url,
        data=data,
        headers={"Content-Type": "application/json"} if data else {},
    )
    try:
        with urllib.request.urlopen(req, timeout=60) as resp:
            return json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        body = e.read().decode("utf-8", errors="ignore")
        raise RuntimeError(f"Telegram {method} HTTP {e.code}: {body}") from None
    except urllib.error.URLError as e:
        raise RuntimeError(f"Telegram {method} network error: {e.reason}") from None


def _detect_chat_id(token: str) -> str | None:
    res = _api_json(token, "getUpdates")
    if not res.get("ok"):
        return None
    for upd in reversed(res.get("result", [])):
        msg = upd.get("message") or upd.get("channel_post") or upd.get("edited_message")
        if msg and "chat" in msg and "id" in msg["chat"]:
            return str(msg["chat"]["id"])
    return None


def _send_document(token: str, chat_id: str, path: Path, caption: str | None) -> None:
    boundary = f"----AgyTgBoundary{uuid.uuid4().hex}"
    parts: list[bytes] = []

    def add_field(name: str, value: str) -> None:
        parts.append(
            f"--{boundary}\r\n"
            f'Content-Disposition: form-data; name="{name}"\r\n\r\n'
            f"{value}\r\n".encode("utf-8")
        )

    add_field("chat_id", chat_id)
    if caption:
        add_field("caption", caption[:1024])

    ctype = mimetypes.guess_type(path.name)[0] or "application/octet-stream"
    file_bytes = path.read_bytes()
    parts.append(
        (
            f"--{boundary}\r\n"
            f'Content-Disposition: form-data; name="document"; filename="{path.name}"\r\n'
            f"Content-Type: {ctype}\r\n\r\n"
        ).encode("utf-8")
        + file_bytes
        + b"\r\n"
    )
    parts.append(f"--{boundary}--\r\n".encode("utf-8"))
    body = b"".join(parts)

    url = f"https://api.telegram.org/bot{token}/sendDocument"
    req = urllib.request.Request(
        url,
        data=body,
        headers={"Content-Type": f"multipart/form-data; boundary={boundary}"},
    )
    try:
        with urllib.request.urlopen(req, timeout=180) as resp:
            res = json.loads(resp.read().decode("utf-8"))
            if not res.get("ok"):
                raise RuntimeError(f"Telegram sendDocument failed: {res}")
    except urllib.error.HTTPError as e:
        err_body = e.read().decode("utf-8", errors="ignore")
        raise RuntimeError(
            f"Telegram sendDocument HTTP {e.code} for {path.name}: {err_body}"
        ) from None
    except urllib.error.URLError as e:
        raise RuntimeError(
            f"Telegram sendDocument network error for {path.name}: {e.reason}"
        ) from None


def main() -> int:
    parser = argparse.ArgumentParser(description="Send build artifacts to Telegram.")
    parser.add_argument("files", nargs="*", help="Files to upload as documents")
    parser.add_argument("-c", "--caption", default="", help="Caption for the first file")
    parser.add_argument("-m", "--message", default="", help="Text message to send")
    args = parser.parse_args()

    if not args.files and not args.message:
        parser.error("provide at least one file or --message")

    env = _load_env()
    token = env.get("TG_BOT_TOKEN", "")
    if not token:
        print("send_telegram: TG_BOT_TOKEN not set in .env or environment", file=sys.stderr)
        return 1

    chat_id = env.get("TG_CHAT_ID", "")
    if not chat_id:
        chat_id = _detect_chat_id(token) or ""
        if not chat_id:
            print(
                "send_telegram: TG_CHAT_ID not set and getUpdates returned no chats — "
                "send /start to your bot first.",
                file=sys.stderr,
            )
            return 1
        print(f"send_telegram: auto-detected TG_CHAT_ID={chat_id}")

    if args.message:
        res = _api_json(token, "sendMessage", {"chat_id": chat_id, "text": args.message})
        if not res.get("ok"):
            print(f"send_telegram: sendMessage failed: {res}", file=sys.stderr)
            return 1
        print("send_telegram: message sent")

    for i, raw in enumerate(args.files):
        p = Path(raw)
        if not p.is_file():
            print(f"send_telegram: file not found: {p}", file=sys.stderr)
            return 1
        size_mb = p.stat().st_size / (1024 * 1024)
        if size_mb > 49.5:
            print(
                f"send_telegram: skipping {p.name} ({size_mb:.1f} MB exceeds 50 MB Bot API limit)",
                file=sys.stderr,
            )
            continue
        cap = args.caption if i == 0 else None
        print(f"send_telegram: uploading {p.name} ({size_mb:.2f} MB)...")
        _send_document(token, chat_id, p, cap)
        print(f"send_telegram: sent {p.name}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
