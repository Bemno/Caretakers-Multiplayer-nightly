"""LAN link for coopnet: game traffic over UDP on the local network, without
Steam, and servers found by broadcast.

A host binds the game port and announces `TLCLAN|<world>|<name>|<version>|<port>`
every ANNOUNCE_EVERY seconds; the first one to send `hello|` becomes its guest,
and nothing from anyone else counts as game traffic. With the experimental
4-player option the host takes up to 3 guests (max_guests) and tells any more
`full|0`. Everyone listens on the
announce port (shared with SO_REUSEADDR, so two copies on one machine work) and
reports servers to the mod as `steam|0|lanserver|<ip:port>|<world>|<name>|<version>`.
"""
import socket
import time

GAME_PORT = 47020
ANNOUNCE_PORT = 47021
ANNOUNCE_EVERY = 2.0
# A guest silent this long can be replaced by a new one saying hello (the
# guest restarted its game and comes back from another port).
PEER_QUIET = 10.0
PREFIX = b"TLCLAN|"


def _clean(s):
    return (s or "").replace("|", "/").replace("\n", " ").replace("\r", " ")


class LanLink:
    def __init__(self, game_port=GAME_PORT, listen_port=ANNOUNCE_PORT, announce_to=("255.255.255.255", ANNOUNCE_PORT)):
        self.game_port = game_port
        self.announce_to = announce_to
        self.sock = None
        # 2 players: one guest (`peer`). EXPERIMENTAL 4 players: up to 3 guests in `peers`.
        self.peers = {}
        self.max_guests = 1
        self.peer = None
        self.peer_heard = 0.0
        self.hosting = None
        self.last_announce = 0.0
        self.events = []
        self.disc = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.disc.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.disc.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        self.disc.bind(("", listen_port))
        self.disc.setblocking(False)

    def _bind(self, port):
        if self.sock:
            return
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        # A second copy on the same machine takes the next free port.
        for p in ([port + i for i in range(10)] if port else [0]):
            try:
                self.sock.bind(("0.0.0.0", p))
                break
            except OSError:
                continue
        self.sock.setblocking(False)

    def port(self):
        return self.sock.getsockname()[1] if self.sock else None

    def host(self, world, name, version):
        self._bind(self.game_port)
        self.peers = {}
        self._peer = None
        self.hosting = (_clean(world), _clean(name), _clean(version))
        self.last_announce = 0.0

    def join(self, addr):
        ip, port = addr.rsplit(":", 1)
        # A name (Tailscale's MagicDNS) is resolved once: the host's packets
        # are matched on its address.
        try:
            ip = socket.gethostbyname(ip)
        except OSError:
            self.events.append(f"steam|0|joinfail|{_clean(addr)}")
            return
        self._bind(0)
        self.hosting = None
        self.peer = (ip, int(port))

    def leave(self):
        self.hosting = None
        self.peers = {}
        self._peer = None
        if self.sock:
            self.sock.close()
            self.sock = None

    # --- peers: one guest as before, up to 3 on the host with the experimental
    # 4-player option. `peer` stays the first guest for older code and tests.

    @property
    def peer(self):
        peers = getattr(self, "peers", None)
        if peers:
            return next(iter(peers))
        return getattr(self, "_peer", None)

    @peer.setter
    def peer(self, value):
        self._peer = value
        self.peers = {} if value is None else {value: getattr(self, "peer_heard", 0.0)}

    def _peer_table(self):
        peers = getattr(self, "peers", None)
        if peers is None:
            peers = {}
            single = getattr(self, "_peer", None)
            if single is not None:
                peers[single] = getattr(self, "peer_heard", 0.0)
            self.peers = peers
        return peers

    def set_max_guests(self, n):
        """How many guests the host takes at once: 1 (2 players, default) or up to 3 (experimental 4 players)."""
        self.max_guests = max(1, int(n))

    def guest_count(self):
        return len(self._peer_table())

    def send_to(self, peer, data, reliable=True):
        if self.sock and peer:
            try:
                self.sock.sendto(data, peer)
            except OSError:
                pass

    def peer_id(self):
        p = self.peer
        return None if p is None else f"lan:{p[0]}:{p[1]}"

    def send(self, data, reliable=True):
        if not self.sock:
            return
        for peer in list(self._peer_table()):
            try:
                self.sock.sendto(data, peer)
            except OSError:
                pass

    def receive(self):
        return [data for _, data in self.receive_from()]

    def receive_from(self):
        """(sender address, packet) pairs; receive() drops the sender."""
        out = []
        while self.sock:
            try:
                pkt, addr = self.sock.recvfrom(65535)
            except BlockingIOError:
                break
            except (ConnectionResetError, OSError):
                continue
            now = time.monotonic()
            peers = self._peer_table()
            if addr in peers:
                peers[addr] = now
                self.peer_heard = now
                out.append((addr, pkt))
            elif self.hosting and pkt.startswith(b"hello|"):
                limit = getattr(self, "max_guests", 1)
                if len(peers) >= limit:
                    for p in [p for p, t in peers.items() if now - t > PEER_QUIET]:
                        del peers[p]
                if len(peers) < limit:
                    peers[addr] = now
                    self.peer_heard = now
                    self.events.append(f"steam|0|peer|lan:{addr[0]}:{addr[1]}")
                    out.append((addr, pkt))
                else:
                    try:
                        self.sock.sendto(b"full|0", addr)
                    except OSError:
                        pass
        return out

    def receive_q(self):
        return []

    def tick(self):
        now = time.monotonic()
        if self.hosting and self.sock and now - self.last_announce >= ANNOUNCE_EVERY:
            self.last_announce = now
            world, name, version = self.hosting
            msg = PREFIX + f"{world}|{name}|{version}|{self.port()}".encode("utf-8")
            try:
                self.disc.sendto(msg, self.announce_to)
            except OSError:
                pass
        while True:
            try:
                pkt, addr = self.disc.recvfrom(2048)
            except BlockingIOError:
                return
            except (ConnectionResetError, OSError):
                continue
            if not pkt.startswith(PREFIX):
                continue
            parts = pkt[len(PREFIX):].decode("utf-8", "replace").split("|")
            if len(parts) != 4 or not parts[3].isdigit():
                continue
            world, name, version, port = (_clean(p) for p in parts)
            self.events.append(f"steam|0|lanserver|{addr[0]}:{port}|{world}|{name}|{version}")

    def take_events(self):
        ev, self.events = self.events, []
        return ev

    def close(self):
        self.leave()
        self.disc.close()
