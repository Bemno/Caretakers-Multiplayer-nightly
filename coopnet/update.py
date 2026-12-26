"""Self-update from the public GitHub releases.

Only active when update.ini sits in the mod folder (the installer and the
manual zip write it; the Nexus zip leaves it out, Nexus forbids updaters).
The check and the download run in a thread; the installer runs after the game
has closed, silently, and starts the game again through Steam.
"""
import configparser
import hashlib
import json
import os
import pathlib
import re
import shutil
import tempfile
import threading
import urllib.request
import zipfile

import tls

RELEASES = {
    "stable": "https://api.github.com/repos/Bemno/Caretakers-Multiplayer/releases/latest",
    "nightly": "https://api.github.com/repos/Bemno/Caretakers-Multiplayer-nightly/releases/latest",
}
# In the mod folder: update.ini is replaced by every install.
CHANNEL_FILE = "update_channel.txt"
AGENT = "Caretakers-Multiplayer-updater"
SETUP_PREFIX = "Caretakers-Multiplayer-Setup-"


def parse_version(text):
    """0.2.98 -> (0, 2, 98), the nightly 0.2.98-n3 -> (0, 2, 98, 3)."""
    m = re.fullmatch(r"v?(\d+)\.(\d+)\.(\d+)(?:-n(\d+))?", text.strip())
    return tuple(int(p) for p in m.groups() if p is not None) if m else None


def is_nightly(version):
    return len(version) > 3


def order(version):
    """Sort key: the nightlies of 0.2.98 come before 0.2.98 itself."""
    return version if is_nightly(version) else version + (float("inf"),)


def show(version):
    return ".".join(map(str, version[:3])) + (f"-n{version[3]}" if is_nightly(version) else "")


def read_ini(path):
    cp = configparser.ConfigParser()
    if not cp.read(path, encoding="utf-8") or not cp.has_section("update"):
        return None
    return dict(cp["update"])


def under_wine():
    try:
        import ctypes
        return hasattr(ctypes.WinDLL("ntdll"), "wine_get_version")
    except (OSError, AttributeError):
        return False


def pick_setup(release, wine=False):
    """The Windows installer, or under Wine (Linux, Proton) the manual zip:
    the installer's Windows logic does not fit a Proton prefix."""
    for a in release.get("assets", []):
        name = a.get("name", "")
        if name.endswith("-manual.zip") if wine else (name.startswith(SETUP_PREFIX) and name.endswith(".exe")):
            digest = a.get("digest") or ""
            if digest.startswith("sha256:"):
                return a["browser_download_url"], digest[7:].lower(), a.get("size", 0)
    return None


def release_version(mod_dir):
    """The Linux launcher installs without update.ini; Scripts/release.lua
    (return "x.y.z") carries the version in every release."""
    try:
        text = pathlib.Path(mod_dir, "Scripts", "release.lua").read_text(encoding="utf-8")
    except OSError:
        return None
    m = re.search(r'"([\d.]+(?:-n\d+)?)"', text)
    return {"version": m.group(1)} if m else None


def game_dir(mod_dir):
    """The game folder for .../Voyage/Binaries/Win64/ue4ss/Mods/CoopSync, or None when
    the mod sits somewhere shallower (copied in by hand): that is no game folder."""
    try:
        # <game>\Voyage\Binaries\Win64\ue4ss\Mods\CoopSync
        return pathlib.Path(mod_dir).parents[5]
    except IndexError:
        return None


class Updater:
    def __init__(self, mod_dir, fetch=None, wine=None):
        self.mod_dir = mod_dir
        self.wine = under_wine() if wine is None else wine
        if mod_dir:
            game = game_dir(mod_dir)
            if game:
                remove_old(game)
        ini = read_ini(os.path.join(mod_dir, "update.ini")) if mod_dir else None
        if not ini and self.wine and mod_dir:
            ini = release_version(mod_dir)
        self.enabled = bool(ini) and ini.get("enabled", "1") != "0"
        self.version = parse_version(ini.get("version", "")) if ini else None
        # Updated by the Linux launcher over a manual zip, update.ini kept saying 0.2.57
        # on 0.2.67 (report 2026-12-18); release.lua comes with the files themselves.
        shipped = release_version(mod_dir) if mod_dir else None
        shipped = parse_version(shipped["version"]) if shipped else None
        if shipped and (not self.version or order(shipped) > order(self.version)):
            self.version = shipped
        self.channel = self._saved_channel()
        self.fetch = fetch or self._fetch
        self.events = []
        self.lock = threading.Lock()
        self.latest = None
        self.asset = None
        self.ready = None       # downloaded and verified installer
        self.busy = False

    def _saved_channel(self):
        try:
            name = pathlib.Path(self.mod_dir or "", CHANNEL_FILE).read_text(encoding="utf-8").strip()
        except OSError:
            name = ""
        if name in RELEASES:
            return name
        return "nightly" if self.version and is_nightly(self.version) else "stable"

    def set_channel(self, name):
        if name not in RELEASES or not self.enabled:
            return
        self.channel = name
        self.latest = self.asset = self.ready = None
        try:
            pathlib.Path(self.mod_dir, CHANNEL_FILE).write_text(name + "\n", encoding="utf-8")
        except OSError as e:
            print(f"coopnet: uppdateringskanalen gick inte att spara: {e}", flush=True)
        self.check(asked=True)

    def _fetch(self, url, dest=None, progress=None):
        req = urllib.request.Request(url, headers={"User-Agent": AGENT, "Accept": "application/vnd.github+json"})
        with urllib.request.urlopen(req, timeout=30, context=tls.context()) as r:
            if dest is None:
                return r.read()
            total = int(r.headers.get("Content-Length") or 0)
            got = 0
            with open(dest, "wb") as f:
                while True:
                    block = r.read(256 * 1024)
                    if not block:
                        break
                    f.write(block)
                    got += len(block)
                    if progress:
                        progress(got, total)

    def _emit(self, line):
        with self.lock:
            self.events.append(line.encode("utf-8"))

    def take_events(self):
        with self.lock:
            out, self.events = self.events, []
        return out

    def _run(self, fn):
        if self.busy:
            return
        self.busy = True

        def wrap():
            try:
                fn()
            except Exception as e:  # network, disk: report and let the player retry
                self._emit(f"update|0|error|{str(e).replace('|', '/')}")
                print(f"coopnet: uppdatering: {e}", flush=True)
            finally:
                self.busy = False
        threading.Thread(target=wrap, daemon=True).start()

    def check(self, asked=False):
        """asked: the player pressed Check for updates, so an answer is wanted
        also when there is nothing newer."""
        if not self.enabled or not self.version:
            if asked:
                self._emit("update|0|unavailable")
            return
        self._run(lambda: self._check(asked))

    def _release(self, channel):
        release = json.loads(self.fetch(RELEASES[channel]))
        latest = parse_version(release.get("tag_name", ""))
        asset = pick_setup(release, self.wine)
        return (latest, asset) if latest and asset else None

    def _newest(self, channel):
        found = [self._release("stable")]
        if channel == "nightly":
            try:
                found.append(self._release("nightly"))
            except (OSError, ValueError) as e:  # no nightly released yet: stable still counts
                print(f"coopnet: nightly gick inte att läsa: {e}", flush=True)
        return max(filter(None, found), key=lambda r: order(r[0]), default=None)

    def _check(self, asked=False):
        channel = self.channel
        newest = self._newest(channel)
        if channel != self.channel:  # the player switched meanwhile
            return self._check(True)
        if not newest:
            return
        latest, asset = newest
        print(f"coopnet: senaste version {show(latest)} ({channel}), egen {show(self.version)}", flush=True)
        back_to_stable = channel == "stable" and is_nightly(self.version)
        if order(latest) > order(self.version) or back_to_stable:
            self.latest, self.asset = latest, asset
            self._emit(f"update|0|available|{show(latest)}")
        elif asked:
            self._emit(f"update|0|latest|{show(self.version)}")

    def download(self):
        if self.asset and not self.ready:
            self._run(self._download)

    def _download(self):
        asset, version = self.asset, show(self.latest)
        url, sha, size = asset
        dest = pathlib.Path(tempfile.gettempdir()) / url.rsplit("/", 1)[-1]
        step = [-1]

        def progress(got, total):
            pct = int(100 * got / (total or size or 1))
            if pct // 5 != step[0]:
                step[0] = pct // 5
                self._emit(f"update|0|progress|{pct}")
        self.fetch(url, dest, progress)
        h = hashlib.sha256()
        with open(dest, "rb") as f:
            for block in iter(lambda: f.read(1 << 20), b""):
                h.update(block)
        if h.hexdigest() != sha:
            dest.unlink(missing_ok=True)
            raise ValueError("checksum mismatch")
        if asset is not self.asset:  # the player switched channel meanwhile
            return self._check(True)
        self.ready = str(dest)
        self._emit(f"update|0|ready|{version}")

    def command(self, args):
        if args and args[0] == "get":
            self.download()
        elif args and args[0] == "check":
            self.check(asked=True)
        elif args and args[0] == "channel" and self.enabled:
            if len(args) > 1:
                self.set_channel(args[1])
            self._emit(f"update|0|channel|{self.channel}")

    def install(self):
        """Called after the game has closed: elevated silent install, then the
        installer starts the game through Steam (runasoriginaluser)."""
        if not self.ready:
            return False
        if not game_dir(self.mod_dir):
            print("coopnet: uppdateraren hittar inte spelmappen, installerar inte", flush=True)
            return False
        if self.wine:
            return self._install_zip()
        import ctypes
        params = f'/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /RESTARTGAME=1 /DIR="{game_dir(self.mod_dir)}"'
        r = ctypes.windll.shell32.ShellExecuteW(None, "runas", self.ready, params, None, 0)
        print(f"coopnet: installerar {self.ready}: {r}", flush=True)
        return r > 32

    def _install_zip(self):
        """Linux: the manual zip over the game folder. coopnet.exe is still
        running, so every existing file is moved aside first (*.old, removed at
        the next start); then the game is started again through Steam."""
        game = game_dir(self.mod_dir)
        with zipfile.ZipFile(self.ready) as z:
            for info in z.infolist():
                parts = pathlib.PurePosixPath(info.filename).parts
                if info.is_dir() or not parts or parts[0] != "Voyage" or ".." in parts:
                    continue
                dest = game.joinpath(*parts)
                dest.parent.mkdir(parents=True, exist_ok=True)
                if dest.exists():
                    old = dest.with_name(dest.name + ".old")
                    old.unlink(missing_ok=True)
                    dest.replace(old)
                with z.open(info) as src, open(dest, "wb") as f:
                    shutil.copyfileobj(src, f)
        print(f"coopnet: installerade {self.ready} i {game}", flush=True)
        try:
            os.startfile("steam://rungameid/1783560")
        except OSError as e:
            print(f"coopnet: kunde inte starta spelet igen: {e}", flush=True)
        return True


def remove_old(game):
    mod = pathlib.Path(game) / "Voyage" / "Binaries" / "Win64" / "ue4ss" / "Mods" / "CoopSync"
    for p in mod.rglob("*.old") if mod.is_dir() else ():
        try:
            p.unlink()
        except OSError:
            pass
