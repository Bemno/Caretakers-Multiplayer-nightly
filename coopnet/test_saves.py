import os
import time

import saves

SID = "76561190000000001"


def _tree(tmp_path):
    root = tmp_path / "SaveGames"
    sp = root / SID
    sp.mkdir(parents=True)
    store = tmp_path / saves.STORE
    store.mkdir()
    for n in (0, 1, 5):
        (sp / f"{SID}_{n}.sav").write_bytes(b"sp%d" % n)
    (sp / f"{SID}_AutoSave_0.sav").write_bytes(b"spelarens autosave")
    backups = tmp_path / "SaveGameBackups" / SID
    backups.mkdir(parents=True)
    (backups / f"{SID}_AutoSave_0_2026-11-09_21_57_09.sav").write_bytes(b"gammal backup")
    (store / "a.sav").write_bytes(b"a")
    (store / "_klient.sav").write_bytes(b"k")
    return saves.Saves(str(root / "Coop"))


def test_list_worlds_hides_client_copy(tmp_path):
    s = _tree(tmp_path)
    assert [name for name, _ in s.worlds()] == ["a"]


def test_list_singleplayer_slots(tmp_path):
    s = _tree(tmp_path)
    assert [n for n, _ in s.sp_slots()] == [0, 1, 5]


def test_delete_moves_world_aside(tmp_path):
    s = _tree(tmp_path)
    s.delete("a")
    assert s.worlds() == []
    kept = os.listdir(os.path.join(s.store, saves.TRASH))
    assert len(kept) == 1 and kept[0].startswith("a_")


def test_delete_refuses_client_copy_and_paths(tmp_path):
    import pytest
    s = _tree(tmp_path)
    (tmp_path / saves.STORE / "sub").mkdir()
    (tmp_path / saves.STORE / "sub" / "b.sav").write_bytes(b"b")
    for bad in ("_klient", "../a", "sub\\b", "sub/b", "finns-inte"):
        with pytest.raises((ValueError, FileNotFoundError)):
            s.delete(bad)
    assert [n for n, _ in s.worlds()] == ["a"]
    assert (tmp_path / saves.STORE / "sub" / "b.sav").exists()


def test_rename_world(tmp_path):
    s = _tree(tmp_path)
    s.rename("a", "Huset")
    assert [n for n, _ in s.worlds()] == ["Huset"]


def test_rename_refuses_taken_and_bad_names(tmp_path):
    import pytest
    s = _tree(tmp_path)
    (tmp_path / saves.STORE / "b.sav").write_bytes(b"b")
    for old, new in (("a", "b"), ("a", "../x"), ("a", ""), ("a", "_klient"), ("finns-inte", "c")):
        with pytest.raises((ValueError, FileNotFoundError, FileExistsError)):
            s.rename(old, new)
    assert sorted(n for n, _ in s.worlds()) == ["a", "b"]


def test_import_copies_and_leaves_original(tmp_path):
    s = _tree(tmp_path)
    name = s.import_slot(5)
    assert name.endswith("_import")
    assert (tmp_path / saves.STORE / f"{name}.sav").read_bytes() == b"sp5"
    assert (tmp_path / "SaveGames" / SID / f"{SID}_5.sav").read_bytes() == b"sp5"


def test_import_twice_same_minute_gets_new_name(tmp_path):
    s = _tree(tmp_path)
    assert s.import_slot(5) != s.import_slot(5)


def test_guard_restores_autosave_and_backups(tmp_path):
    s = _tree(tmp_path)
    s.guard_on()
    sp = tmp_path / "SaveGames" / SID
    backups = tmp_path / "SaveGameBackups" / SID
    time.sleep(0.05)
    (sp / f"{SID}_AutoSave_0.sav").write_bytes(b"coop skrev har")
    (sp / f"{SID}_AutoSave_1.sav").write_bytes(b"ny autosave")
    old_backup = backups / f"{SID}_AutoSave_0_2026-11-09_21_57_09.sav"
    old_backup.unlink()
    (backups / f"{SID}_AutoSave_0_2026-11-10_19_05_28.sav").write_bytes(b"ny backup")
    restored = s.guard_check()
    assert restored
    assert (sp / f"{SID}_AutoSave_0.sav").read_bytes() == b"spelarens autosave"
    assert not (sp / f"{SID}_AutoSave_1.sav").exists()
    assert old_backup.read_bytes() == b"gammal backup"
    assert sorted(os.listdir(backups)) == [old_backup.name]
    assert (sp / f"{SID}_1.sav").read_bytes() == b"sp1"


def test_guard_restores_singleplayer_slots_saved_from_the_game_menu(tmp_path):
    s = _tree(tmp_path)
    s.guard_on()
    sp = tmp_path / "SaveGames" / SID
    time.sleep(0.05)
    (sp / f"{SID}_1.sav").write_bytes(b"coop-varlden over spelarens plats")
    (sp / f"{SID}_4.sav").write_bytes(b"ny plats fran coop")
    s.guard_check()
    assert (sp / f"{SID}_1.sav").read_bytes() == b"sp1"
    assert not (sp / f"{SID}_4.sav").exists()


def test_guard_sets_aside_what_it_replaces_or_removes(tmp_path):
    s = _tree(tmp_path)
    s.guard_on()
    sp = tmp_path / "SaveGames" / SID
    time.sleep(0.05)
    (sp / f"{SID}_1.sav").write_bytes(b"nyare singleplayer")
    (sp / f"{SID}_7.sav").write_bytes(b"ny singleplayer-plats")
    saves.Saves(str(tmp_path / "SaveGames" / "Coop")).recover_leftover()
    aside = tmp_path / saves.STORE / saves.TRASH / "singleplayer"
    kept = sorted(p.read_bytes() for p in aside.iterdir())
    assert kept == [b"ny singleplayer-plats", b"nyare singleplayer"]


def test_guard_leaves_account_save_alone(tmp_path):
    s = _tree(tmp_path)
    sp = tmp_path / "SaveGames" / SID
    backups = tmp_path / "SaveGameBackups" / SID
    (sp / "Account.sav").write_bytes(b"konto fore")
    s.guard_on()
    time.sleep(0.05)
    (sp / "Account.sav").write_bytes(b"konto efter coop")
    (backups / "Account_2026-12-07_15_25_38.sav").write_bytes(b"spelets backup")
    assert s.guard_check() == []
    s.guard_off()
    assert (sp / "Account.sav").read_bytes() == b"konto efter coop"
    assert (backups / "Account_2026-12-07_15_25_38.sav").exists()


def test_guard_keeps_account_save_created_in_session(tmp_path):
    s = _tree(tmp_path)
    sp = tmp_path / "SaveGames" / SID
    s.guard_on()
    time.sleep(0.05)
    (sp / "Account.sav").write_bytes(b"nytt konto")
    assert s.guard_check() == []
    assert (sp / "Account.sav").read_bytes() == b"nytt konto"


def test_guard_ignores_account_save_in_old_vault(tmp_path):
    sp = tmp_path / "SaveGames" / SID
    s = _tree(tmp_path)
    (sp / "Account.sav").write_bytes(b"konto fore")
    os.makedirs(s.vault)
    import json
    copy = os.path.join(s.vault, "0.sav")
    with open(copy, "wb") as f:
        f.write(b"konto fore")
    acc = str(sp / "Account.sav")
    with open(os.path.join(s.vault, "manifest.json"), "w", encoding="utf-8") as f:
        json.dump({acc: {"copy": copy, "size": 1, "mtime": 0}, "_dirs": []}, f)
    (sp / "Account.sav").write_bytes(b"konto efter krasch")
    s.recover_leftover()
    assert (sp / "Account.sav").read_bytes() == b"konto efter krasch"


def test_guard_leaves_untouched_files_alone(tmp_path):
    s = _tree(tmp_path)
    s.guard_on()
    assert s.guard_check() == []


def test_guard_survives_restart_and_off_cleans_up(tmp_path):
    s = _tree(tmp_path)
    s.guard_on()
    sp = tmp_path / "SaveGames" / SID
    (sp / f"{SID}_AutoSave_0.sav").write_bytes(b"coop skrev har")
    s2 = saves.Saves(str(tmp_path / "SaveGames" / "Coop"))
    assert s2.recover_leftover()
    assert (sp / f"{SID}_AutoSave_0.sav").read_bytes() == b"spelarens autosave"
    assert not (tmp_path / saves.STORE / ".vakt").exists()
    assert s2.recover_leftover() == []


def test_worlds_are_outside_savegames_between_sessions(tmp_path):
    s = _tree(tmp_path)
    coop = tmp_path / "SaveGames" / "Coop"
    assert not coop.exists()
    # The guest receives a new client copy before the session starts.
    coop.mkdir()
    (coop / "_klient.sav").write_bytes(b"ny kopia")
    s.guard_on()
    assert (coop / "a.sav").read_bytes() == b"a"
    assert (coop / "_klient.sav").read_bytes() == b"ny kopia"
    assert [n for n, _ in s.worlds()] == ["a"]
    (coop / "a.sav").write_bytes(b"a sparad")
    backups = tmp_path / "SaveGameBackups" / "Coop"
    backups.mkdir(parents=True)
    (backups / "a_2026.sav").write_bytes(b"spelets kopia")
    s.guard_off()
    assert not coop.exists()
    assert not backups.exists()
    store = tmp_path / saves.STORE
    assert (store / "a.sav").read_bytes() == b"a sparad"
    assert (store / "_klient.sav").read_bytes() == b"ny kopia"
    assert (store / saves.BACKUPS / "a_2026.sav").exists()
    assert [n for n, _ in s.worlds()] == ["a"]


def test_leftover_session_moves_worlds_out_and_old_vault_along(tmp_path):
    s = _tree(tmp_path)
    s.guard_on()
    sp = tmp_path / "SaveGames" / SID
    (sp / f"{SID}_1.sav").write_bytes(b"skrivet i coop")
    s2 = saves.Saves(str(tmp_path / "SaveGames" / "Coop"))
    s2.recover_leftover()
    assert (sp / f"{SID}_1.sav").read_bytes() == b"sp1"
    assert not (tmp_path / "SaveGames" / "Coop").exists()
    assert (tmp_path / saves.STORE / "a.sav").exists()


def test_move_all_skips_a_file_the_other_coopnet_moved(tmp_path, monkeypatch):
    src, dst = tmp_path / "src", tmp_path / "dst"
    src.mkdir()
    (src / "a.sav").write_text("a")
    (src / "b.sav").write_text("b")
    real = os.replace

    def racing(a, b):
        if a.endswith("a.sav"):
            os.remove(a)
            raise FileNotFoundError(a)
        real(a, b)

    monkeypatch.setattr(saves.os, "replace", racing)
    saves._move_all(str(src), str(dst))
    assert (dst / "b.sav").read_text() == "b"


def test_guard_on_full_disk_leaves_no_half_vault(tmp_path, monkeypatch):
    s = _tree(tmp_path)
    real = saves.shutil.copy2
    calls = []

    def copy2(src, dst, *a, **k):
        calls.append(src)
        if len(calls) == 2:
            raise OSError(28, "No space left on device")
        return real(src, dst, *a, **k)

    monkeypatch.setattr(saves.shutil, "copy2", copy2)
    try:
        s.guard_on()
        assert False, "guard_on should raise"
    except OSError:
        pass
    assert not os.path.exists(s.vault)
    assert not s.in_session


def test_prune_keeps_newest_autosaves_of_all_worlds(tmp_path):
    s = _tree(tmp_path)
    store = tmp_path / saves.STORE
    kopior = store / saves.BACKUPS
    kopior.mkdir()
    names = [f"Auto-Slot{i % 2 + 1}-20261130-1800{i:02d}" for i in range(7)]
    for i, n in enumerate(names):
        p = store / f"{n}.sav"
        p.write_bytes(b"x")
        os.utime(p, (1000 + i, 1000 + i))
        (kopior / f"{n}_2026-11-30_18_00_00.sav").write_bytes(b"b")
    (kopior / "Slot1_2026-11-30_18_00_00.sav").write_bytes(b"b")
    gone = s.prune_autosaves(5)
    assert sorted(gone) == sorted(names[:2])
    left = [n for n, _ in s.worlds()]
    assert "a" in left and all(n in left for n in names[2:])
    assert sorted(os.listdir(kopior)) == sorted([f"{n}_2026-11-30_18_00_00.sav" for n in names[2:]] + ["Slot1_2026-11-30_18_00_00.sav"])


def test_move_all_waits_out_a_folder_being_removed(tmp_path, monkeypatch):
    src = tmp_path / "Coop"
    src.mkdir()
    calls = []

    def listdir(path):
        calls.append(path)
        if len(calls) < 3:
            raise PermissionError(5, "Access is denied")
        raise FileNotFoundError(path)

    monkeypatch.setattr(saves.os, "listdir", listdir)
    monkeypatch.setattr(saves.time, "sleep", lambda s: None)
    saves._move_all(str(src), str(tmp_path / "store"))
    assert len(calls) == 3


def _leftover(tmp_path, seen, pid=999_999_999):
    """A session that died at `seen`: its marker says so, and its process is gone."""
    s = _tree(tmp_path)
    s.guard_on()
    for f in os.listdir(s.vault):
        if f.startswith(saves.OWNER):
            os.remove(os.path.join(s.vault, f))
    marker = os.path.join(s.vault, f"{saves.OWNER}{pid}-1")
    open(marker, "wb").close()
    os.utime(marker, (seen, seen))
    return tmp_path / "SaveGames" / SID, saves.Saves(str(tmp_path / "SaveGames" / "Coop"))


def test_save_made_after_crash_kept(tmp_path):
    sp, s2 = _leftover(tmp_path, time.time() - 3600)
    (sp / f"{SID}_0.sav").write_bytes(b"spelad efter kraschen")
    (sp / f"{SID}_7.sav").write_bytes(b"ny plats efter kraschen")
    assert s2.recover_leftover() == []
    assert (sp / f"{SID}_0.sav").read_bytes() == b"spelad efter kraschen"
    assert (sp / f"{SID}_7.sav").read_bytes() == b"ny plats efter kraschen"
    assert not os.path.exists(s2.vault)


def test_autosave_during_session_restored(tmp_path):
    seen = time.time() + 3600
    sp, s2 = _leftover(tmp_path, seen)
    (sp / f"{SID}_AutoSave_0.sav").write_bytes(b"coop skrev har")
    (sp / f"{SID}_7.sav").write_bytes(b"coop skapade")
    assert len(s2.recover_leftover()) == 2
    assert (sp / f"{SID}_AutoSave_0.sav").read_bytes() == b"spelarens autosave"
    assert not (sp / f"{SID}_7.sav").exists()


def test_running_session_not_touched(tmp_path):
    import subprocess
    import sys
    other = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)"])
    try:
        sp, s2 = _leftover(tmp_path, time.time())
        os.rename(os.path.join(s2.vault, f"{saves.OWNER}999999999-1"),
                  os.path.join(s2.vault, f"{saves.OWNER}{other.pid}-{saves.process_start(other.pid)}"))
        (sp / f"{SID}_0.sav").write_bytes(b"coop skrev har")
        assert s2.recover_leftover() == []
        s2.guard_off()
        assert os.path.exists(os.path.join(s2.vault, "manifest.json"))
        assert (tmp_path / "SaveGames" / "Coop" / "a.sav").exists()
    finally:
        other.kill()
        other.wait()
    assert s2.recover_leftover()
    assert (sp / f"{SID}_0.sav").read_bytes() == b"sp0"


def test_old_manifest_still_restores(tmp_path):
    sp, s2 = _leftover(tmp_path, 0)
    os.remove(os.path.join(s2.vault, f"{saves.OWNER}999999999-1"))
    (sp / f"{SID}_0.sav").write_bytes(b"coop skrev har")
    assert s2.recover_leftover()
    assert (sp / f"{SID}_0.sav").read_bytes() == b"sp0"


def test_pid_reused_is_not_owner(tmp_path):
    sp, s2 = _leftover(tmp_path, time.time() + 60, pid=os.getppid())
    (sp / f"{SID}_0.sav").write_bytes(b"coop skrev har")
    assert s2.recover_leftover()
    assert (sp / f"{SID}_0.sav").read_bytes() == b"sp0"


def test_guard_check_keeps_marker_fresh(tmp_path):
    s = _tree(tmp_path)
    s.guard_on()
    marker = [os.path.join(s.vault, f) for f in os.listdir(s.vault) if f.startswith(saves.OWNER)]
    assert len(marker) == 1
    os.utime(marker[0], (1000, 1000))
    s.guard_check()
    assert os.path.getmtime(marker[0]) > time.time() - 5


def test_restore_cut_short_leaves_no_half_save(tmp_path, monkeypatch):
    import pytest
    seen = time.time()
    sp, s2 = _leftover(tmp_path, seen)
    (sp / f"{SID}_0.sav").write_bytes(b"coop skrev har")
    real = saves.shutil.copy2

    def killed(src, dst, *a, **k):
        with open(dst, "wb") as f:
            f.write(b"s")
        raise KeyboardInterrupt

    monkeypatch.setattr(saves.shutil, "copy2", killed)
    with pytest.raises(KeyboardInterrupt):
        s2.recover_leftover()
    monkeypatch.setattr(saves.shutil, "copy2", real)
    monkeypatch.setattr(saves, "AFTER", -3600)
    saves.Saves(str(tmp_path / "SaveGames" / "Coop")).recover_leftover()
    assert (sp / f"{SID}_0.sav").read_bytes() == b"sp0"


def test_vault_cut_short_while_dropped(tmp_path, monkeypatch):
    sp, s2 = _leftover(tmp_path, time.time())
    first = []
    real = os.remove
    monkeypatch.setattr(saves.os, "remove", lambda p, *a, **k: (first.append(str(p)), real(p, *a, **k))[1])
    s2.guard_off()
    assert [p for p in first if saves.OWNER not in p][0].endswith("manifest.json")


class Held:
    """A file another program has open without letting it be replaced (antivirus, cloud sync)."""

    def __init__(self, path):
        import ctypes
        from ctypes import wintypes
        self.k = ctypes.WinDLL("kernel32", use_last_error=True)
        self.k.CreateFileW.restype = wintypes.HANDLE
        self.k.CloseHandle.argtypes = [wintypes.HANDLE]
        self.h = self.k.CreateFileW(str(path), 0x80000000, 1 | 2, None, 3, 0, None)
        assert self.h != wintypes.HANDLE(-1).value

    def close(self):
        self.k.CloseHandle(self.h)


def test_held_save_keeps_the_vault(tmp_path):
    """A save that cannot be put back when the player leaves: the others go back, and it does at the next try."""
    import pytest
    s = _tree(tmp_path)
    s.guard_on()
    sp = tmp_path / "SaveGames" / SID
    held, other = sp / f"{SID}_0.sav", sp / f"{SID}_5.sav"
    held.write_bytes(b"coop")
    other.write_bytes(b"coop")
    h = Held(held)
    with pytest.raises(OSError):
        s.guard_end()
    assert other.read_bytes() == b"sp5"
    h.close()
    s.recover_leftover()
    assert held.read_bytes() == b"sp0" and not os.path.exists(s.vault) and [w for w, _ in s.worlds()] == ["a"]


def test_held_world_does_not_roll_back_later_saves(tmp_path):
    """The world could not leave SaveGames/Coop; the player's saves from then on are their own."""
    import pytest
    s = _tree(tmp_path)
    s.guard_on()
    h = Held(tmp_path / "SaveGames/Coop/a.sav")
    with pytest.raises(OSError):
        s.guard_end()
    h.close()
    own = tmp_path / "SaveGames" / SID / f"{SID}_0.sav"
    own.write_bytes(b"singleplayer afterwards")
    os.utime(own, (time.time() + 7200,) * 2)
    saves.Saves(str(tmp_path / "SaveGames" / "Coop")).recover_leftover()
    assert own.read_bytes() == b"singleplayer afterwards"
    assert [w for w, _ in s.worlds()] == ["a"] and not os.path.exists(s.vault)


def test_new_session_after_a_held_world(tmp_path):
    """Hosting again before the last session was cleared: saves made in between stay."""
    import pytest
    s = _tree(tmp_path)
    s.guard_on()
    h = Held(tmp_path / "SaveGames/Coop/a.sav")
    with pytest.raises(OSError):
        s.guard_end()
    h.close()
    own = tmp_path / "SaveGames" / SID / f"{SID}_0.sav"
    own.write_bytes(b"in between")
    os.utime(own, (time.time() + 7200,) * 2)
    s.guard_on()
    own.write_bytes(b"coop")
    s.guard_end()
    assert own.read_bytes() == b"in between"


def test_held_at_the_start_does_not_raise(tmp_path):
    s = _tree(tmp_path)
    s.guard_on()
    own = tmp_path / "SaveGames" / SID / f"{SID}_0.sav"
    own.write_bytes(b"coop")
    h = Held(own)
    new = saves.Saves(str(tmp_path / "SaveGames" / "Coop"))
    assert new.recover_leftover() == []
    h.close()
    assert new.recover_leftover() and own.read_bytes() == b"sp0"
