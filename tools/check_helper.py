#!/usr/bin/env python3
"""Interroge le vrai helper natif et vérifie la forme exacte de ses réponses.

Les tests Blood lisent des réponses écrites à la main : seul ce contrôle voit un helper qui envoie 1
au lieu de true. N'enregistre aucun son, ne lit aucune clé, ne touche pas au presse-papiers.
Usage : python3 tools/check_helper.py <chemin du helper>
"""

import base64
import json
import os
import queue
import socket
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
MIC = ("authorized", "denied", "not_determined", "restricted")
SYS = ("authorized", "denied", "not_determined")


class Helper:
    def __init__(self, path):
        self.p = subprocess.Popen([path], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.lines = queue.Queue()
        self.events = queue.Queue()
        self.n = 0
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for raw in self.p.stdout:
            msg = json.loads(raw.decode("utf-8"))
            (self.events if "event" in msg else self.lines).put(msg)

    def ask(self, cmd, **args):
        self.n += 1
        self.p.stdin.write((json.dumps(dict(args, id=self.n, cmd=cmd)) + "\n").encode("utf-8"))
        self.p.stdin.flush()
        while True:
            msg = self.lines.get(timeout=20)
            if msg.get("id") == self.n:
                return msg


failures = []


def check(name, msg, ok, /, **fields):
    """ok : valeur attendue. fields : type exact, tuple de valeurs admises, ou valeur."""
    bad = [] if msg.get("ok") is ok else ["ok=%r" % msg.get("ok")]
    for key, want in fields.items():
        got = msg.get(key)
        if isinstance(want, type):
            good = type(got) is want  # exact : 1 n'est pas un bool
        elif isinstance(want, tuple):
            good = got in want
        else:
            good = type(got) is type(want) and got == want
        if not good:
            bad.append("%s=%r" % (key, got))
    print(("ok    " if not bad else "ECHEC ") + name + (" : " + ", ".join(bad) if bad else ""))
    if bad:
        failures.append(name)


def pill_is_full():
    """Windows : la pastille est peinte sur toute la hauteur de sa fenêtre, pas écrasée en haut."""
    import ctypes
    from ctypes import wintypes

    user = ctypes.WinDLL("user32")
    gdi = ctypes.WinDLL("gdi32")
    user.SetProcessDPIAware()
    user.FindWindowW.restype = wintypes.HWND
    user.FindWindowW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR]
    user.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
    user.GetDC.restype = wintypes.HDC
    user.GetDC.argtypes = [wintypes.HWND]
    gdi.GetPixel.restype = wintypes.COLORREF
    gdi.GetPixel.argtypes = [wintypes.HDC, ctypes.c_int, ctypes.c_int]
    r = wintypes.RECT()
    hwnd = user.FindWindowW("PlumePillWindow", None)
    if not hwnd or not user.GetWindowRect(hwnd, ctypes.byref(r)):
        return "fenêtre absente"
    dc = user.GetDC(None)
    # À 14 px du bord gauche : le fond, avant l'icône, en haut, au milieu et en bas.
    h = r.bottom - r.top
    got = ["%06x" % gdi.GetPixel(dc, r.left + h * 14 // 40, r.top + h * k // 8) for k in (2, 4, 6)]
    return "" if got == ["151515"] * 3 else "couleurs " + " ".join(got)


def check_warm(h, drop):
    """La requête réutilise la connexion ouverte d'avance, et survit si le serveur l'a fermée (drop)."""
    seen = []
    srv = socket.create_server(("127.0.0.1", 0))

    def serve(conn, n):
        try:
            answer(conn, n)
        except OSError:
            pass  # le helper a coupé sa connexion

    def answer(conn, n):
        with conn, conn.makefile("rb") as f:
            while True:
                line = f.readline()
                if not line:
                    return
                size = 0
                while True:
                    head = f.readline().strip().lower()
                    if not head:
                        break
                    if head.startswith(b"content-length:"):
                        size = int(head.split(b":")[1])
                body = f.read(size)
                seen.append((n, line.split()[0].decode(), body))
                if drop and n == 1 and size:
                    return
                conn.sendall(b"HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n")

    def accept():
        n = 0
        while True:
            try:
                conn, _ = srv.accept()
            except OSError:
                return
            n += 1
            threading.Thread(target=serve, args=(conn, n), daemon=True).start()

    threading.Thread(target=accept, daemon=True).start()
    url = "http://127.0.0.1:%d/v1" % srv.getsockname()[1]
    name = "connexion ouverte d'avance" + (", fermée par le serveur" if drop else "")
    check(name, h.ask("http.warm", urls=[url]), True)
    time.sleep(1)
    r = h.ask("http.request", method="POST", url=url, headers={}, body_base64=base64.b64encode(b"abc").decode("ascii"), timeout_s=5)
    check(name + ", requête", r, True, status=200)
    want = [(1, "HEAD", b""), (1, "POST", b"abc")] + ([(2, "POST", b"abc")] if drop else [])
    check(name + ", trajet" + ("" if seen == want else " %r" % seen), {"ok": seen == want}, True)
    srv.close()


def main():
    h = Helper(os.path.abspath(sys.argv[1]))
    check("ping", h.ask("ping"), True, version=str)
    check("permissions.status", h.ask("permissions.status"), True, accessibility=bool, microphone=MIC, system_audio=SYS)

    r = h.ask("audio.inputs")
    check("audio.inputs", r, True, devices=list)
    for d in r.get("devices") or []:
        check("audio.inputs, une entrée", dict(d, ok=True), True, uid=str, name=str, is_default=bool)

    check("escape.monitor coupé", h.ask("escape.monitor", enabled=False), True, enabled=False, accessibility=bool, **{"global": bool})
    check("prevent_sleep", h.ask("prevent_sleep", enabled=False), True, enabled=False)
    check("raccourci, créneau inconnu", h.ask("hotkey.register", slot="x", key_code=49, modifiers=6144), False, error="bad_request")
    check("raccourci sans modificateur", h.ask("hotkey.register", slot="dictation", key_code=49, modifiers=0), False, error="hotkey_failed")
    r = h.ask("hotkey.register", slot="dictation", key_code=49, modifiers=6144)
    if r.get("ok") is True:
        check("raccourci enregistré", r, True, slot="dictation", key_code=49, modifiers=6144)
    else:
        check("raccourci refusé avec sa raison", r, False, error=("accessibility", "hotkey_taken", "tap_failed"))
    check("raccourci retiré", h.ask("hotkey.unregister", slot="dictation"), True)

    for kind in ("start", "stop"):
        check("sound.play " + kind, h.ask("sound.play", kind=kind), True, played=bool)

    check("pill.show", h.ask("pill.show"), True)
    check("pill.update", h.ask("pill.update", level=0.5, duration_ms=65000, text="", state="listening"), True)
    if sys.platform == "win32":
        time.sleep(1)
        why = pill_is_full()
        check("pastille peinte en entier" + (" (" + why + ")" if why else ""), {"ok": not why}, True)
    check("pill.hide", h.ask("pill.hide"), True)

    check("detect.start", h.ask("detect.start"), True)
    ev = h.events.get(timeout=20)
    check("événement mic_processes", dict(ev, ok=True), True, event="mic_processes", apps=list, open=list)
    check("detect.stop", h.ask("detect.stop"), True)

    # Le vrai chemin d'une reformulation : helper, HTTP, serveur de texte.
    env = dict(os.environ, FAKE_TEXT_KEY="cle-factice")
    state = tempfile.mkdtemp(prefix="plume-contrat-")
    port = 18093
    srv = subprocess.Popen([sys.executable, os.path.join(HERE, "fake_server.py"), "--port", str(port), "--state-dir", state], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        url = "http://127.0.0.1:%d/v1" % port
        head = {"Authorization": "Bearer cle-factice", "Content-Type": "application/json"}
        for _ in range(40):
            r = h.ask("http.request", method="GET", url=url + "/models", headers=head, timeout_s=5)
            if r.get("ok") is True:
                break
            threading.Event().wait(0.25)
        check("liste des modèles", r, True, status=200, body=str)
        check("connexions, urls absent", h.ask("http.warm"), False, error="bad_request")
        body = {"model": "plume-clean", "messages": [{"role": "system", "content": "Nettoie."}, {"role": "user", "content": "euh déjà"}]}
        b64 = base64.b64encode(json.dumps(body).encode("utf-8")).decode("ascii")
        r = h.ask("http.request", method="POST", url=url + "/chat/completions", headers=head, body_base64=b64, timeout_s=10)
        check("reformulation", r, True, status=200, body=str)
        text = json.loads(r["body"])["choices"][0]["message"]["content"] if r.get("status") == 200 else ""
        check("reformulation, texte rendu", {"ok": bool(text.strip())}, True)
        r = h.ask("http.request", method="POST", url=url + "/chat/completions", headers={"Authorization": "Bearer non", "Content-Type": "application/json"}, body_base64=b64, timeout_s=10)
        check("clé refusée", r, True, status=401, body=str)
    finally:
        srv.kill()
        srv.wait()
    check("serveur injoignable", h.ask("http.request", method="GET", url="http://127.0.0.1:%d/v1/models" % port, headers={}, timeout_s=5), False, error=str)

    check_warm(h, False)
    check_warm(h, True)

    h.p.stdin.close()
    try:
        h.p.wait(timeout=10)
    except subprocess.TimeoutExpired:
        h.p.kill()
    if failures:
        print("ECHEC : %d réponse(s) du helper hors contrat" % len(failures))
        return 1
    print("ok: le vrai helper respecte le contrat lu par Plume")
    return 0


if __name__ == "__main__":
    sys.exit(main())
