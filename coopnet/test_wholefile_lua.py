"""wholefile.lua, and that inv.lua writes a player's things only through it."""
import os
import re

import pytest

lupa = pytest.importorskip("lupa")
SCRIPTS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "mod", "CoopSync", "Scripts")


def _source(name):
    with open(os.path.join(SCRIPTS, name + ".lua"), encoding="utf-8") as f:
        return f.read()


@pytest.fixture
def lua():
    return lupa.LuaRuntime(unpack_returned_tuples=True)


def _writer(lua):
    return lua.execute(_source("wholefile"))


def test_the_new_text_takes_the_old_ones_place(lua, tmp_path):
    p = tmp_path / "inv_a.txt"
    p.write_text("old")
    assert _writer(lua)(str(p), "new\n")
    assert p.read_bytes() == b"new\n" and os.listdir(tmp_path) == ["inv_a.txt"]


@pytest.mark.parametrize("step", ["write", "close"])
def test_a_full_disk_keeps_the_old_file(lua, tmp_path, step):
    p = tmp_path / "inv_a.txt"
    p.write_text("old")
    lua.globals().step = step
    lua.execute("""
        local open = io.open
        io.open = function(path, mode)
            local f, err = open(path, mode)
            if not f or mode ~= "wb" then return f, err end
            return {
                write = function(_, t)
                    if step == "write" then return nil, "No space left on device" end
                    return f:write(t)
                end,
                close = function()
                    f:close()
                    if step == "close" then return nil, "No space left on device" end
                    return true
                end }
        end""")
    done, why = _writer(lua)(str(p), "new")
    assert not done and "space" in why
    assert p.read_text() == "old" and os.listdir(tmp_path) == ["inv_a.txt"]


def test_a_file_left_as_tmp_is_not_lost_by_a_failed_write(lua, tmp_path):
    p = tmp_path / "inv_a.txt"
    (tmp_path / "inv_a.txt.tmp").write_text("last good")
    lua.execute("""
        local open = io.open
        io.open = function(path, mode)
            if mode == "wb" then return nil, "No space left on device" end
            return open(path, mode)
        end""")
    assert not _writer(lua)(str(p), "new")[0]
    assert p.read_text() == "last good"


def test_the_inventories_are_written_only_that_way():
    assert not re.search(r'io\.open\([^)]*"[wa]b?"', _source("inv"))
