#!/usr/bin/env python3
"""Dump a JK-BMS GATT tree and prove which characteristic answers.

Why this tool exists
--------------------
Some JK modules (the older BLE module, C8:47:8C:…, e.g. JK-BD6A20S15P) expose
**two** characteristics inside service 0xFFE0:

    chr 0xFFE2  value 0x10  props 0x04  write-no-response   <- not a frame port
    chr 0xFFE1  value 0x12  props 0x1C  write|write-no-rsp|notify

0xFFE2 comes first in the GATT table, so a client that picks "the first
writable characteristic" sends every 20-byte request into 0xFFE2. Nothing
answers, while the CCCD of 0xFFE1 is subscribed fine — the link *looks*
connected and no data ever arrives. The new BLE module (20:21:11:…) instead has

    chr 0xFFE1  value 0x03  props 0x0C  write|write-no-rsp    (requests)
    chr 0xFFE1  value 0x05  props 0x12  read|notify           (replies)

This script prints the tree with handles and properties, then sends the 0x96
cell-info request to (A) the first writable characteristic — what the old
firmware did — and to (B) 0xFFE1, and counts valid 300-byte replies for each.

    python jk_gatt_dump.py --address AA:BB:CC:DD:EE:FF
    python jk_gatt_dump.py --name JK-B --seconds 4

Expected on an affected pack::

    A) firmware choice: write 0x96 to 0xFFE2 0x0010 ... valid frames: 0
    B) 0xFFE1 target:   write 0x96 to 0xFFE1 0x0012 ... valid frames: 1
    CONFIRMED: 0xFFE1 answers, the firmware's first-writable characteristic
    does not.

Close the JK-BMS phone app first: the BMS accepts one BLE connection.
"""

from __future__ import annotations

import argparse
import asyncio
import sys
from typing import Optional

import jkbms


def _handle_str(obj) -> str:
    h = getattr(obj, "handle", None)
    return f"0x{h:04X}" if isinstance(h, int) else "?"


def _uuid_str(obj) -> str:
    u = getattr(obj, "uuid", "") or "?"
    short = jkbms.uuid16(u)
    return f"0x{short:04X} ({u})" if short is not None else str(u)


def _props_str(ch) -> str:
    return ",".join(sorted(p.lower() for p in (ch.properties or ())))


def dump_tree(services) -> None:
    for svc in services:
        print(f"service {_uuid_str(svc)}  handle {_handle_str(svc)}")
        for ch in svc.characteristics:
            print(f"  chr {_uuid_str(ch)}  handle {_handle_str(ch)}"
                  f"  props {_props_str(ch) or '-'}")
            for dsc in getattr(ch, "descriptors", ()) or ():
                print(f"    dsc {_uuid_str(dsc)}  handle {_handle_str(dsc)}")


def find_service(services, uuid16: int):
    for svc in services:
        if jkbms.uuid16(getattr(svc, "uuid", "") or "") == uuid16:
            return svc
    return None


async def find_address(args) -> Optional[str]:
    print(f"Scanning {args.timeout:.0f} s for JK-BMS devices...", file=sys.stderr)
    hits = await jkbms.scan(args.timeout)
    if not hits:
        return None
    for i, h in enumerate(hits):
        print(f"  [{i}] {h.address}  {h.rssi:4d} dBm  {h.name}", file=sys.stderr)
    if args.name:
        wanted = args.name.upper()
        match = next((h for h in hits if wanted in h.name.upper()), None)
        return match.address if match else None
    return hits[0].address if len(hits) == 1 else None


async def _probe(client, state, ch, label: str, seconds: float) -> int:
    if ch is None:
        print(f"{label}: no target characteristic")
        return 0
    # The reference implementation and the phone app send a Write Command
    # (no response); a Write Request is also accepted by most modules, but the
    # old behaviour of the probe is kept here so both paths are visible.
    needs_response = any(p.lower() == "write" for p in (ch.properties or ()))
    state["frames"].clear()
    state["asm"].reset()
    try:
        await client.write_gatt_char(
            ch,
            jkbms.build_request(jkbms.CMD_CELL_INFO),
            response=needs_response,
        )
    except Exception as exc:  # noqa: BLE001 - report the real reason
        print(f"{label}: write to {_uuid_str(ch)} {_handle_str(ch)} failed: {exc}")
        return 0
    await asyncio.sleep(seconds)
    frames = len(state["frames"])
    print(f"{label}: write 0x96 to {_uuid_str(ch)} {_handle_str(ch)}"
          f" ({'with' if needs_response else 'no'} response) ... valid frames: {frames}")
    return frames


async def _listen(client, service, seconds: float, max_lines: int, poke=None) -> None:
    """Subscribe to every notifying characteristic and dump what really comes.

    This is the part that answers "the firmware says connected and nothing
    happens": either no notification arrives at all (wrong characteristic or
    the BMS is asleep/refusing), or bytes arrive that are not 300-byte JK
    frames (different protocol generation), or valid frames arrive but the
    decoder rejects them (layout/version mismatch).

    ``poke`` is the characteristic a single 0x96 is written to first, because
    an idle BMS does not stream on its own.
    """
    targets = [ch for ch in service.characteristics if jkbms.can_notify(ch)]
    if not targets:
        print("no notifiable characteristic in 0xFFE0", file=sys.stderr)
        return

    stats = {id(ch): {"ch": ch, "count": 0, "bytes": 0, "frames": 0, "last": None}
             for ch in targets}
    assemblers = {id(ch): jkbms.FrameAssembler() for ch in targets}
    lines = 0

    for ch in targets:
        def make_cb(key):
            def cb(_sender, data: bytearray) -> None:
                nonlocal lines
                s = stats[key]
                raw = bytes(data)
                s["count"] += 1
                s["bytes"] += len(raw)
                frames = assemblers[key].feed(raw)
                s["frames"] += len(frames)
                for f in frames:
                    if f[4] == jkbms.TYPE_CELL_INFO:
                        s["last"] = f
                if lines < max_lines:
                    lines += 1
                    head = " ".join(f"{b:02X}" for b in raw[:24])
                    extra = ""
                    if frames:
                        extra = "  <- " + ", ".join(
                            f"frame type 0x{f[4]:02X}" for f in frames)
                    print(f"[{_handle_str(s['ch'])}] {len(raw)} B: {head}{extra}")
            return cb

        try:
            await client.start_notify(ch, make_cb(id(ch)))
        except Exception as exc:  # noqa: BLE001
            print(f"cannot subscribe {_handle_str(ch)}: {exc}", file=sys.stderr)

    print(f"\nlistening {seconds:.0f} s on {len(targets)} characteristic(s) ...")
    if poke is not None:
        try:
            await client.write_gatt_char(
                poke,
                jkbms.build_request(jkbms.CMD_CELL_INFO),
                response=any(p.lower() == "write" for p in (poke.properties or ())),
            )
            print(f"sent one 0x96 to {_uuid_str(poke)} {_handle_str(poke)}")
        except Exception as exc:  # noqa: BLE001
            print(f"0x96 to {_handle_str(poke)} failed: {exc}", file=sys.stderr)
    await asyncio.sleep(seconds)

    print("\nsummary:")
    for s in stats.values():
        ch = s["ch"]
        print(f"  {_uuid_str(ch)} {_handle_str(ch)}: "
              f"{s['count']} notification(s), {s['bytes']} bytes, "
              f"{s['frames']} valid JK frame(s)")
    if not any(s["count"] for s in stats.values()):
        print("  no notification at all — the BMS is not answering this client "
              "(asleep? still connected to the phone app?)")

    for s in stats.values():
        frame = s.get("last")
        if frame is None:
            continue
        try:
            state = jkbms.parse_cell_info(frame)
        except ValueError as exc:
            print(f"\ndecoded from {_handle_str(s['ch'])}: rejected: {exc}")
            continue
        print(f"\ndecoded from {_handle_str(s['ch'])}:")
        print(jkbms.format_state(state))


async def run(args) -> int:
    from bleak import BleakClient

    address = args.address or await find_address(args)
    if not address:
        print("No address to connect to (pass --address, or --name when more "
              "than one JK-BMS is in range).", file=sys.stderr)
        return 2

    print(f"Connecting to {address} ...", file=sys.stderr)
    client = BleakClient(address, timeout=20.0)
    try:
        await client.connect()
        services = client.services
        dump_tree(services)

        service = find_service(services, jkbms.JK_SERVICE_UUID16)
        if service is None:
            print("\nservice 0xFFE0 not found — not a JK-BMS, or another client "
                  "(the phone app) holds the link.", file=sys.stderr)
            return 2

        try:
            notify_ch, jk_write = jkbms.pick_characteristics(service.characteristics)
        except RuntimeError as exc:
            print(f"\nno usable 0xFFE1: {exc}", file=sys.stderr)
            return 3

        if args.listen > 0:
            await _listen(client, service, args.listen, args.max_lines,
                          poke=None if args.no_write else jk_write)
            if args.no_write:
                return 0
            # Hand the characteristics back before the probe path registers its
            # own handler.
            for ch in service.characteristics:
                if jkbms.can_notify(ch):
                    try:
                        await client.stop_notify(ch)
                    except Exception:  # noqa: BLE001
                        pass
            print()

        if args.no_write:
            return 0

        first_writable = next(
            (ch for ch in service.characteristics if jkbms.can_write(ch)), None
        )

        state = {"asm": jkbms.FrameAssembler(), "frames": []}

        def on_notify(_sender, data: bytearray) -> None:
            for frame in state["asm"].feed(bytes(data)):
                if frame[4] == jkbms.TYPE_CELL_INFO:
                    state["frames"].append(frame)

        await client.start_notify(notify_ch, on_notify)
        print(f"\nsubscribed to {_uuid_str(notify_ch)} {_handle_str(notify_ch)}")
        print(f"firmware (old) choice: first writable of the service is "
              f"{_uuid_str(first_writable) if first_writable else 'none'} "
              f"{_handle_str(first_writable) if first_writable else ''}")

        old_hit = await _probe(client, state, first_writable,
                               "A) firmware choice", args.seconds)
        first_handle = getattr(first_writable, "handle", None)
        jk_handle = getattr(jk_write, "handle", None)
        if first_writable is not None and first_handle is not None \
                and first_handle == jk_handle:
            print("   (same characteristic as the 0xFFE1 target — nothing to compare)")
            new_hit = old_hit
        else:
            new_hit = await _probe(client, state, jk_write,
                                   "B) 0xFFE1 target", args.seconds)

        print()
        if old_hit == 0 and new_hit > 0:
            print("CONFIRMED: 0xFFE1 answers, the firmware's first-writable "
                  "characteristic does not.")
            print("The pack is fine; the request was being sent to the wrong "
                  "characteristic.")
        elif new_hit > 0:
            print("Both targets answer: this module has no 0xFFE2 trap.")
        else:
            print("No reply on 0xFFE1 either — the pack may be asleep, still "
                  "connected to another client, or it speaks JK04/another "
                  "protocol (see README).")
        return 0 if new_hit > 0 else 3
    finally:
        try:
            await client.disconnect()
        except Exception:  # noqa: BLE001
            pass


def main() -> int:
    p = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    p.add_argument("--address", "-a", help="BLE address of the BMS")
    p.add_argument("--name", "-n", help="substring of the BMS name (case-insensitive)")
    p.add_argument("--timeout", type=float, default=8.0,
                   help="scan timeout in seconds (default 8)")
    p.add_argument("--seconds", type=float, default=3.0,
                   help="how long to wait for replies after each write (default 3)")
    p.add_argument("--listen", type=float, default=0.0, metavar="SECONDS",
                   help="subscribe to every notifying characteristic and dump "
                        "raw notifications for this long before probing")
    p.add_argument("--max-lines", type=int, default=40,
                   help="with --listen, print at most N notifications (default 40)")
    p.add_argument("--no-write", action="store_true",
                   help="only dump the GATT tree (and --listen); send no requests")
    args = p.parse_args()
    try:
        return asyncio.run(run(args))
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    raise SystemExit(main())
