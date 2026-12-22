#!/usr/bin/env python3
"""Bounded local client for media_control_service; no board/device operations."""
import argparse
import json
import socket
import struct
import sys
import time
import uuid


def exchange(path, request, timeout=5):
    payload = json.dumps(request, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    if not 0 < len(payload) <= 65536:
        raise ValueError("request exceeds protocol limit")
    deadline = time.monotonic() + timeout
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as connection:
        connection.settimeout(timeout)
        connection.connect(path)
        connection.sendall(struct.pack("!I", len(payload)) + payload)

        def exact(size):
            result = bytearray()
            while len(result) < size:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError("response deadline")
                connection.settimeout(remaining)
                data = connection.recv(size - len(result))
                if not data:
                    raise ConnectionError("server closed before complete response")
                result.extend(data)
            return result

        size, = struct.unpack("!I", exact(4))
        if not 0 < size <= 4096:
            raise ValueError("invalid response size")
        response = json.loads(exact(size))
        if response.get("request_id") != request["request_id"]:
            raise ValueError("response correlation mismatch")
        return response


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--socket", required=True)
    parser.add_argument("--caller", default="local-operator")
    parser.add_argument("--request-id", default=None)
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("status")
    for command in ("start", "configure"):
        p = sub.add_parser(command)
        p.add_argument("--duration-ms", type=int, default=None)
        p.add_argument("--video-buffers", type=int, default=None)
        p.add_argument("--audio-buffers", type=int, default=None)
        p.add_argument("--ttl-ms", type=int, default=5000)
        if command == "start":
            p.add_argument("--wait", action="store_true")
            p.add_argument("--lease-ms", type=int, default=None,
                           help="optional lease; --wait monitors but does not auto-renew")
        else:
            p.add_argument("--revision", type=int, required=True)
    for command in ("get", "cancel", "preview", "renew"):
        p = sub.add_parser(command)
        p.add_argument("--task", type=int, required=True)
        p.add_argument("--epoch", required=True, help="task_epoch from the task receipt")
        if command == "renew":
            p.add_argument("--sequence", type=int, required=True)
        if command == "preview":
            p.add_argument("--enabled", choices=("true", "false"), required=True)
    args = parser.parse_args()

    def request(command):
        return {"schema_version": 1, "caller_instance_id": args.caller,
                "request_id": uuid.uuid4().hex, "command_type": command}

    req = request(args.command)
    if args.request_id:
        req["request_id"] = args.request_id
    if args.command in ("start", "configure"):
        if args.duration_ms is not None:
            if args.video_buffers is not None or args.audio_buffers is not None:
                parser.error("duration and buffer counts cannot be combined")
            arguments = {"duration_ms": args.duration_ms}
        else:
            arguments = {"video_buffers": args.video_buffers if args.video_buffers is not None else 30,
                         "audio_buffers": args.audio_buffers if args.audio_buffers is not None else 50}
        req.update(ttl_ms=args.ttl_ms, arguments=arguments)
    if args.command == "configure":
        req["expected_configuration_revision"] = args.revision
    if args.command == "start" and args.lease_ms is not None:
        req['lease_ms'] = args.lease_ms
    if args.command in ("get", "cancel", "preview", "renew"):
        req.update(task_id=args.task, runtime_epoch=args.epoch)
    if args.command == "renew":
        req['lease_sequence'] = args.sequence
    if args.command == "preview":
        req["arguments"] = {"enabled": args.enabled == "true"}
    response = exchange(args.socket, req)
    print(json.dumps(response, ensure_ascii=False), flush=True)
    if not response.get("ok"):
        return 1
    if args.command == "start" and response.get('state') == 'Interrupted':
        return 1
    if args.command == "start" and args.wait:
        task = response["task_id"]
        epoch = response.get("task_epoch", response["runtime_epoch"])
        end = time.monotonic() + args.ttl_ms / 1000 + 3
        last = response["state"]
        while time.monotonic() < end:
            time.sleep(.05)
            poll = request("get")
            poll.update(task_id=task, runtime_epoch=epoch)
            response = exchange(args.socket, poll)
            if not response.get("ok"):
                print(json.dumps(response, ensure_ascii=False), flush=True)
                return 1
            if response["state"] != last:
                print(json.dumps(response, ensure_ascii=False), flush=True)
                last = response["state"]
            if last in ("Completed", "Cancelled", "Failed", "Interrupted"):
                return 0 if last == "Completed" else 1
        raise TimeoutError("task did not reach terminal state")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, TimeoutError) as error:
        print(str(error), file=sys.stderr)
        sys.exit(1)
