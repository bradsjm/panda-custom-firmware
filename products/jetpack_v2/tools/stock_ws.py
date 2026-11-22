#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
"""Uploads one app image to the stock Panda Jetpack v2 updater over its WebSocket and HTTP interface.

The stock updater answers POST /ota with HTTP 200 even when the write fails, so the HTTP status proves nothing. The
result arrives on ws://<host>/ws as {"response":{"type":"ota_fw","ok":1}} or "ok":0. The WebSocket also carries Wi-Fi
and printer messages that hold the stored password and access code, so this client never prints a message. It answers
pings, joins continuation frames, masks its own frames, and ignores every message until the ota_fw result.

Usage: stock_ws.py upload <host[:port]> <image>

Network bounds: the connect and handshake allow 10 s each, the image upload allows 300 s of sending with 60 s per
socket wait, and the result deadline is 120 s after the upload ends. The whole run therefore ends within about 600 s.

Exit codes:
  0  the upload succeeded (ok:1) and the restart command was sent
  1  usage error, unreadable image, or a bad timeout value
  2  the WebSocket connection or its handshake failed
  3  the image upload request failed, or POST /ota answered a status other than 200
  4  the stock updater reported a failed write (ok:0), so no restart was sent
  5  no ota_fw result arrived before the result deadline
  6  the WebSocket closed, or a network error ended the wait or the restart send
"""
import base64
import hashlib
import http.client
import json
import os
import socket
import struct
import sys
import time

# Handshake token that RFC 6455 appends to the client key.
GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
# Timeout in seconds for the TCP connect, the handshake answer, and one control frame write.
CONNECT_TIMEOUT = 10.0
# Time budget in seconds for sending the image.
UPLOAD_TIMEOUT = 300.0
# Timeout in seconds for one socket operation of the image upload.
UPLOAD_STALL = 60.0
# Default deadline in seconds for the ota_fw result after the upload ends.
RESULT_TIMEOUT = 120.0
# Environment variable that replaces the result deadline. It exists for tests, which use a short value.
TIMEOUT_ENV = "PANDA_STOCK_WS_TIMEOUT"
# Largest WebSocket handshake answer accepted, in bytes.
MAX_HEAD = 16384
# Size of one image piece written to the upload socket, in bytes.
UPLOAD_CHUNK = 65536
# WebSocket opcodes used here: continuation, text, binary, close, ping, and pong.
OP_CONT, OP_TEXT, OP_BINARY, OP_CLOSE, OP_PING, OP_PONG = 0x0, 0x1, 0x2, 0x8, 0x9, 0xA
# Restart command of the stock firmware. The stock app does not restart by itself after an upload.
RESTART = b'{"settings":{"reset":1}}'


def split_target(target):
    """Splits host[:port] into a host name and a TCP port, with port 80 as the default."""
    # Host part before the last colon, and the separator with the port part after it.
    host, sep, port = target.rpartition(":")
    if not sep:
        return target, 80
    if not host or not port.isdigit() or not 1 <= int(port) <= 65535:
        raise ValueError("the host must be a name or address with an optional port")
    return host, int(port)


def recv_exact(sock, count, deadline):
    """Reads exactly count bytes, and raises TimeoutError at the deadline or ConnectionError on a close."""
    # Bytes received so far.
    data = bytearray()
    while len(data) < count:
        # Seconds left before the deadline.
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("the network read deadline passed")
        # Short socket timeouts let the loop observe the deadline.
        sock.settimeout(min(remaining, 1.0))
        try:
            # Next part of the answer.
            chunk = sock.recv(count - len(data))
        except socket.timeout:
            continue
        if not chunk:
            raise ConnectionError("the connection closed")
        data += chunk
    return bytes(data)


def read_head(sock, deadline):
    """Reads one HTTP head byte by byte, so no WebSocket frame bytes are consumed with it."""
    # Head bytes received so far.
    data = bytearray()
    while not data.endswith(b"\r\n\r\n"):
        if len(data) > MAX_HEAD:
            raise ValueError("the HTTP head is too long")
        # Next head byte; recv_exact owns the deadline, timeout, and close handling.
        data += recv_exact(sock, 1, deadline)
    return bytes(data)


def open_websocket(sock, host, port):
    """Sends the WebSocket handshake and checks the 101 answer and its accept token."""
    # Random 16-byte client key that the server signs.
    key = base64.b64encode(os.urandom(16)).decode("ascii")
    # Signature the server must return for that key.
    accept = base64.b64encode(hashlib.sha1((key + GUID).encode("ascii")).digest()).decode("ascii")
    # Host header value, with the port only when it is not the default.
    host_header = host if port == 80 else f"{host}:{port}"
    # HTTP upgrade request for the stock WebSocket endpoint.
    request = (
        "GET /ws HTTP/1.1\r\n"
        f"Host: {host_header}\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        f"Sec-WebSocket-Key: {key}\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n"
    )
    sock.settimeout(CONNECT_TIMEOUT)
    sock.sendall(request.encode("ascii"))
    # Raw answer head, decoded as Latin-1 because HTTP header bytes are not UTF-8.
    head = read_head(sock, time.monotonic() + CONNECT_TIMEOUT).decode("iso-8859-1")
    # Status line and header lines of the answer.
    lines = head.split("\r\n")
    # Fields of the status line.
    status = lines[0].split()
    if len(status) < 2 or status[1] != "101":
        raise ValueError(f"the WebSocket handshake answered {lines[0]!r}")
    # Lowercase header map of the answer.
    headers = {}
    for line in lines[1:]:
        # Header name, its colon separator, and its value.
        name, sep, value = line.partition(":")
        if sep:
            headers[name.strip().lower()] = value.strip()
    if headers.get("sec-websocket-accept") != accept:
        raise ValueError("the WebSocket handshake has no valid Sec-WebSocket-Accept")


def send_frame(sock, opcode, payload):
    """Sends one masked client frame of the short form, which carries at most 125 bytes."""
    if len(payload) > 125:
        raise ValueError("a control frame payload must not exceed 125 bytes")
    # Random 4-byte mask of this frame.
    mask = os.urandom(4)
    # Short-form header with the final flag, the opcode, the mask flag, and the payload length.
    header = struct.pack("!BB", 0x80 | opcode, 0x80 | len(payload))
    # Masked payload bytes.
    masked = bytes(byte ^ mask[index % 4] for index, byte in enumerate(payload))
    sock.settimeout(CONNECT_TIMEOUT)
    sock.sendall(header + mask + masked)


def read_frame(sock, deadline):
    """Reads one server frame and returns its final flag, opcode, and payload."""
    # First two header bytes: final flag with opcode, then mask flag with length.
    head = recv_exact(sock, 2, deadline)
    # Final-fragment flag of this frame.
    final = bool(head[0] & 0x80)
    # Opcode of this frame.
    opcode = head[0] & 0x0F
    # Whether the server masked the payload, which it normally does not.
    masked = bool(head[1] & 0x80)
    # Payload length, possibly in the 16-bit or 64-bit form.
    length = head[1] & 0x7F
    if length == 126:
        length = struct.unpack("!H", recv_exact(sock, 2, deadline))[0]
    elif length == 127:
        length = struct.unpack("!Q", recv_exact(sock, 8, deadline))[0]
    # Mask key, present only in a masked frame.
    mask = recv_exact(sock, 4, deadline) if masked else b""
    # Payload bytes of this frame.
    payload = recv_exact(sock, length, deadline) if length else b""
    if masked:
        payload = bytes(byte ^ mask[index % 4] for index, byte in enumerate(payload))
    return final, opcode, payload


def ota_result(payload):
    """Returns 1 for a successful ota_fw result, 0 for a failed one, and None for any other message."""
    try:
        # Parsed JSON value of the message, when the payload is valid JSON.
        message = json.loads(payload.decode("utf-8"))
    except (UnicodeDecodeError, ValueError):
        return None
    # Response object of a device message, when the root is present.
    response = message.get("response") if isinstance(message, dict) else None
    if not isinstance(response, dict) or response.get("type") != "ota_fw":
        return None
    # Result flag of the upload.
    ok = response.get("ok")
    if ok == 1:
        return 1
    if ok == 0:
        return 0
    return None


def wait_for_result(sock, timeout):
    """Waits for the ota_fw result and returns 1 or 0. It never prints a message, because messages hold credentials."""
    # Point in time at which the wait for the result ends.
    deadline = time.monotonic() + timeout
    # Payload of the current message, joined across continuation frames.
    message = bytearray()
    while True:
        # Frame end flag, frame opcode, and frame payload.
        final, opcode, payload = read_frame(sock, deadline)
        if opcode == OP_PING:
            send_frame(sock, OP_PONG, payload)
            continue
        if opcode == OP_PONG:
            continue
        if opcode == OP_CLOSE:
            raise ConnectionError("the device closed the WebSocket before the upload result")
        if opcode not in (OP_CONT, OP_TEXT, OP_BINARY):
            continue
        message += payload
        if not final:
            continue
        # Upload result of the finished message, or None for a message this client ignores.
        result = ota_result(bytes(message))
        message.clear()
        if result is not None:
            return result


def upload(host, port, image):
    """Writes the image to POST /ota with an exact Content-Length and returns the HTTP status code."""
    # Point in time at which the image must be sent.
    deadline = time.monotonic() + UPLOAD_TIMEOUT
    # Image file, opened before the request so a read error cannot leave a declared upload unfinished.
    with open(image, "rb") as handle:
        # HTTP connection that carries the image, separate from the WebSocket connection.
        connection = http.client.HTTPConnection(host, port, timeout=CONNECT_TIMEOUT)
        try:
            connection.connect()
            # Each socket operation is bounded, so a stalled send cannot pass the upload deadline.
            connection.sock.settimeout(UPLOAD_STALL)
            connection.putrequest("POST", "/ota")
            connection.putheader("OTA-Type", "ota_fw")
            connection.putheader("Content-Type", "application/octet-stream")
            connection.putheader("Content-Length", str(os.path.getsize(image)))
            connection.endheaders()
            # Image piece of the current read.
            for chunk in iter(lambda: handle.read(UPLOAD_CHUNK), b""):
                if time.monotonic() >= deadline:
                    raise TimeoutError("the upload deadline passed")
                connection.send(chunk)
            # Answer of the stock updater, whose status does not carry the write result.
            response = connection.getresponse()
            response.read()
            return response.status
        finally:
            connection.close()


def main(argv):
    """Runs the upload command and returns the exit code."""
    if len(argv) != 3 or argv[0] != "upload":
        print("Usage: stock_ws.py upload <host[:port]> <image>", file=sys.stderr)
        return 1
    # Device host name or IPv4 address, with an optional port.
    target = argv[1]
    # App image to upload.
    image = argv[2]
    if not os.path.isfile(image):
        print(f"ERROR: {image} not found", file=sys.stderr)
        return 1
    try:
        # Result deadline in seconds, from the test hook or the default.
        result_timeout = float(os.environ.get(TIMEOUT_ENV, "") or RESULT_TIMEOUT)
        if result_timeout <= 0:
            raise ValueError
    except ValueError:
        print(f"ERROR: {TIMEOUT_ENV} must be a positive number of seconds", file=sys.stderr)
        return 1
    try:
        # Device host name and TCP port.
        host, port = split_target(target)
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    try:
        # WebSocket connection to the stock device.
        sock = socket.create_connection((host, port), timeout=CONNECT_TIMEOUT)
    except OSError as exc:
        print(f"ERROR: cannot connect to {host}:{port}: {exc}", file=sys.stderr)
        return 2
    try:
        try:
            open_websocket(sock, host, port)
        except (OSError, ValueError) as exc:
            print(f"ERROR: {exc}", file=sys.stderr)
            return 2
        try:
            # HTTP status of the upload request.
            status = upload(host, port, image)
        except (OSError, http.client.HTTPException) as exc:
            print(f"ERROR: the image upload failed: {exc}", file=sys.stderr)
            return 3
        if status != 200:
            print(f"ERROR: POST /ota answered HTTP {status}", file=sys.stderr)
            return 3
        try:
            # 1 for a successful write and 0 for a failed one.
            result = wait_for_result(sock, result_timeout)
        except TimeoutError:
            print("ERROR: no ota_fw result arrived before the deadline", file=sys.stderr)
            return 5
        except OSError as exc:
            print(f"ERROR: the WebSocket ended before the upload result: {exc}", file=sys.stderr)
            return 6
        if result == 0:
            print("ERROR: the stock updater reported a failed write (ok:0)", file=sys.stderr)
            return 4
        try:
            send_frame(sock, OP_TEXT, RESTART)
        except OSError as exc:
            print(f"ERROR: the upload succeeded but the restart command failed: {exc}", file=sys.stderr)
            return 6
        return 0
    finally:
        sock.close()


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
