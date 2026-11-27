#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fake stock Panda Jetpack v2 device for the WebSocket upload tests in test/tools/run.sh.

It listens on 127.0.0.1 and serves the stock v1.0.0 flow: the WebSocket handshake on /ws, then POST /ota with the
image, then the frames of one scenario. It records what it saw in a state file as KEY=value lines, so the test can
assert the client behavior after the client exits. Every socket call has a timeout, so a broken client cannot hang
the test. It uses the standard library only and never touches a real device or the network.

Usage: fake_stock_ws.py --scenario ok|fail|fragment|quiet --state <state file> [--notify <fifo>]
The ready file <state file>.ready holds the TCP port once the server listens. With --notify, the port is also written
to the FIFO, so the test blocks on a notification instead of polling the ready file.

Scenarios:
  ok        one unrelated credential message, one ping, then ota_fw ok:1; reads the pong before the result and the
            restart command after it
  fail      ota_fw ok:0; reads for a restart command, which must not arrive
  fragment  ota_fw ok:1 split across a text frame and a continuation frame, released after the pong; reads the
            restart command
  quiet     no message and no result; reads for a restart command, which must not arrive
"""
import argparse
import base64
import hashlib
import socket
import struct
import sys
import time
from pathlib import Path

# Handshake token that RFC 6455 appends to the client key.
GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
# Message with the credentials the stock device sends to a browser. The client must never print it.
CREDENTIAL = b'{"wifi":{"password":"secret-wifi-pw"},"printer":{"access_code":"secret-access-code"}}'
# Ping payload the client must answer. The result is withheld until that pong arrives, so a client that sends its
# restart before it has the result sends that frame first and the fixture records it.
PING_PAYLOAD = b"stock-ping"
# Successful upload result of the stock updater.
RESULT_OK = b'{"response":{"type":"ota_fw","ok":1}}'
# Failed upload result of the stock updater.
RESULT_FAIL = b'{"response":{"type":"ota_fw","ok":0}}'
# Restart command that only a successful upload may send.
RESTART = b'{"settings":{"reset":1}}'
# WebSocket opcodes used here: continuation, text, close, ping, and pong.
OP_CONT, OP_TEXT, OP_CLOSE, OP_PING, OP_PONG = 0x0, 0x1, 0x8, 0x9, 0xA


def recv_exact(conn, count):
    """Reads exactly count bytes, and raises ConnectionError when the peer closes first."""
    data = bytearray()
    while len(data) < count:
        chunk = conn.recv(count - len(data))
        if not chunk:
            raise ConnectionError("the client closed the connection")
        data += chunk
    return bytes(data)


def read_head(conn):
    """Reads one HTTP head byte by byte from the client, so no request body bytes are consumed with it."""
    data = bytearray()
    while not data.endswith(b"\r\n\r\n"):
        if len(data) > 16384:
            raise ValueError("the HTTP head is too long")
        chunk = conn.recv(1)
        if not chunk:
            raise ConnectionError("the client closed the connection during a head")
        data += chunk
    return bytes(data).decode("iso-8859-1").split("\r\n")


def header_map(lines):
    """Returns a lowercase name to value map of the header lines that follow the request line."""
    headers = {}
    for line in lines[1:]:
        name, sep, value = line.partition(":")
        if sep:
            headers[name.strip().lower()] = value.strip()
    return headers


def handshake(conn):
    """Answers the WebSocket upgrade with 101 and the signed client key."""
    lines = read_head(conn)
    if not lines[0].startswith("GET /ws "):
        raise ValueError(f"expected GET /ws, got {lines[0]!r}")
    headers = header_map(lines)
    key = headers.get("sec-websocket-key", "")
    accept = base64.b64encode(hashlib.sha1((key + GUID).encode("ascii")).digest()).decode("ascii")
    conn.sendall(
        (
            "HTTP/1.1 101 Switching Protocols\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            f"Sec-WebSocket-Accept: {accept}\r\n\r\n"
        ).encode("ascii")
    )


def read_upload(conn):
    """Reads the POST /ota request and body, answers 200, and returns the upload facts."""
    lines = read_head(conn)
    if not lines[0].startswith("POST /ota "):
        raise ValueError(f"expected POST /ota, got {lines[0]!r}")
    headers = header_map(lines)
    length = int(headers.get("content-length", "0"))
    body = recv_exact(conn, length)
    conn.sendall(b"HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
    return {
        "upload_path": lines[0].split()[1],
        "upload_type": headers.get("ota-type", ""),
        "upload_content_type": headers.get("content-type", ""),
        "content_length": length,
        "upload_bytes": len(body),
        "upload_hex": body.hex(),
    }


def send_frame(conn, opcode, payload, final=True):
    """Sends one unmasked server frame of the short form. Every scenario message is at most 125 bytes."""
    if len(payload) > 125:
        raise ValueError("a frame payload must not exceed 125 bytes")
    # Short-form header with the final flag, the opcode, and the payload length.
    header = struct.pack("!BB", (0x80 if final else 0) | opcode, len(payload))
    conn.sendall(header + payload)


def read_frame(conn):
    """Reads one masked client frame and returns its opcode and payload."""
    head = recv_exact(conn, 2)
    opcode = head[0] & 0x0F
    masked = bool(head[1] & 0x80)
    length = head[1] & 0x7F
    if length == 126:
        length = struct.unpack("!H", recv_exact(conn, 2))[0]
    elif length == 127:
        length = struct.unpack("!Q", recv_exact(conn, 8))[0]
    if not masked:
        raise ValueError("a client frame must be masked")
    mask = recv_exact(conn, 4)
    payload = recv_exact(conn, length) if length else b""
    return opcode, bytes(byte ^ mask[index % 4] for index, byte in enumerate(payload))


def await_pong(conn, state):
    """Reads the one frame that answers the ping, and records a restart that arrives before the result."""
    try:
        opcode, payload = read_frame(conn)
    except Exception as exc:  # A closed or stalled connection is a fixture fact, not a crash.
        state["premature"] = type(exc).__name__
        return
    if opcode == OP_PONG and payload == PING_PAYLOAD:
        state["pong"] = "yes"
    elif opcode == OP_TEXT and payload == RESTART:
        state["premature"] = "yes"
    else:
        state["premature"] = "other"


def collect_client_frames(conn, seconds, state):
    """Reads client frames for a bounded time and records the pong and restart commands."""
    end = time.monotonic() + seconds
    conn.settimeout(0.2)
    while time.monotonic() < end:
        try:
            opcode, payload = read_frame(conn)
        except socket.timeout:
            continue
        except OSError:
            break
        state["frames"] = state.get("frames", 0) + 1
        if opcode == OP_PONG:
            state["pong"] = "yes"
        elif opcode == OP_TEXT and payload == RESTART:
            state["reset"] = "yes"
        elif opcode == OP_CLOSE:
            break


def serve(scenario, state_path, notify=None):
    """Runs one scenario and writes the state file. A notify FIFO receives the listening port, which unblocks the test."""
    state = {}
    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", 0))
    listener.listen(2)
    listener.settimeout(10)
    state["port"] = listener.getsockname()[1]
    # Ready file with the listening port, written to a temporary name and renamed so the test never reads it half-written.
    ready = Path(state_path + ".ready")
    Path(str(ready) + ".tmp").write_text(f"{state['port']}\n", encoding="ascii")
    Path(str(ready) + ".tmp").replace(ready)
    if notify:
        # Blocks until the test opens the FIFO for reading, so the server is listening before the test connects.
        with open(notify, "w", encoding="ascii") as fifo:
            fifo.write(f"{state['port']}\n")
    ws = None
    post = None
    try:
        ws, _ = listener.accept()
        ws.settimeout(10)
        handshake(ws)
        post, _ = listener.accept()
        post.settimeout(10)
        state.update(read_upload(post))
        post.close()
        post = None
        state["unrelated"] = "no"
        # The quiet scenario sends nothing: its client may close at its deadline before any send, which would make a
        # broken pipe look like a protocol error. The ok scenario already proves an unrelated message is ignored.
        if scenario == "ok":
            send_frame(ws, OP_TEXT, CREDENTIAL)
            state["unrelated"] = "yes"
        if scenario == "ok":
            send_frame(ws, OP_PING, PING_PAYLOAD)
            # The result is released only after the pong, so the restart of a broken client arrives as the first frame.
            await_pong(ws, state)
            send_frame(ws, OP_TEXT, RESULT_OK)
            collect_client_frames(ws, 3.0, state)
        elif scenario == "fail":
            send_frame(ws, OP_TEXT, RESULT_FAIL)
            collect_client_frames(ws, 2.0, state)
        elif scenario == "fragment":
            send_frame(ws, OP_PING, PING_PAYLOAD)
            await_pong(ws, state)
            half = len(RESULT_OK) // 2
            send_frame(ws, OP_TEXT, RESULT_OK[:half], final=False)
            # A ping between the fragments gates the final fragment: a client that restarts after only the first fragment
            # sends the restart before the pong, which records premature=yes.
            send_frame(ws, OP_PING, PING_PAYLOAD)
            await_pong(ws, state)
            send_frame(ws, OP_CONT, RESULT_OK[half:], final=True)
            collect_client_frames(ws, 2.0, state)
        elif scenario == "quiet":
            collect_client_frames(ws, 3.0, state)
        else:
            raise ValueError(f"unknown scenario {scenario!r}")
    except Exception as exc:  # Any failure is recorded in the state file for the test.
        state["error"] = f"{type(exc).__name__}: {exc}"
    finally:
        for conn in (ws, post):
            if conn is not None:
                conn.close()
        listener.close()
        state.setdefault("reset", "no")
        state.setdefault("pong", "no")
        state.setdefault("premature", "no")
        lines = [f"{key}={value}" for key, value in sorted(state.items())]
        Path(state_path).write_text("\n".join(lines) + "\n", encoding="utf-8")


def main(argv):
    """Parses the arguments and runs the fake device."""
    parser = argparse.ArgumentParser(description="Fake stock Panda Jetpack v2 device for offline tests.")
    parser.add_argument("--scenario", required=True, choices=("ok", "fail", "fragment", "quiet"))
    parser.add_argument("--state", required=True)
    parser.add_argument("--notify")
    args = parser.parse_args(argv)
    serve(args.scenario, args.state, args.notify)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
