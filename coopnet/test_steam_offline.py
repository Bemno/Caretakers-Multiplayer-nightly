import ctypes
import os
import subprocess
import sys
import time

import pytest

import steam

HERE = os.path.dirname(os.path.abspath(__file__))


def test_missing_dll_raises(tmp_path):
    with pytest.raises(steam.SteamUnavailable):
        steam.SteamLink(str(tmp_path / "finns-inte.dll"), str(tmp_path))


def test_coopnet_runs_lan_only_without_steam(tmp_path):
    p = subprocess.Popen([sys.executable, os.path.join(HERE, "coopnet.py"), "--dir", str(tmp_path),
                          "--savedir", str(tmp_path / "Coop"), "--dll", str(tmp_path / "finns-inte.dll")],
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        inlog = tmp_path / "in.log"
        end = time.monotonic() + 30
        while time.monotonic() < end and not (inlog.exists() and "steam|0|nosteam|" in inlog.read_text(encoding="utf-8")):
            time.sleep(0.1)
        assert "steam|0|nosteam|" in inlog.read_text(encoding="utf-8")
        assert p.poll() is None
    finally:
        p.kill()
        p.wait()


def test_code_roundtrip():
    sid = 76561190000000001
    code = steam.encode_code(sid)
    assert code.startswith("TLC-")
    assert steam.decode_code(code) == sid
    assert steam.decode_code("  " + code.lower() + "\n") == sid
    assert steam.decode_code("hej") is None
    assert steam.decode_code("TLC-") is None


NEW_TEXT = "-coopJoin=76561190000000001 -Caretakers-Multiplayer-joining-a-friends-game"


def test_join_id_reads_old_and_new_text():
    assert steam.join_id(NEW_TEXT) == "76561190000000001"
    assert steam.join_id("-coopJoin=76561190000000001") == "76561190000000001"
    assert steam.join_id("-coopJoin= 76561190000000001 ") == "76561190000000001"
    assert steam.join_id("-coopJoin=") is None
    assert steam.join_id("+connect 1.2.3.4") is None


def test_join_request_from_steam_gives_the_host_id():
    req = steam.JoinRequested(1, NEW_TEXT.encode())
    todo = [steam.CallbackMsg(0, steam.CB_JOIN_REQUESTED, ctypes.addressof(req), ctypes.sizeof(req))]

    class Dll:
        def SteamAPI_ManualDispatch_RunFrame(self, pipe): pass
        def SteamAPI_ManualDispatch_FreeLastCallback(self, pipe): pass

        def SteamAPI_ManualDispatch_GetNextCallback(self, pipe, ref):
            if not todo:
                return False
            ctypes.memmove(ref, ctypes.byref(todo.pop()), ctypes.sizeof(steam.CallbackMsg))
            return True

    link = steam.SteamLink.__new__(steam.SteamLink)
    link.dll, link.pipe, link.events = Dll(), 0, []
    link.tick()
    assert link.events == [b"steam|0|joinrequest|76561190000000001"]
