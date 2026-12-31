"""Emit a deterministic offline transcript for a fictional checkout application."""

import json
from pathlib import Path
import sys


def checkout():
    def event(stream, direction="received", **fields):
        protocol = "websocket" if stream == "cart" else "sse"
        return json.dumps(dict(format="events-v1", protocol=protocol, stream=stream,
                               direction=direction, **fields), separators=(",", ":"))

    yield event("cart", "sent", at="2026-01-02T10:00:00Z", data="add item",
                url="https://OMIT_URL.invalid", headers={"note": "OMIT_HEADER"})
    yield event("shipping", at="2026-01-02T11:00:00.100+01:00", data="standard\nexpress")
    yield event("cart", at="1998-01-02T00:00:00Z", data="OMIT_CART")
    yield event("shipping")
    yield event("cart", "sent", data="", at="2026-01-02T10:00:02Z")
    yield event("shipping", data="OMIT_PARTIAL", end="2026-01-02T10:00:03.123456789Z")
    yield event("cart", data="OMIT_BINARY", encoding="base64", end="2026-01-02T11:00:04+01:00")


if __name__ == "__main__":
    output = ("\n".join(checkout()) + "\n").encode()
    if sys.argv[1:] == ["--check"]:
        if output != Path(__file__).with_name("checkout.jsonl").read_bytes():
            raise SystemExit("checkout fixture differs from application output")
    else:
        sys.stdout.buffer.write(output)
