#!/usr/bin/env python3
"""onyx-usb-ctl.py - Host CLI for Fire HD 8 (onyx) Windows ARM64 over USB CDC-ACM.

Talks to the tablet's EL2 MTU3 Dual CDC-ACM gadget with zero extra pip packages:
  - /dev/ttyACM0 (Win bridge): ping, exec, push, pull, shell, reboot
  - /dev/ttyACM1 (EL2 ctrl):   el2 <cmd>, reboot --el2
"""
import argparse
import glob
import os
import select
import struct
import sys
import termios
import time
import tty
import zlib

ONYX_MAGIC = 0x58594E4F
MAX_PAYLOAD = 65536
HDR_FMT = "<IBBHI"
HDR_SIZE = struct.calcsize(HDR_FMT)

MSG_PING = 0x01
MSG_EXEC_REQ = 0x02
MSG_PUSH_BEGIN = 0x03
MSG_PUSH_DATA = 0x04
MSG_PUSH_END = 0x05
MSG_PULL_REQ = 0x06
MSG_REBOOT = 0x07
MSG_SHELL_START = 0x08
MSG_SHELL_IN = 0x09
MSG_SHELL_STOP = 0x0A

MSG_PONG = 0x81
MSG_EXEC_DATA = 0x82
MSG_EXEC_DONE = 0x83
MSG_ACK = 0x84
MSG_PULL_BEGIN = 0x85
MSG_PULL_DATA = 0x86
MSG_PULL_END = 0x87
MSG_ERR = 0x8F


def find_onyx_ports():
    """Return sorted list of /dev/ttyACM* matching 1d6b:0104, else all ttyACM*."""
    matched = []
    for dev in sorted(glob.glob("/sys/class/tty/ttyACM*")):
        usb_dir = os.path.realpath(os.path.join(dev, "device", ".."))
        try:
            with open(os.path.join(usb_dir, "idVendor")) as fv, open(
                os.path.join(usb_dir, "idProduct")
            ) as fp:
                vid = fv.read().strip().lower()
                pid = fp.read().strip().lower()
            if vid == "1d6b" and pid == "0104":
                matched.append("/dev/" + os.path.basename(dev))
        except OSError:
            pass
    if matched:
        return matched
    return sorted(glob.glob("/dev/ttyACM*"))


def open_raw_serial(path):
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    tty.setraw(fd)
    attrs = termios.tcgetattr(fd)
    attrs[4] = termios.B115200
    attrs[5] = termios.B115200
    attrs[2] |= termios.CLOCAL | termios.CREAD
    attrs[2] &= ~termios.HUPCL
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    termios.tcflush(fd, termios.TCIOFLUSH)
    return fd


class OnyxClient:
    def __init__(self, port):
        self.fd = open_raw_serial(port)
        self.seq = 0
        self.rxbuf = bytearray()

    def close(self):
        os.close(self.fd)

    def _next_seq(self):
        self.seq = (self.seq + 1) & 0xFFFF
        return self.seq

    def send(self, msg_type, payload=b"", seq=None):
        if seq is None:
            seq = self._next_seq()
        hdr = struct.pack(HDR_FMT, ONYX_MAGIC, msg_type, 0, seq, len(payload))
        crc = zlib.crc32(hdr)
        crc = zlib.crc32(payload, crc) & 0xFFFFFFFF
        data = hdr + payload + struct.pack("<I", crc)
        mv = memoryview(data)
        off = 0
        while off < len(data):
            _, w, _ = select.select([], [self.fd], [], 5.0)
            if not w:
                raise TimeoutError("serial write timeout")
            off += os.write(self.fd, mv[off:])
        return seq

    def _fill(self, timeout):
        r, _, _ = select.select([self.fd], [], [], timeout)
        if not r:
            return False
        chunk = os.read(self.fd, 16384)
        if not chunk:
            return False
        self.rxbuf.extend(chunk)
        return True

    def recv(self, timeout=10.0):
        deadline = time.monotonic() + timeout
        magic_bytes = struct.pack("<I", ONYX_MAGIC)
        while True:
            rem = deadline - time.monotonic()
            if rem <= 0:
                raise TimeoutError("serial read timeout")
            idx = self.rxbuf.find(magic_bytes)
            if idx < 0:
                if len(self.rxbuf) > 3:
                    del self.rxbuf[:-3]
                self._fill(min(rem, 0.25))
                continue
            if idx > 0:
                del self.rxbuf[:idx]
            if len(self.rxbuf) < HDR_SIZE:
                self._fill(min(rem, 0.25))
                continue
            magic, msg_type, flags, seq, plen = struct.unpack(
                HDR_FMT, self.rxbuf[:HDR_SIZE]
            )
            if plen > MAX_PAYLOAD:
                del self.rxbuf[:4]
                continue
            total = HDR_SIZE + plen + 4
            if len(self.rxbuf) < total:
                self._fill(min(rem, 0.25))
                continue
            raw_hdr = bytes(self.rxbuf[:HDR_SIZE])
            payload = bytes(self.rxbuf[HDR_SIZE : HDR_SIZE + plen])
            (want_crc,) = struct.unpack("<I", self.rxbuf[HDR_SIZE + plen : total])
            del self.rxbuf[:total]
            got_crc = zlib.crc32(payload, zlib.crc32(raw_hdr)) & 0xFFFFFFFF
            if got_crc != want_crc:
                continue
            return msg_type, flags, seq, payload


def el2_cmd(port, cmd, timeout=5.0):
    fd = open_raw_serial(port)
    try:
        os.write(fd, (cmd.strip() + "\r\n").encode("utf-8"))
        out = bytearray()
        deadline = time.monotonic() + timeout
        last_rx = None
        while time.monotonic() < deadline:
            r, _, _ = select.select([fd], [], [], 0.1)
            if r:
                chunk = os.read(fd, 4096)
                if chunk:
                    out.extend(chunk)
                    last_rx = time.monotonic()
                    if b"\n" in out:
                        # Give a brief grace period for multi-line replies
                        continue
            elif last_rx is not None and (time.monotonic() - last_rx) > 0.15:
                break
        sys.stdout.write(out.decode("utf-8", errors="replace"))
        sys.stdout.flush()
    finally:
        os.close(fd)


def cmd_ping(cli, _args):
    seq = cli.send(MSG_PING)
    mtype, _, rseq, payload = cli.recv(timeout=5.0)
    if mtype == MSG_PONG and rseq == seq and len(payload) >= 8:
        (up_ms,) = struct.unpack("<Q", payload[:8])
        print(f"pong uptime={up_ms / 1000.0:.2f}s")
        return 0
    print(f"unexpected reply: type=0x{mtype:02x} {payload!r}", file=sys.stderr)
    return 1


def cmd_exec(cli, args):
    cmd_str = " ".join(args.command)
    payload = struct.pack("<I", int(args.timeout * 1000)) + cmd_str.encode("utf-8")
    seq = cli.send(MSG_EXEC_REQ, payload)
    while True:
        mtype, _, rseq, data = cli.recv(timeout=args.timeout + 5.0)
        if rseq != seq:
            continue
        if mtype == MSG_EXEC_DATA:
            sys.stdout.buffer.write(data)
            sys.stdout.buffer.flush()
        elif mtype == MSG_EXEC_DONE:
            (ec,) = struct.unpack("<i", data[:4])
            return ec
        elif mtype == MSG_ERR:
            print(f"ERR: {data.decode('utf-8', errors='replace')}", file=sys.stderr)
            return 1


def cmd_push(cli, args):
    with open(args.local, "rb") as f:
        blob = f.read()
    total = len(blob)
    file_crc = zlib.crc32(blob) & 0xFFFFFFFF
    seq = cli.send(MSG_PUSH_BEGIN, struct.pack("<Q", total) + args.remote.encode("utf-8"))
    mtype, _, _, data = cli.recv(timeout=10.0)
    if mtype != MSG_ACK:
        print(f"PUSH_BEGIN failed: {data.decode('utf-8', errors='replace')}", file=sys.stderr)
        return 1
    chunk_sz = 16384
    off = 0
    while off < total:
        chunk = blob[off : off + chunk_sz]
        cli.send(MSG_PUSH_DATA, chunk, seq=seq)
        mtype, _, _, data = cli.recv(timeout=15.0)
        if mtype != MSG_ACK:
            print(f"PUSH_DATA failed at {off}: {data.decode('utf-8', errors='replace')}", file=sys.stderr)
            return 1
        off += len(chunk)
    cli.send(MSG_PUSH_END, struct.pack("<I", file_crc), seq=seq)
    mtype, _, _, data = cli.recv(timeout=15.0)
    if mtype != MSG_ACK:
        print(f"PUSH_END failed: {data.decode('utf-8', errors='replace')}", file=sys.stderr)
        return 1
    print(f"pushed {total} bytes (crc32=0x{file_crc:08x}) -> {args.remote}")
    return 0


def cmd_pull(cli, args):
    seq = cli.send(MSG_PULL_REQ, args.remote.encode("utf-8"))
    mtype, _, _, data = cli.recv(timeout=10.0)
    if mtype != MSG_PULL_BEGIN or len(data) < 8:
        print(f"PULL_REQ failed: {data.decode('utf-8', errors='replace')}", file=sys.stderr)
        return 1
    (expected,) = struct.unpack("<Q", data[:8])
    crc = 0
    got = 0
    with open(args.local, "wb") as f:
        while True:
            mtype, _, rseq, data = cli.recv(timeout=15.0)
            if rseq != seq:
                continue
            if mtype == MSG_PULL_DATA:
                f.write(data)
                crc = zlib.crc32(data, crc)
                got += len(data)
            elif mtype == MSG_PULL_END:
                (want_crc,) = struct.unpack("<I", data[:4])
                crc &= 0xFFFFFFFF
                if got != expected or crc != want_crc:
                    print(
                        f"integrity mismatch: got {got}/{expected}, crc 0x{crc:08x}/0x{want_crc:08x}",
                        file=sys.stderr,
                    )
                    return 1
                print(f"pulled {got} bytes (crc32=0x{crc:08x}) -> {args.local}")
                return 0
            elif mtype == MSG_ERR:
                print(f"PULL failed: {data.decode('utf-8', errors='replace')}", file=sys.stderr)
                return 1


def cmd_shell(cli, _args):
    seq = cli.send(MSG_SHELL_START)
    mtype, _, _, data = cli.recv(timeout=5.0)
    if mtype != MSG_ACK:
        print(f"SHELL_START failed: {data.decode('utf-8', errors='replace')}", file=sys.stderr)
        return 1
    stdin_fd = sys.stdin.fileno()
    old_tty = termios.tcgetattr(stdin_fd) if sys.stdin.isatty() else None
    try:
        if old_tty is not None:
            tty.setraw(stdin_fd)
        while True:
            r, _, _ = select.select([stdin_fd, cli.fd], [], [], 0.2)
            if stdin_fd in r:
                inp = os.read(stdin_fd, 4096)
                if not inp:
                    break
                if b"\x1d" in inp:  # Ctrl-] quits shell cleanly
                    break
                cli.send(MSG_SHELL_IN, inp, seq=seq)
            if cli.fd in r:
                chunk = os.read(cli.fd, 16384)
                if chunk:
                    cli.rxbuf.extend(chunk)
                while len(cli.rxbuf) >= HDR_SIZE + 4:
                    try:
                        mtype, _, rseq, data = cli.recv(timeout=0.01)
                    except TimeoutError:
                        break
                    if rseq == seq and mtype == MSG_EXEC_DATA:
                        sys.stdout.buffer.write(data)
                        sys.stdout.buffer.flush()
                    elif rseq == seq and mtype == MSG_EXEC_DONE:
                        (ec,) = struct.unpack("<i", data[:4])
                        return ec
    finally:
        if old_tty is not None:
            termios.tcsetattr(stdin_fd, termios.TCSADRAIN, old_tty)
        try:
            cli.send(MSG_SHELL_STOP, seq=seq)
        except OSError:
            pass
    return 0


def cmd_reboot(cli, args):
    payload = b"\x01" if args.poweroff else b"\x00"
    cli.send(MSG_REBOOT, payload)
    mtype, _, _, data = cli.recv(timeout=5.0)
    if mtype == MSG_ACK:
        print("poweroff requested" if args.poweroff else "reboot requested")
        return 0
    print(f"reboot failed: {data.decode('utf-8', errors='replace')}", file=sys.stderr)
    return 1


def main():
    ports = find_onyx_ports()
    default_data = ports[0] if len(ports) >= 1 else "/dev/ttyACM0"
    default_ctl = ports[1] if len(ports) >= 2 else "/dev/ttyACM1"

    ap = argparse.ArgumentParser(description="Control Fire HD 8 (onyx) Windows ARM64 over USB CDC-ACM")
    ap.add_argument("--port", default=default_data, help=f"Data CDC-ACM port (default: {default_data})")
    ap.add_argument("--ctl-port", default=default_ctl, help=f"EL2 control CDC-ACM port (default: {default_ctl})")
    sub = ap.add_subparsers(dest="cmd", required=True)

    sub.add_parser("ping", help="Ping Windows USB agent")

    p_exec = sub.add_parser("exec", help="Execute command via cmd.exe /c")
    p_exec.add_argument("--timeout", type=float, default=60.0)
    p_exec.add_argument("command", nargs=argparse.REMAINDER)

    p_push = sub.add_parser("push", help="Upload file to Windows with CRC32 verification")
    p_push.add_argument("local")
    p_push.add_argument("remote")

    p_pull = sub.add_parser("pull", help="Download file from Windows with CRC32 verification")
    p_pull.add_argument("remote")
    p_pull.add_argument("local")

    sub.add_parser("shell", help="Interactive cmd.exe session (Ctrl-] to exit)")

    p_rb = sub.add_parser("reboot", help="Reboot (or power off) device")
    p_rb.add_argument("--el2", action="store_true", help="Force hardware reset via EL2 ACM1")
    p_rb.add_argument("--poweroff", action="store_true", help="Power off instead of reboot")

    p_el2 = sub.add_parser("el2", help="Send command to EL2 hypervisor control console (ACM1)")
    p_el2.add_argument("el2_command", nargs=argparse.REMAINDER)

    args = ap.parse_args()

    if args.cmd == "el2":
        el2_cmd(args.ctl_port, " ".join(args.el2_command) or "status")
        return 0
    if args.cmd == "reboot" and args.el2:
        el2_cmd(args.ctl_port, "poweroff" if args.poweroff else "reboot")
        return 0

    cli = OnyxClient(args.port)
    try:
        dispatch = {
            "ping": cmd_ping,
            "exec": cmd_exec,
            "push": cmd_push,
            "pull": cmd_pull,
            "shell": cmd_shell,
            "reboot": cmd_reboot,
        }
        return dispatch[args.cmd](cli, args)
    finally:
        cli.close()


if __name__ == "__main__":
    sys.exit(main())
