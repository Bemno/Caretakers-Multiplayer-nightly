import ctypes

import steam


class FakeDll:
    def __init__(self):
        self.inbox, self.sent, self.keep = [], [], []

    def SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel(self, msgs, channel, buf, limit):
        got, self.inbox = self.inbox, []
        for i, (sender, data) in enumerate(got):
            raw = ctypes.create_string_buffer(data)
            m = steam.NetMessage(ctypes.addressof(raw), len(data), 0, steam.Identity.of(sender))
            self.keep.append((raw, m))
            buf[i] = ctypes.pointer(m)
        return len(got)

    def SteamAPI_SteamNetworkingMessage_t_Release(self, m):
        pass

    def SteamAPI_ISteamNetworkingMessages_SendMessageToUser(self, msgs, ident, data, size, flags, channel):
        self.sent.append((ident._obj.steam_id, data, channel))


def _link():
    link = steam.SteamLink.__new__(steam.SteamLink)
    link.dll, link.msgs, link.peer, link.peer_heard, link.events = FakeDll(), None, None, 0, []
    link.buf = (ctypes.POINTER(steam.NetMessage) * 64)()
    return link


def test_third_player_is_told_the_game_is_full(monkeypatch):
    link = _link()
    link.dll.inbox = [(1, b"hello|1")]
    assert link.receive() == [b"hello|1"]
    link.dll.inbox = [(2, b"hello|1"), (2, b"pos|2"), (1, b"pos|2")]
    assert link.receive() == [b"pos|2"]
    assert (link.peer, link.dll.sent) == (1, [(2, b"full|0", 0)])

    monkeypatch.setattr(steam, "PEER_QUIET", -1)
    link.dll.inbox = [(2, b"hello|3")]
    assert link.receive() == [b"hello|3"]
    assert (link.peer, len(link.dll.sent)) == (2, 1)
