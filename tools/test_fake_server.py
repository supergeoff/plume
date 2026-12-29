#!/usr/bin/env python3
"""Auto-test autonome du faux serveur Plume (stdlib uniquement).

Lance tools/fake_server.py dans un sous-processus sur un port éphémère et vérifie
les contrats : auth, dictée, tâches, déduplication, nonce, expiration, formats,
cancel, modes d'erreur, serveur de texte, persistance et absence de clés dans les journaux.
"""

import hashlib
import http.client
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SCRIPT = os.path.join(HERE, "fake_server.py")
AUDIO_KEY = "dk" + "_test_fake_audio_key"
TEXT_KEY = "dk" + "_test_fake_text_key"


def free_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def make_flac(nonce=None, marker=b"audio", total_samples=32000):
    """Construit un FLAC minimal avec magie, STREAMINFO et VORBIS_COMMENT optionnel."""
    streaminfo = (
        (4096).to_bytes(2, "big")
        + (4096).to_bytes(2, "big")
        + (0).to_bytes(3, "big")
        + (0).to_bytes(3, "big")
        + ((16000 << 44) | (0 << 41) | (15 << 36) | total_samples).to_bytes(8, "big")
        + b"\x00" * 16
    )
    assert len(streaminfo) == 34
    has_nonce = nonce is not None
    hdr0 = bytes([0x00 if has_nonce else 0x80, 0, 0, len(streaminfo)])
    out = b"fLaC" + hdr0 + streaminfo
    if has_nonce:
        comment = ("PLUME_NONCE=" + str(nonce)).encode("utf-8")
        vendor = b"plume-fake"
        block = (
            len(vendor).to_bytes(4, "little")
            + vendor
            + (1).to_bytes(4, "little")
            + len(comment).to_bytes(4, "little")
            + comment
        )
        out += bytes([0x84]) + len(block).to_bytes(3, "big") + block
    out += b"FAKE-AUDIO-" + marker + b"\x00" * 64
    return out


def multipart_body(fields, file_bytes, filename="audio.flac", boundary="----plume-fake-test"):
    b = boundary.encode("ascii")
    chunks = []
    for name, value in fields:
        chunks.append(b"--" + b + b"\r\n")
        chunks.append(
            ('Content-Disposition: form-data; name="%s"\r\n\r\n' % name).encode("utf-8")
        )
        chunks.append(value.encode("utf-8") + b"\r\n")
    chunks.append(b"--" + b + b"\r\n")
    chunks.append(
        (
            'Content-Disposition: form-data; name="file"; filename="%s"\r\n'
            "Content-Type: audio/flac\r\n\r\n" % filename
        ).encode("utf-8")
    )
    chunks.append(file_bytes)
    chunks.append(b"\r\n--" + b + b"--\r\n")
    return b"".join(chunks)


def http_request(port, method, path, body=None, headers=None, timeout=10):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=timeout)
    hdrs = dict(headers or {})
    if isinstance(body, (dict, list)):
        body = json.dumps(body).encode("utf-8")
        hdrs.setdefault("Content-Type", "application/json")
    elif isinstance(body, str):
        body = body.encode("utf-8")
    conn.request(method, path, body=body, headers=hdrs)
    resp = conn.getresponse()
    data = resp.read()
    status = resp.status
    resp_headers = {k.lower(): v for k, v in resp.getheaders()}
    conn.close()
    parsed = None
    try:
        parsed = json.loads(data.decode("utf-8"))
    except Exception:
        parsed = None
    return status, parsed, data, resp_headers


class ServerProc:
    def __init__(self, state_dir=None, extra_args=None, env=None, port=None):
        self.state_dir = state_dir or tempfile.mkdtemp(prefix="plume-fake-state-")
        self.out_dir = tempfile.mkdtemp(prefix="plume-fake-stdout-")
        self.stdout_path = os.path.join(self.out_dir, "stdout.log")
        self.port = port or free_port()
        self.extra_args = list(extra_args or [])
        self.env_overrides = dict(env or {})
        self.proc = None
        self.stdout_fh = None
        self.output = None

    def start(self):
        env = os.environ.copy()
        env["FAKE_AUDIO_KEY"] = self.env_overrides.get("FAKE_AUDIO_KEY", AUDIO_KEY)
        env["FAKE_TEXT_KEY"] = self.env_overrides.get("FAKE_TEXT_KEY", TEXT_KEY)
        for key, value in self.env_overrides.items():
            env[key] = value
        cmd = [
            sys.executable,
            SCRIPT,
            "--port",
            str(self.port),
            "--host",
            "127.0.0.1",
            "--state-dir",
            self.state_dir,
        ] + self.extra_args
        self.stdout_fh = open(self.stdout_path, "wb")
        self.proc = subprocess.Popen(
            cmd,
            stdout=self.stdout_fh,
            stderr=subprocess.STDOUT,
            env=env,
        )
        deadline = time.time() + 6.0
        while time.time() < deadline:
            if self.proc.poll() is not None:
                self._close_stdout()
                raise RuntimeError(
                    "fake server exited early: %s"
                    % open(self.stdout_path, "r", encoding="utf-8", errors="replace").read()
                )
            try:
                status, _, _, _ = http_request(
                    self.port, "GET", "/_fake/state", timeout=0.5
                )
                if status == 200:
                    return self
            except Exception:
                pass
            time.sleep(0.02)
        raise RuntimeError("fake server did not start in time")

    def _close_stdout(self):
        if self.stdout_fh is not None:
            try:
                self.stdout_fh.close()
            except Exception:
                pass
            self.stdout_fh = None

    def stop(self):
        if self.proc is not None and self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=5)
        self._close_stdout()
        if self.output is None:
            try:
                with open(self.stdout_path, "r", encoding="utf-8", errors="replace") as f:
                    self.output = f.read()
            except Exception:
                self.output = ""
        return self.output

    def cleanup(self, keep_state=False):
        self.stop()
        if not keep_state:
            shutil.rmtree(self.state_dir, ignore_errors=True)
        shutil.rmtree(self.out_dir, ignore_errors=True)


class BaseFakeTest(unittest.TestCase):
    def setUp(self):
        self.server = ServerProc().start()
        self.port = self.server.port

    def tearDown(self):
        try:
            self.server.cleanup()
        except Exception:
            pass

    # -- helpers --------------------------------------------------------------

    def request(self, method, path, body=None, headers=None, timeout=10):
        return http_request(self.port, method, path, body=body, headers=headers, timeout=timeout)

    def state(self):
        status, obj, _, _ = self.request("GET", "/_fake/state")
        self.assertEqual(status, 200)
        return obj

    def control(self, payload):
        status, obj, _, _ = self.request("POST", "/_fake/control", body=payload)
        self.assertEqual(status, 200, obj)
        return obj

    def auth(self, key):
        return {"Authorization": "Bearer " + key}

    def upload_audio(
        self,
        file_bytes,
        key=AUDIO_KEY,
        model="dictee",
        response_format="json",
        background=False,
        language=None,
        prompt=None,
        extra_fields=None,
        timeout=15,
    ):
        fields = [("model", model), ("response_format", response_format)]
        if background:
            fields.append(("background", "true"))
        if language is not None:
            fields.append(("language", language))
        if prompt is not None:
            fields.append(("prompt", prompt))
        if extra_fields:
            fields.extend(extra_fields)
        boundary = "----plume-fake-test"
        body = multipart_body(fields, file_bytes, boundary=boundary)
        headers = self.auth(key)
        headers["Content-Type"] = "multipart/form-data; boundary=" + boundary
        return self.request(
            "POST",
            "/v1/audio/transcriptions",
            body=body,
            headers=headers,
            timeout=timeout,
        )

    def chat(self, model, messages, key=TEXT_KEY):
        return self.request(
            "POST",
            "/v1/chat/completions",
            body={"model": model, "messages": messages},
            headers=self.auth(key),
        )

    def wait_task(self, task_id, fmt=None, max_polls=10):
        last = None
        for _ in range(max_polls):
            path = "/v1/audio/transcriptions/" + task_id
            if fmt:
                path += "?response_format=" + fmt
            status, obj, _, _ = self.request("GET", path, headers=self.auth(AUDIO_KEY))
            self.assertEqual(status, 200, obj)
            last = obj
            if obj["status"] in ("completed", "failed", "cancelled"):
                return obj
        return last


class FakeServerTests(BaseFakeTest):
    def test_01_auth_wrong_key_401(self):
        flac = make_flac(marker=b"auth")
        status, obj, _, _ = self.upload_audio(flac, key="dk" + "_mauvaise_cle")
        self.assertEqual(status, 401)
        self.assertEqual(obj["error"]["code"], "invalid_api_key")

        status, obj, _, _ = self.request(
            "GET", "/v1/models", headers=self.auth(AUDIO_KEY)
        )
        self.assertEqual(status, 401)

        status, obj, _, _ = self.chat(
            "plume-clean", [{"role": "user", "content": "Bonjour"}], key="dk" + "_mauvaise_cle"
        )
        self.assertEqual(status, 401)

        # Bonne clé audio sur l'API texte refusée, et inversement.
        status, _, _, _ = self.request(
            "GET", "/v1/models", headers=self.auth(TEXT_KEY)
        )
        self.assertEqual(status, 200)
        status, _, _, _ = self.upload_audio(flac, key=TEXT_KEY)
        self.assertEqual(status, 401)

    def test_02_sync_dictation_formats(self):
        flac = make_flac(marker=b"sync")
        sha = hashlib.sha256(flac).hexdigest()

        status, obj, raw, _ = self.upload_audio(flac, response_format="json")
        self.assertEqual(status, 200)
        self.assertIn("text", obj)
        self.assertIn("Bonjour", obj["text"])
        self.assertNotIn("segments", obj)
        text_json = obj["text"]

        st = self.state()
        self.assertEqual(st["compute_count"], 1)
        entry = st["audio_requests"][-1]
        self.assertEqual(entry["model"], "dictee")
        self.assertEqual(entry["response_format"], "json")
        self.assertFalse(entry["background"])
        self.assertEqual(entry["sha256"], sha)
        self.assertIsNone(entry["nonce"])
        self.assertEqual(entry["status"], 200)
        self.assertGreaterEqual(st["requests"], 1)

        # Même fichier en format text : dédupliqué, pas de nouveau calcul.
        status, _, raw, headers = self.upload_audio(flac, response_format="text")
        self.assertEqual(status, 200)
        self.assertTrue(headers["content-type"].startswith("text/plain"))
        self.assertEqual(raw.decode("utf-8"), text_json)
        self.assertEqual(self.state()["compute_count"], 1)

        # verbose_json avec un autre fichier.
        flac2 = make_flac(marker=b"verbose")
        status, obj, _, _ = self.upload_audio(flac2, response_format="verbose_json")
        self.assertEqual(status, 200)
        self.assertEqual(obj["task"], "transcribe")
        self.assertIn("segments", obj)
        self.assertIsInstance(obj["segments"], list)
        self.assertEqual(self.state()["compute_count"], 2)

        # Fichier vide ou sans magie fLaC : 400.
        status, obj, _, _ = self.upload_audio(b"")
        self.assertEqual(status, 400)
        self.assertEqual(obj["error"]["code"], "invalid_file")
        status, obj, _, _ = self.upload_audio(b"pas un flac du tout")
        self.assertEqual(status, 400)
        self.assertEqual(obj["error"]["code"], "invalid_file")
        self.assertEqual(self.state()["compute_count"], 2)

    def test_03_background_polling_output(self):
        # 160000 échantillons à 16 kHz = 10 secondes.
        flac = make_flac(marker=b"bg", total_samples=160000)
        status, task, _, _ = self.upload_audio(
            flac,
            model="dictee-diarize",
            response_format="diarized_json",
            background=True,
        )
        self.assertEqual(status, 200)
        self.assertTrue(task["id"].startswith("trn_"))
        self.assertEqual(task["object"], "transcription")
        self.assertEqual(task["status"], "queued")
        self.assertEqual(task["progress"], 0)
        self.assertIn("created_at", task)
        self.assertIn("expires_at", task)
        self.assertGreater(task["expires_at"], task["created_at"])
        self.assertAlmostEqual(task["duration"], 10.0, places=2)
        self.assertNotIn("output", task)
        task_id = task["id"]

        status, obj, _, _ = self.request(
            "GET", "/v1/audio/transcriptions/" + task_id, headers=self.auth(AUDIO_KEY)
        )
        self.assertEqual(status, 200)
        self.assertEqual(obj["status"], "in_progress")
        self.assertEqual(obj["progress"], 0.5)
        self.assertNotIn("output", obj)

        status, obj, _, _ = self.request(
            "GET", "/v1/audio/transcriptions/" + task_id, headers=self.auth(AUDIO_KEY)
        )
        self.assertEqual(status, 200)
        self.assertEqual(obj["status"], "completed")
        self.assertEqual(obj["progress"], 1)
        self.assertIn("completed_at", obj)
        output = obj["output"]
        self.assertIn("text", output)
        self.assertIn("segments", output)
        self.assertGreaterEqual(len(output["segments"]), 2)
        speakers = {seg.get("speaker") for seg in output["segments"]}
        self.assertEqual(speakers, {"A", "B"})
        for seg in output["segments"]:
            self.assertIsInstance(seg["start"], (int, float))
            self.assertIsInstance(seg["end"], (int, float))
            self.assertLess(seg["start"], seg["end"])
            self.assertTrue(seg["text"])
        self.assertEqual(self.state()["compute_count"], 1)

        # Le GET peut demander verbose_json et obtient encore les locuteurs.
        status, obj, _, _ = self.request(
            "GET",
            "/v1/audio/transcriptions/" + task_id + "?response_format=verbose_json",
            headers=self.auth(AUDIO_KEY),
        )
        self.assertEqual(status, 200)
        self.assertEqual(obj["status"], "completed")
        self.assertIn("segments", obj["output"])
        self.assertTrue(any(seg.get("speaker") for seg in obj["output"]["segments"]))

        status, obj, _, _ = self.request(
            "GET", "/v1/audio/transcriptions/trn_inexistant", headers=self.auth(AUDIO_KEY)
        )
        self.assertEqual(status, 404)

    def test_04_dedup_and_nonce(self):
        flac = make_flac(marker=b"dedup")
        status, obj1, _, _ = self.upload_audio(flac)
        self.assertEqual(status, 200)
        self.assertEqual(self.state()["compute_count"], 1)
        status, obj2, _, _ = self.upload_audio(flac)
        self.assertEqual(status, 200)
        self.assertEqual(obj1, obj2)
        self.assertEqual(self.state()["compute_count"], 1)

        bg_flac = make_flac(marker=b"meeting-dedup")
        status, task, _, _ = self.upload_audio(
            bg_flac,
            model="dictee-diarize",
            response_format="diarized_json",
            background=True,
        )
        self.assertEqual(status, 200)
        task_id = task["id"]
        self.assertEqual(self.state()["compute_count"], 1)

        # Deuxième envoi identique pendant la tâche : même tâche, pas de calcul.
        status, task_again, _, _ = self.upload_audio(
            bg_flac,
            model="dictee-diarize",
            response_format="diarized_json",
            background=True,
        )
        self.assertEqual(status, 200)
        self.assertEqual(task_again["id"], task_id)
        self.assertEqual(self.state()["compute_count"], 1)

        done = self.wait_task(task_id, fmt="diarized_json")
        self.assertEqual(done["status"], "completed")
        self.assertEqual(self.state()["compute_count"], 2)

        # Résultat réussi réutilisé sans nouveau calcul.
        status, task_cached, _, _ = self.upload_audio(
            bg_flac,
            model="dictee-diarize",
            response_format="diarized_json",
            background=True,
        )
        self.assertEqual(status, 200)
        self.assertEqual(task_cached["id"], task_id)
        self.assertEqual(task_cached["status"], "completed")
        self.assertEqual(self.state()["compute_count"], 2)

        # Nonce différent : autre sha256, autre résultat, nouveau calcul.
        noaudio1 = make_flac(nonce="m1-a1-100", marker=b"same-audio")
        noaudio2 = make_flac(nonce="m1-a2-200", marker=b"same-audio")
        self.assertNotEqual(
            hashlib.sha256(noaudio1).hexdigest(), hashlib.sha256(noaudio2).hexdigest()
        )
        status, obj1, _, _ = self.upload_audio(
            noaudio1, model="dictee-diarize", response_format="diarized_json"
        )
        self.assertEqual(status, 200)
        self.assertEqual(self.state()["compute_count"], 3)
        self.assertIn("m1-a1-100", obj1["segments"][-1]["text"])
        entry1 = self.state()["audio_requests"][-1]
        self.assertEqual(entry1["nonce"], "m1-a1-100")
        self.assertEqual(entry1["sha256"], hashlib.sha256(noaudio1).hexdigest())

        status, obj2, _, _ = self.upload_audio(
            noaudio2, model="dictee-diarize", response_format="diarized_json"
        )
        self.assertEqual(status, 200)
        self.assertEqual(self.state()["compute_count"], 4)
        self.assertIn("m1-a2-200", obj2["segments"][-1]["text"])
        self.assertNotEqual(obj1["text"], obj2["text"])
        entry2 = self.state()["audio_requests"][-1]
        self.assertEqual(entry2["nonce"], "m1-a2-200")
        self.assertEqual(entry2["sha256"], hashlib.sha256(noaudio2).hexdigest())

    def test_05_expiration_ttl_and_expire_now(self):
        self.control({"ttl_seconds": 0.35, "polls": 0})
        flac = make_flac(marker=b"expire")
        status, task, _, _ = self.upload_audio(flac, background=True)
        self.assertEqual(status, 200)
        self.assertEqual(task["status"], "completed")
        task_id = task["id"]
        self.assertEqual(self.state()["compute_count"], 1)

        status, obj, _, _ = self.request(
            "GET", "/v1/audio/transcriptions/" + task_id, headers=self.auth(AUDIO_KEY)
        )
        self.assertEqual(status, 200)

        time.sleep(0.5)
        status, obj, _, _ = self.request(
            "GET", "/v1/audio/transcriptions/" + task_id, headers=self.auth(AUDIO_KEY)
        )
        self.assertEqual(status, 404)
        self.assertEqual(obj["error"]["code"], "task_not_found")
        self.assertNotIn(task_id, self.state()["tasks"])

        # Le résultat expiré n'est plus dédupliqué : nouvel envoi = nouveau calcul.
        status, obj, _, _ = self.upload_audio(flac)
        self.assertEqual(status, 200)
        self.assertEqual(self.state()["compute_count"], 2)

        # expire_tasks_now purge immédiatement les tâches en cours.
        self.control({"ttl_seconds": 60, "polls": 2})
        flac2 = make_flac(marker=b"expire-now")
        status, task2, _, _ = self.upload_audio(flac2, background=True)
        self.assertEqual(status, 200)
        self.assertEqual(task2["status"], "queued")
        task2_id = task2["id"]
        done = self.wait_task(task2_id)
        self.assertEqual(done["status"], "completed")
        self.assertEqual(self.state()["compute_count"], 3)

        res = self.control({"expire_tasks_now": True})
        self.assertGreaterEqual(res["expired"], 1)
        status, obj, _, _ = self.request(
            "GET", "/v1/audio/transcriptions/" + task2_id, headers=self.auth(AUDIO_KEY)
        )
        self.assertEqual(status, 404)
        status, obj, _, _ = self.upload_audio(flac2)
        self.assertEqual(status, 200)
        self.assertEqual(self.state()["compute_count"], 4)

    def test_06_incompatible_format(self):
        flac = make_flac(marker=b"incompat")
        status, task, _, _ = self.upload_audio(
            flac, model="dictee", response_format="json", background=True
        )
        self.assertEqual(status, 200)
        task_id = task["id"]

        status, obj, _, _ = self.request(
            "GET",
            "/v1/audio/transcriptions/" + task_id + "?response_format=diarized_json",
            headers=self.auth(AUDIO_KEY),
        )
        self.assertEqual(status, 400)
        self.assertEqual(obj["error"]["code"], "incompatible_response_format")

        status, obj, _, _ = self.request(
            "GET",
            "/v1/audio/transcriptions/" + task_id + "?response_format=vtt",
            headers=self.auth(AUDIO_KEY),
        )
        self.assertEqual(status, 400)
        self.assertEqual(obj["error"]["code"], "incompatible_response_format")

        # La tâche reste exploitable dans son format d'origine.
        done = self.wait_task(task_id)
        self.assertEqual(done["status"], "completed")

        status, obj, _, _ = self.upload_audio(flac, response_format="vtt")
        self.assertEqual(status, 400)
        self.assertEqual(obj["error"]["code"], "incompatible_response_format")

        self.control({"audio_mode": "incompatible"})
        status, obj, _, _ = self.upload_audio(make_flac(marker=b"incompat2"))
        self.assertEqual(status, 400)
        self.assertEqual(obj["error"]["code"], "incompatible_response_format")

    def test_07_cancel(self):
        flac = make_flac(marker=b"cancel")
        status, task, _, _ = self.upload_audio(flac, background=True)
        self.assertEqual(status, 200)
        task_id = task["id"]

        status, obj, _, _ = self.request(
            "POST",
            "/v1/audio/transcriptions/" + task_id + "/cancel",
            headers=self.auth(AUDIO_KEY),
        )
        self.assertEqual(status, 200)
        self.assertEqual(obj["status"], "cancelled")
        self.assertIn("completed_at", obj)
        self.assertNotIn("output", obj)

        status, obj, _, _ = self.request(
            "GET", "/v1/audio/transcriptions/" + task_id, headers=self.auth(AUDIO_KEY)
        )
        self.assertEqual(status, 200)
        self.assertEqual(obj["status"], "cancelled")
        self.assertEqual(self.state()["compute_count"], 0)

        # Une tâche annulée n'est pas dédupliquée : nouvel envoi recalcule.
        status, obj, _, _ = self.upload_audio(flac)
        self.assertEqual(status, 200)
        self.assertEqual(self.state()["compute_count"], 1)

        status, obj, _, _ = self.request(
            "POST",
            "/v1/audio/transcriptions/trn_inexistant/cancel",
            headers=self.auth(AUDIO_KEY),
        )
        self.assertEqual(status, 404)

        status, obj, _, _ = self.request(
            "POST", "/v1/audio/transcriptions/" + task_id + "/cancel"
        )
        self.assertEqual(status, 401)

    def test_08_no_speakers(self):
        self.control({"audio_mode": "no_speakers"})
        flac = make_flac(marker=b"nospeakers")
        status, obj, _, _ = self.upload_audio(
            flac, model="dictee-diarize", response_format="diarized_json"
        )
        self.assertEqual(status, 200)
        self.assertIn("text", obj)
        self.assertIn("segments", obj)
        self.assertTrue(obj["segments"])
        for seg in obj["segments"]:
            self.assertNotIn("speaker", seg)

        status, obj, _, _ = self.upload_audio(
            make_flac(marker=b"nospeakers-bg"),
            model="dictee-diarize",
            response_format="diarized_json",
            background=True,
        )
        self.assertEqual(status, 200)
        done = self.wait_task(obj["id"], fmt="diarized_json")
        self.assertEqual(done["status"], "completed")
        self.assertIn("text", done["output"])
        for seg in done["output"].get("segments", []):
            self.assertNotIn("speaker", seg)

        self.control({"audio_mode": "normal"})
        status, obj, _, _ = self.upload_audio(
            make_flac(marker=b"speakers-back"), model="dictee-diarize", response_format="diarized_json"
        )
        self.assertEqual(status, 200)
        self.assertTrue(any(seg.get("speaker") for seg in obj["segments"]))

    def test_09_task_fail(self):
        self.control({"audio_mode": "task_fail", "polls": 1})
        flac = make_flac(marker=b"fail")
        status, task, _, _ = self.upload_audio(
            flac, model="dictee-diarize", response_format="diarized_json", background=True
        )
        self.assertEqual(status, 200)
        self.assertIn(task["status"], ("queued", "in_progress"))
        status, obj, _, _ = self.request(
            "GET", "/v1/audio/transcriptions/" + task["id"], headers=self.auth(AUDIO_KEY)
        )
        self.assertEqual(status, 200)
        self.assertEqual(obj["status"], "failed")
        self.assertIn("error", obj)
        self.assertTrue(obj["error"].get("code"))
        self.assertTrue(obj["error"].get("message"))
        self.assertNotIn("output", obj)
        self.assertEqual(self.state()["compute_count"], 0)

        self.control({"audio_mode": "normal"})
        status, obj, _, _ = self.upload_audio(
            flac, model="dictee-diarize", response_format="diarized_json"
        )
        self.assertEqual(status, 200)
        self.assertEqual(self.state()["compute_count"], 1)

    def test_10_controlled_error_modes(self):
        flac = make_flac(marker=b"errors")

        self.control({"audio_mode": "error500"})
        status, obj, _, _ = self.upload_audio(flac)
        self.assertEqual(status, 500)
        self.assertIn("error", obj)
        self.assertEqual(self.state()["audio_requests"][-1]["status"], 500)

        self.control({"audio_mode": "reject401"})
        status, obj, _, _ = self.upload_audio(flac)
        self.assertEqual(status, 401)

        self.control({"audio_mode": "unknown_model"})
        status, obj, _, _ = self.upload_audio(flac)
        self.assertEqual(status, 404)
        self.assertEqual(obj["error"]["code"], "model_not_found")

        self.control({"audio_mode": "slow", "delay_ms": 120})
        start = time.time()
        status, obj, _, _ = self.upload_audio(flac)
        elapsed = time.time() - start
        self.assertEqual(status, 200)
        self.assertGreaterEqual(elapsed, 0.1)

        self.control({"audio_mode": "normal", "delay_ms": 0})
        status, obj, _, _ = self.upload_audio(flac)
        self.assertEqual(status, 200)

        messages = [{"role": "user", "content": "Bonjour"}]
        self.control({"text_mode": "error500"})
        status, obj, _, _ = self.chat("plume-clean", messages)
        self.assertEqual(status, 500)
        status, obj, _, _ = self.request("GET", "/v1/models", headers=self.auth(TEXT_KEY))
        self.assertEqual(status, 500)

        self.control({"text_mode": "reject401"})
        status, obj, _, _ = self.chat("plume-clean", messages)
        self.assertEqual(status, 401)
        status, obj, _, _ = self.request("GET", "/v1/models", headers=self.auth(TEXT_KEY))
        self.assertEqual(status, 401)

        self.control({"text_mode": "unknown_model"})
        status, obj, _, _ = self.chat("plume-clean", messages)
        self.assertEqual(status, 404)
        self.assertEqual(obj["error"]["code"], "model_not_found")

        self.control({"text_mode": "slow", "delay_ms": 120})
        start = time.time()
        status, obj, _, _ = self.chat("plume-clean", messages)
        elapsed = time.time() - start
        self.assertEqual(status, 200)
        self.assertGreaterEqual(elapsed, 0.1)

        self.control({"reset": True})
        st = self.state()
        self.assertEqual(st["compute_count"], 0)
        self.assertEqual(st["requests"], 0)
        self.assertEqual(st["audio_mode"], "normal")
        self.assertEqual(st["text_mode"], "normal")
        self.assertEqual(st["tasks"], {})
        self.assertEqual(st["audio_requests"], [])
        self.assertEqual(st["text_requests"], [])

    def test_11_texte_models_chat_labels(self):
        status, obj, _, _ = self.request("GET", "/v1/models", headers=self.auth(TEXT_KEY))
        self.assertEqual(status, 200)
        self.assertEqual(obj["object"], "list")
        self.assertEqual(
            [m["id"] for m in obj["data"]],
            ["plume-clean", "plume-summary", "modele-b"],
        )

        messages = [
            {"role": "system", "content": "Consigne de résumé."},
            {
                "role": "user",
                "content": "[[1A]] Bonjour\n[[1B]] Salut\n[[1A]] Encore moi",
            },
        ]
        status, obj, _, _ = self.chat("plume-clean", messages)
        self.assertEqual(status, 200)
        content = obj["choices"][0]["message"]["content"]
        self.assertEqual(obj["choices"][0]["message"]["role"], "assistant")
        self.assertIn("plume-clean", content)
        self.assertIn("[[1A]]", content)
        self.assertIn("[[1B]]", content)
        self.assertEqual(content.count("[[1A]]"), 1)
        self.assertEqual(content.count("[[1B]]"), 1)

        st = self.state()
        entry = st["text_requests"][-1]
        self.assertEqual(entry["model"], "plume-clean")
        self.assertEqual(entry["messages"], messages)
        self.assertEqual(entry["status"], 200)
        self.assertTrue(
            any(
                r["kind"] == "text" and r["status"] == 200 and "plume-clean" in json.dumps(r["body"])
                for r in st["responses"]
            )
        )

        status, obj, _, _ = self.chat("modele-b", messages)
        self.assertEqual(status, 200)
        content_b = obj["choices"][0]["message"]["content"]
        self.assertIn("modele-b", content_b)
        self.assertIn("[[1A]]", content_b)
        self.assertNotIn("plume-clean", content_b)
        self.assertEqual(self.state()["text_requests"][-1]["model"], "modele-b")

        status, obj, _, _ = self.chat("modele-inconnu", messages)
        self.assertEqual(status, 404)
        self.assertEqual(obj["error"]["code"], "model_not_found")
        self.assertEqual(self.state()["text_requests"][-1]["status"], 404)

        self.control({"models": ["plume-clean", "autre-modele"]})
        status, obj, _, _ = self.request("GET", "/v1/models", headers=self.auth(TEXT_KEY))
        self.assertEqual([m["id"] for m in obj["data"]], ["plume-clean", "autre-modele"])
        status, obj, _, _ = self.chat("autre-modele", messages)
        self.assertEqual(status, 200)
        self.assertIn("autre-modele", obj["choices"][0]["message"]["content"])
        status, obj, _, _ = self.chat("modele-b", messages)
        self.assertEqual(status, 404)

    def test_12_persistence_after_restart(self):
        state_dir = self.server.state_dir
        flac = make_flac(marker=b"persist")
        status, obj, _, _ = self.upload_audio(flac)
        self.assertEqual(status, 200)
        status, task, _, _ = self.upload_audio(
            make_flac(marker=b"persist-bg"),
            model="dictee-diarize",
            response_format="diarized_json",
            background=True,
        )
        self.assertEqual(status, 200)
        task_id = task["id"]
        done = self.wait_task(task_id, fmt="diarized_json")
        self.assertEqual(done["status"], "completed")

        messages = [{"role": "system", "content": "Système"}, {"role": "user", "content": "[[1A]] Test"}]
        status, chat_obj, _, _ = self.chat("plume-clean", messages)
        self.assertEqual(status, 200)

        before = self.state()
        self.assertEqual(before["compute_count"], 2)
        self.assertIn(task_id, before["tasks"])
        self.assertEqual(len(before["audio_requests"]), 2)
        self.assertEqual(len(before["text_requests"]), 1)
        requests_before = before["requests"]

        old_out_dir = self.server.out_dir
        self.server.stop()
        shutil.rmtree(old_out_dir, ignore_errors=True)

        self.server = ServerProc(state_dir=state_dir).start()
        self.port = self.server.port

        after = self.state()
        self.assertEqual(after["compute_count"], 2)
        self.assertEqual(after["requests"], requests_before)
        self.assertIn(task_id, after["tasks"])
        self.assertEqual(after["tasks"][task_id]["status"], "completed")
        speakers = {s.get("speaker") for s in after["tasks"][task_id]["output"]["segments"]}
        self.assertEqual(speakers, {"A", "B"})
        self.assertEqual(len(after["audio_requests"]), 2)
        self.assertEqual(len(after["text_requests"]), 1)
        self.assertEqual(after["text_requests"][0]["messages"], messages)
        self.assertEqual(after["config"]["models"], ["plume-clean", "plume-summary", "modele-b"])

        # La tâche et le résultat survivent et restent accessibles.
        status, obj, _, _ = self.request(
            "GET", "/v1/audio/transcriptions/" + task_id + "?response_format=diarized_json",
            headers=self.auth(AUDIO_KEY),
        )
        self.assertEqual(status, 200)
        self.assertEqual(obj["status"], "completed")
        self.assertEqual(obj["output"]["segments"][0]["speaker"], "A")

        # Déduplication persistée : pas de nouveau calcul après redémarrage.
        status, obj, _, _ = self.upload_audio(flac)
        self.assertEqual(status, 200)
        self.assertEqual(self.state()["compute_count"], 2)

        # Un nouveau fichier déclenche bien un nouveau calcul.
        status, obj, _, _ = self.upload_audio(make_flac(marker=b"persist-new"))
        self.assertEqual(status, 200)
        self.assertEqual(self.state()["compute_count"], 3)

    def test_13_no_keys_in_logs_stdout_state(self):
        wrong_audio = "dk" + "_cle_fausse_audio_secrete"
        wrong_text = "sk" + "-cle_fausse_texte_secrete"
        flac = make_flac(marker=b"secrets")
        status, _, _, _ = self.upload_audio(flac)
        self.assertEqual(status, 200)
        status, _, _, _ = self.upload_audio(flac, key=wrong_audio)
        self.assertEqual(status, 401)
        messages = [{"role": "system", "content": "consigne"}, {"role": "user", "content": "texte"}]
        status, _, _, _ = self.chat("plume-clean", messages)
        self.assertEqual(status, 200)
        status, _, _, _ = self.chat("plume-clean", messages, key=wrong_text)
        self.assertEqual(status, 401)
        self.control({"audio_mode": "reject401"})
        status, _, _, _ = self.upload_audio(make_flac(marker=b"secrets2"))
        self.assertEqual(status, 401)
        self.control({"audio_mode": "normal"})

        status, st_obj, _, _ = self.request("GET", "/_fake/state")
        self.assertEqual(status, 200)
        state_text = json.dumps(st_obj, ensure_ascii=False)
        self.assertNotIn(AUDIO_KEY, state_text)
        self.assertNotIn(TEXT_KEY, state_text)
        self.assertNotIn(wrong_audio, state_text)
        self.assertNotIn(wrong_text, state_text)

        stdout = self.server.stop()
        log_path = os.path.join(self.server.state_dir, "server.log")
        self.assertTrue(os.path.exists(log_path))
        with open(log_path, "r", encoding="utf-8", errors="replace") as f:
            log_text = f.read()

        for haystack, label in ((log_text, "server.log"), (stdout, "stdout")):
            self.assertNotIn(AUDIO_KEY, haystack, label)
            self.assertNotIn(TEXT_KEY, haystack, label)
            self.assertNotIn(wrong_audio, haystack, label)
            self.assertNotIn(wrong_text, haystack, label)
            self.assertNotIn("Bearer", haystack, label)
            self.assertNotIn("Authorization", haystack, label)
        self.assertIn("/v1/audio/transcriptions", log_text)
        self.assertIn("/v1/chat/completions", log_text)


class EnvKeyTest(unittest.TestCase):
    def test_env_keys_override_defaults(self):
        server = ServerProc(
            env={"FAKE_AUDIO_KEY": "dk" + "_env_audio", "FAKE_TEXT_KEY": "dk" + "_env_text"}
        ).start()
        try:
            port = server.port
            flac = make_flac(marker=b"env")
            boundary = "----plume-env"
            body = multipart_body(
                [("model", "dictee"), ("response_format", "json")],
                flac,
                boundary=boundary,
            )
            headers = {
                "Authorization": "Bearer " + "dk" + "_env_audio",
                "Content-Type": "multipart/form-data; boundary=" + boundary,
            }
            status, obj, _, _ = http_request(port, "POST", "/v1/audio/transcriptions", body=body, headers=headers)
            self.assertEqual(status, 200, obj)
            status, _, _, _ = http_request(port, "GET", "/v1/models", headers={"Authorization": "Bearer " + "dk" + "_env_text"})
            self.assertEqual(status, 200)
            headers["Authorization"] = "Bearer " + AUDIO_KEY
            status, _, _, _ = http_request(port, "POST", "/v1/audio/transcriptions", body=body, headers=headers)
            self.assertEqual(status, 401)
            status, _, _, _ = http_request(port, "GET", "/v1/models", headers={"Authorization": "Bearer " + TEXT_KEY})
            self.assertEqual(status, 401)
        finally:
            server.cleanup()


if __name__ == "__main__":
    unittest.main(verbosity=2)
