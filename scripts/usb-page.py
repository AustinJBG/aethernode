#!/usr/bin/env python3
"""The node's control page over the USB cable, for when its Wi-Fi can't be reached.

Plug the node into this laptop and run:

  pip install pyserial            (once; it comes with esptool)
  python usb-page.py              (every node plugged in; or name one: --port COM7)

then open the address it prints (http://127.0.0.1:8080 for the first node, 127.0.0.2:8080 for a
second, and so on) in a browser on this laptop. It is the node's own page, with the same logins,
run over the cable instead of the network. The node needs firmware with the page over USB
(0.38.0 or later). Leave this window open while you use the page; Ctrl+C stops it.

Nothing here restarts the node: the port is opened without the reset lines that a serial monitor
pulls. The page is only offered on this laptop (127.0.0.x), unless you add --share:

  python usb-page.py --share

offers it to phones and tablets too, at this laptop's own address (it prints them), port 8080
for the first node, 8081 for a second and so on. Turn on the laptop's Mobile hotspot (Windows
Settings > Network & internet) and join it from the phone, or put both on the same Wi-Fi (a
campus network may keep its devices apart: then use the hotspot). Windows asks once whether
Python may accept connections: allow it, on public networks too for a shared Wi-Fi. The page's own logins still apply,
but anyone who can reach the laptop can open the page, as they could the node's own Wi-Fi page.
"""
import argparse
import base64
import binascii
import queue
import re
import socket
import sys
import threading
import time

try:
    import serial
    from serial.tools import list_ports
except ImportError:
    sys.exit("This needs pyserial: pip install pyserial")

# ---- frames (as in firmware/lib/aether_core/src/aether/usb_frame.h) ----
MARK = b"\x1e"
MAX_DATA = 180
WINDOW = 640
USB_SERIAL_VIDS = {0x10C4, 0x1A86, 0x0403, 0x303A}  # CP210x, CH340, FTDI, Espressif's own USB


def crc16(data, crc=0xFFFF):
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def make(kind, ch, data=b""):
    crc = crc16(bytes([ord(kind), ch]) + data)
    return b"\n" + MARK + ("%s%d " % (kind, ch)).encode() + base64.b64encode(data) + (" %04x\n" % crc).encode()


def parse(text):
    """The text of a frame line after its mark: (kind, channel, data), or None if it's spoiled."""
    try:
        head, b64, crc = text.decode("ascii").split(" ")
        kind, ch = head[0], int(head[1:])
        if not kind.isalpha() or not 0 <= ch <= 255 or len(crc) != 4:
            return None
        data = base64.b64decode(b64, validate=True)
        if len(data) > MAX_DATA or crc16(bytes([ord(kind), ch]) + data) != int(crc, 16):
            return None
        return kind, ch, data
    except (ValueError, IndexError, UnicodeDecodeError, binascii.Error):
        return None


def self_check():
    # the same line the firmware's test expects (firmware/test/test_usb_frame)
    assert make("O", 3, b"80") == b"\n\x1eO3 ODA= dd8d\n"
    assert crc16(b"123456789") == 0x29B1
    assert parse(make("d", 7, b"x" * MAX_DATA)[2:-1]) == ("d", 7, b"x" * MAX_DATA)
    assert parse(b"d1  0000") is None


# ---- one node on one serial port ----
class Channel:
    def __init__(self, cid):
        self.id = cid
        self.answered = threading.Event()
        self.opened = False
        self.data = queue.Queue()  # bytes from the node; None once it has closed
        self.unacked = 0
        self.cond = threading.Condition()
        self.closed = False

    def frame(self, kind, data):
        if kind in "of":
            self.opened = kind == "o"
            self.answered.set()
        elif kind == "d":
            self.data.put(data)
        elif kind == "a":
            with self.cond:
                self.unacked = max(0, self.unacked - int(data or b"0"))
                self.cond.notify_all()
        elif kind == "c":
            self.gone()

    def gone(self):
        if not self.closed:
            self.closed = True
            self.answered.set()
            self.data.put(None)
            with self.cond:
                self.cond.notify_all()


class Node:
    def __init__(self, port, ip, args):
        self.port, self.ip, self.args = port, ip, args
        self.http = args.http  # the page's port here
        self.ser = None
        self.wlock = threading.Lock()
        self.clock = threading.Lock()
        self.chans = {}
        self.next_id = 1
        self.name = None
        self.pong_at = 0.0
        self.said = None
        self.http_turn = threading.Semaphore(1)  # one request at a time: the node serves them in turn
        self.live_turn = threading.Semaphore(1)
        self.ready = threading.Event()  # the serial speed is settled: connections may open
        self.asked_at = 0.0

    # serial port
    def open_port(self):
        s = serial.Serial()
        s.port, s.baudrate, s.timeout = self.port, self.args.baud, 0.05
        s.dtr = False  # (left alone, opening the port restarts an ESP32 board)
        s.rts = False
        s.open()
        # First word to the node: "new", so it closes what an earlier run left open. Sent before
        # any of this run's connections are opened, never after (it would close them).
        s.write(make("P", 0, b"new"))
        self.ready.clear()
        self.asked_at = 0.0
        self.ser = s

    def send(self, kind, ch, data=b""):
        line = make(kind, ch, data)
        with self.wlock:
            if not self.ser:
                raise OSError("not connected")
            self.ser.write(line)

    def drop_all(self):
        with self.clock:
            chans, self.chans = list(self.chans.values()), {}
        for c in chans:
            if not c.closed:
                try:
                    self.send("C", c.id)  # (its end would otherwise wait for the rest of a request)
                except (serial.SerialException, OSError):
                    pass
            c.gone()

    def reader(self):
        buf = b""
        while True:
            try:
                if not self.ser:
                    self.open_port()
                    self.say("port open, waiting for the node")
                chunk = self.ser.read(self.ser.in_waiting or 1)
            except (serial.SerialException, OSError) as e:
                if self.ser:
                    self.say("lost the port (%s); trying again" % str(e).split("\n")[0][:80])
                    try:
                        self.ser.close()
                    except Exception:
                        pass
                    self.ser = None
                    self.drop_all()
                time.sleep(2)
                continue
            if not chunk:
                continue
            buf += chunk
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                i = line.rfind(MARK)
                if i < 0:
                    if self.args.log and line.strip():
                        print("[%s] %s" % (self.port, line.decode("utf-8", "replace").rstrip()))
                    continue
                f = parse(line[i + 1:].rstrip(b"\r"))
                if not f:
                    # Spoiled on the way: which connection it belonged to can't be told, and one
                    # with a piece missing would carry on garbled. All are closed (pages ask again).
                    self.drop_all()
                    continue
                kind, ch, data = f
                if kind == "p":
                    self.name = data.decode("utf-8", "replace") or "the node"
                    self.pong_at = now = time.monotonic()
                    if not self.ready.is_set():
                        # Faster than the 115200 the node starts at (the page is 58 KB): asked for
                        # once it answers. Firmware that can't doesn't answer, and stays at 115200.
                        if self.args.speed and not self.asked_at:
                            self.asked_at = now
                            self.send("B", 0, str(self.args.speed).encode())
                        elif not self.args.speed or now - self.asked_at > 3:
                            self.ready.set()
                    continue
                if kind == "b":  # the node has switched: so does this end
                    with self.wlock:
                        self.ser.baudrate = int(data)
                    self.ready.set()
                    continue
                with self.clock:
                    c = self.chans.get(ch)
                if c:
                    c.frame(kind, data)
                    if kind == "c":
                        with self.clock:
                            self.chans.pop(ch, None)
            if len(buf) > 4096:
                buf = buf[-1024:]

    def pinger(self):
        while True:
            try:
                self.send("P", 0)
            except (serial.SerialException, OSError):
                pass
            up = self.ser is not None and time.monotonic() - self.pong_at < 6
            if up:
                rate = self.ser.baudrate if self.ser else 0
                self.say("connected to %s (%d baud): open http://%s:%d" % (self.name, rate, self.ip, self.http))
            elif self.ser:
                self.say("no answer from the node (is it running firmware 0.38.0 or later?)")
                if self.pong_at:
                    self.drop_all()
                # A node that restarted is back at 115200: so is this end, and it asks again
                try:
                    with self.wlock:
                        if self.ser and self.ser.baudrate != self.args.baud:
                            self.ser.baudrate = self.args.baud
                            self.ser.write(make("P", 0, b"new"))
                            self.ready.clear()
                            self.asked_at = 0.0
                except (serial.SerialException, OSError):
                    pass
            time.sleep(2)

    def say(self, text):
        if text != self.said:
            self.said = text
            print("[%s] %s" % (self.port, text), flush=True)

    # one connection to the node's port 80 or 81
    def open_channel(self, node_port):
        if not self.ready.wait(8):
            return None
        for _ in range(10):
            with self.clock:
                cid = self.next_id
                self.next_id = self.next_id % 250 + 1
                c = Channel(cid)
                self.chans[cid] = c
            try:
                self.send("O", cid, str(node_port).encode())
            except (serial.SerialException, OSError):
                return None
            c.answered.wait(3)
            if c.opened:
                return c
            with self.clock:
                self.chans.pop(cid, None)
            time.sleep(0.3)  # the node had no room yet (its last connection still closing)
        return None

    def close_channel(self, c):
        with self.clock:
            known = self.chans.pop(c.id, None)
        if known and not c.closed:
            try:
                self.send("C", c.id)
            except (serial.SerialException, OSError):
                pass
        c.gone()

    def serve(self, conn, node_port, turn, first=b""):
        took = False
        try:
            conn.settimeout(30)
            if not first:
                first = conn.recv(4096)  # (a browser opens spare connections it may never use)
            if not first:
                return
            # Requests wait their turn. Live updates don't: one page has them, and another (a
            # second phone) is turned away at once and asks every second instead.
            took = turn.acquire(timeout=None if node_port == 80 else 1)
            if not took:
                return
            c = self.open_channel(node_port)
            if not c:
                if node_port == 80:
                    body = (b"<!doctype html><meta charset=utf-8><title>No node</title>"
                            b"<p>No answer from the node over USB. Check the cable and that usb-page.py "
                            b"says it's connected, then reload.")
                    conn.sendall(b"HTTP/1.1 502 Bad Gateway\r\nContent-Type: text/html\r\nConnection: close\r\n"
                                 b"Content-Length: %d\r\n\r\n" % len(body) + body)
                return
            up = threading.Thread(target=self.upload, args=(conn, c, first), daemon=True)
            up.start()
            idle = 30 if node_port == 80 else 10  # live updates come at least every 2 s
            while True:
                try:
                    data = c.data.get(timeout=idle)
                except queue.Empty:
                    break
                if data is None:
                    break
                conn.sendall(data)
            self.close_channel(c)
        except OSError:
            pass
        finally:
            if took:
                turn.release()
            try:
                conn.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            conn.close()

    def upload(self, conn, c, first):
        """The browser's bytes to the node, no more than WINDOW ahead of what it has taken."""
        data = first
        try:
            while not c.closed:
                if not data:
                    conn.settimeout(None)
                    data = conn.recv(4096)
                    if not data:
                        break  # the browser closed its end
                while data and not c.closed:
                    part, data = data[:MAX_DATA], data[MAX_DATA:]
                    with c.cond:
                        if not c.cond.wait_for(lambda: c.closed or c.unacked + len(part) <= WINDOW, timeout=15):
                            raise OSError("the node stopped taking data")
                        if c.closed:
                            break
                        c.unacked += len(part)
                    self.send("D", c.id, part)
        except (OSError, serial.SerialException):
            pass
        self.close_channel(c)

    def listen(self, port, node_port, turn):
        return listen(self.ip, port, lambda conn: self.serve(conn, node_port, turn))


def listen(ip, port, handler):
    """Serves (ip, port), each connection to handler in a thread of its own; the error if it can't."""
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        srv.bind((ip, port))
    except OSError as e:
        srv.close()
        return e
    srv.listen(16)

    def accept():
        while True:
            conn, _ = srv.accept()
            threading.Thread(target=handler, args=(conn,), daemon=True).start()

    threading.Thread(target=accept, daemon=True).start()
    return None


def live_for(nodes):
    """Shared mode's one port 81: each page's live updates go to the node it came from, told by
    the port in the Origin its browser sends (8080 the first node, 8081 the second...)."""
    def route(conn):
        try:
            conn.settimeout(10)
            first = conn.recv(4096)
        except OSError:
            conn.close()
            return
        m = re.search(rb"\r\norigin:[ \t]*https?://[^\r\n/]*?:(\d+)", first, re.I)
        n = next((x for x in nodes if m and x.http == int(m.group(1))), nodes[0])
        n.serve(conn, 81, n.live_turn, first)
    return route


def lan_addresses():
    """This laptop's own IPv4 addresses (Wi-Fi, Ethernet, its hotspot), for the phone."""
    ips = set()
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            ips.add(info[4][0])
    except OSError:
        pass
    return sorted(ip for ip in ips if not ip.startswith("127.") and not ip.startswith("169.254."))


def usb_ports():
    return [p.device for p in list_ports.comports() if p.vid in USB_SERIAL_VIDS]


def main():
    ap = argparse.ArgumentParser(description="The node's control page over the USB cable.")
    ap.add_argument("--port", action="append", help="serial port, e.g. COM7 (repeat for more; default: every USB serial port)")
    ap.add_argument("--http", type=int, default=8080, help="the page's port on this laptop (default 8080)")
    ap.add_argument("--baud", type=int, default=115200, help="the speed the node starts at (115200)")
    ap.add_argument("--speed", type=int, default=921600, choices=[0, 230400, 460800, 921600],
                    help="the speed asked for once connected (default 921600; 0 stays at --baud)")
    ap.add_argument("--log", action="store_true", help="also show what the node logs")
    ap.add_argument("--share", nargs="?", const="0.0.0.0", metavar="ADDRESS",
                    help="also offer the page to phones and tablets on this laptop's networks (or only at ADDRESS)")
    a = ap.parse_args()
    self_check()

    ports = a.port or usb_ports()
    if not ports:
        sys.exit("No node found on USB. Plug one in (a data cable, not a charge-only one), or name its port: --port COM7")
    nodes = []
    for i, port in enumerate(ports):
        if a.share:
            # one address, every network: a port per node
            n = Node(port, "127.0.0.1", a)
            n.ip, n.http = a.share, a.http + i
            err = n.listen(n.http, 80, n.http_turn)
            n.ip = "127.0.0.1" if a.share == "0.0.0.0" else a.share  # (what it says to open here)
        else:
            n = Node(port, "127.0.0.%d" % (i + 1), a)
            err = n.listen(a.http, 80, n.http_turn)
            # The page asks for live updates on port 81 of the address it came from. Without it
            # the page still works: it asks the node for its state every second instead.
            if not err and n.listen(81, 81, n.live_turn):
                print("[%s] live updates not offered (port 81 is in use here); the page asks every second instead" % port)
        if err:
            sys.exit("Can't offer the page on port %d (%s). Is usb-page.py already running? Or try --http 8090." % (n.http, err))
        nodes.append(n)
    if a.share:
        if listen(a.share, 81, live_for(nodes)):
            print("Live updates not offered (port 81 is in use here); the page asks every second instead")
        ips = lan_addresses() if a.share == "0.0.0.0" else [a.share]
        print("On a phone or tablet (on this laptop's hotspot or the same Wi-Fi), open:")
        for n in nodes:
            print("  %s: %s" % (n.port, "  ".join("http://%s:%d" % (ip, n.http) for ip in ips) or "(no network address yet)"))
        if a.share == "0.0.0.0":
            print("(If Windows asks whether Python may accept connections, allow it, on public networks too:")
            print(" Windows counts most shared Wi-Fi, a campus network say, as public.)")
    for n in nodes:
        threading.Thread(target=n.reader, daemon=True).start()
        threading.Thread(target=n.pinger, daemon=True).start()
    print("Leave this window open while you use the page. Ctrl+C stops it.", flush=True)
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
