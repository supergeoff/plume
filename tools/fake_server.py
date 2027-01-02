#!/usr/bin/env python3
"""Faux serveur local pour Plume (serveur audio dictee + serveur texte compatible OpenAI).

Python 3 stdlib uniquement. Aucune vraie clé : deux clés factices configurables par
FAKE_AUDIO_KEY et FAKE_TEXT_KEY. L'en-tête Authorization et les clés ne sont jamais
journalisés.
"""

import argparse
import hashlib
import hmac
import json
import os
import re
import ssl
import sys
import tempfile
import socketserver
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

DEFAULT_AUDIO_KEY = "plume-fake-audio-key"
DEFAULT_TEXT_KEY = "plume-fake-text-key"
DEFAULT_MODELS = ["plume-clean", "plume-summary", "modele-b"]
DIARIZE_MODELS = {"dictee-diarize", "gpt-4o-transcribe-diarize"}
ALL_FORMATS = {"json", "text", "diarized_json", "verbose_json"}
ALLOWED_MODES = {
    "normal",
    "error500",
    "reject401",
    "no_speakers",
    "unknown_model",
    "incompatible",
    "task_fail",
    "slow",
}
LABEL_RE = re.compile(r"\[\[\d+[A-Za-z]\]\]")


# ---------------------------------------------------------------------------
# Utilitaires

def _json_bytes(obj):
    return json.dumps(obj, ensure_ascii=False).encode("utf-8")


def _now_ts():
    return int(time.time())


def _trimmed(lst, max_len=500):
    if len(lst) > max_len:
        del lst[: len(lst) - max_len]


def _error_body(code, message, err_type="invalid_request_error"):
    return {"error": {"message": message, "type": err_type, "code": code}}


def parse_vorbis_nonce(data):
    """Extrait PLUME_NONCE=... d'un bloc VORBIS_COMMENT FLAC."""
    try:
        if len(data) < 8:
            return None
        vendor_len = int.from_bytes(data[0:4], "little")
        pos = 4 + vendor_len
        if pos + 4 > len(data):
            return None
        count = int.from_bytes(data[pos : pos + 4], "little")
        pos += 4
        for _ in range(min(count, 100000)):
            if pos + 4 > len(data):
                break
            length = int.from_bytes(data[pos : pos + 4], "little")
            pos += 4
            if pos + length > len(data):
                break
            raw = data[pos : pos + length]
            pos += length
            try:
                text = raw.decode("utf-8")
            except UnicodeDecodeError:
                text = raw.decode("utf-8", "replace")
            if text.startswith("PLUME_NONCE="):
                return text[len("PLUME_NONCE=") :]
    except Exception:
        return None
    return None


def inspect_flac(f):
    """Vérifie la magie fLaC, lit le nonce et la durée STREAMINFO éventuelle.

    Accepte un chemin ou un objet fichier positionné au début.
    Rend (ok, nonce, duration_ou_None).
    """
    if isinstance(f, (str, bytes, os.PathLike)):
        with open(f, "rb") as handle:
            return inspect_flac(handle)
    try:
        f.seek(0)
    except Exception:
        pass
    if f.read(4) != b"fLaC":
        return False, None, None
    nonce = None
    duration = None
    while True:
        header = f.read(4)
        if len(header) < 4:
            break
        last = bool(header[0] & 0x80)
        btype = header[0] & 0x7F
        length = int.from_bytes(header[1:4], "big")
        if btype == 0 and length >= 34:
            data = f.read(34)
            if len(data) >= 18:
                val = int.from_bytes(data[10:18], "big")
                rate = val >> 44
                total = val & ((1 << 36) - 1)
                if rate > 0 and total > 0:
                    duration = round(total / float(rate), 3)
            if length > 34:
                f.seek(length - 34, os.SEEK_CUR)
        elif btype == 4:
            read_len = min(length, 8 * 1024 * 1024)
            data = f.read(read_len)
            if length > read_len:
                f.seek(length - read_len, os.SEEK_CUR)
            found = parse_vorbis_nonce(data)
            if found is not None:
                nonce = found
        else:
            f.seek(length, os.SEEK_CUR)
        if last:
            break
    return True, nonce, duration


# ---------------------------------------------------------------------------
# Multipart/form-data en flux

class MultipartError(Exception):
    pass


class _MultipartReader:
    def __init__(self, rfile, content_length):
        self.rfile = rfile
        self.remaining = max(0, content_length)
        self.buf = b""

    def read_more(self):
        if self.remaining <= 0:
            return False
        try:
            chunk = self.rfile.read(min(65536, self.remaining))
        except Exception:
            return False
        if not chunk:
            self.remaining = 0
            return False
        self.remaining -= len(chunk)
        self.buf += chunk
        return True

    def ensure(self, n):
        while len(self.buf) < n and self.read_more():
            pass
        return len(self.buf) >= n

    def drain(self):
        self.buf = b""
        while self.remaining > 0:
            try:
                chunk = self.rfile.read(min(65536, self.remaining))
            except Exception:
                break
            if not chunk:
                break
            self.remaining -= len(chunk)


def _extract_boundary(content_type):
    if not content_type:
        raise MultipartError("missing content-type")
    parts = content_type.split(";")
    if parts[0].strip().lower() != "multipart/form-data":
        raise MultipartError("not multipart/form-data")
    for part in parts[1:]:
        if "=" not in part:
            continue
        key, value = part.split("=", 1)
        if key.strip().lower() == "boundary":
            value = value.strip()
            if len(value) >= 2 and value[0] == '"' and value[-1] == '"':
                value = value[1:-1]
            if value:
                return value.encode("latin-1")
    raise MultipartError("missing boundary")


def _parse_header_params(value):
    params = {}
    for m in re.finditer(r';\s*([^=;\s]+)\s*=\s*("([^"]*)"|[^;]*)', value):
        key = m.group(1).strip().lower()
        if m.group(3) is not None:
            val = m.group(3)
        else:
            val = m.group(2).strip()
        params[key] = val
    return params


def _parse_part_headers(raw):
    headers = {}
    for line in raw.split(b"\r\n"):
        if not line:
            continue
        try:
            text = line.decode("utf-8", "replace")
        except Exception:
            continue
        if ":" in text:
            name, value = text.split(":", 1)
            headers[name.strip().lower()] = value.strip()
    return headers


def parse_multipart(rfile, content_length, content_type):
    """Lit un corps multipart en flux.

    Rend (fields, file_obj, file_size, sha256_hex). file_obj est un TemporaryFile
    positionné au début (ou None). fields est un dict str -> str.
    """
    boundary = _extract_boundary(content_type)
    marker = b"--" + boundary
    delim = b"\r\n" + marker
    reader = _MultipartReader(rfile, content_length)
    fields = {}
    file_obj = None
    file_size = 0
    file_hash = hashlib.sha256()
    saw_file = False

    # Preamble jusqu'au premier marqueur.
    while True:
        idx = reader.buf.find(marker)
        if idx >= 0:
            reader.buf = reader.buf[idx + len(marker) :]
            break
        if not reader.read_more():
            raise MultipartError("boundary not found")

    if not reader.ensure(2):
        raise MultipartError("truncated boundary")
    if reader.buf[:2] == b"--":
        reader.buf = reader.buf[2:]
        reader.drain()
        return fields, file_obj, file_size, None
    if reader.buf[:2] != b"\r\n":
        raise MultipartError("bad boundary")
    reader.buf = reader.buf[2:]

    finished = False
    try:
        while not finished:
            while b"\r\n\r\n" not in reader.buf:
                if not reader.read_more():
                    raise MultipartError("truncated part headers")
            hidx = reader.buf.find(b"\r\n\r\n")
            header_block = reader.buf[:hidx]
            reader.buf = reader.buf[hidx + 4 :]
            headers = _parse_part_headers(header_block)
            disposition = headers.get("content-disposition", "")
            params = _parse_header_params(disposition)
            name = params.get("name")
            filename = params.get("filename")
            is_file = name == "file" or (filename is not None and name in (None, "file"))

            part_chunks = [] if not is_file else None
            part_len = 0
            part_hash = hashlib.sha256()

            def feed(data):
                nonlocal file_obj, file_size, saw_file, part_len
                if not data:
                    return
                if is_file:
                    if not saw_file:
                        file_obj = tempfile.TemporaryFile()
                        saw_file = True
                    file_obj.write(data)
                    file_hash.update(data)
                    file_size += len(data)
                else:
                    part_chunks.append(data)
                    part_len += len(data)

            while True:
                p = reader.buf.find(delim)
                if p >= 0:
                    feed(reader.buf[:p])
                    reader.buf = reader.buf[p + len(delim) :]
                    break
                safe = len(reader.buf) - (len(delim) - 1)
                if safe > 0:
                    feed(reader.buf[:safe])
                    reader.buf = reader.buf[safe:]
                if not reader.read_more():
                    raise MultipartError("unexpected end of multipart body")

            if not is_file and name is not None:
                try:
                    fields[name] = b"".join(part_chunks).decode("utf-8")
                except UnicodeDecodeError:
                    fields[name] = b"".join(part_chunks).decode("utf-8", "replace")

            if not reader.ensure(2):
                raise MultipartError("truncated multipart trailer")
            if reader.buf[:2] == b"--":
                reader.buf = reader.buf[2:]
                finished = True
            elif reader.buf[:2] == b"\r\n":
                reader.buf = reader.buf[2:]
            else:
                raise MultipartError("bad multipart trailer")
    finally:
        pass

    reader.drain()
    if file_obj is not None:
        file_obj.seek(0)
        sha = file_hash.hexdigest()
    else:
        sha = None
    return fields, file_obj, file_size, sha


# ---------------------------------------------------------------------------
# Résultats factices et formats

class IncompatibleFormat(Exception):
    pass


def _compatible(kind, fmt):
    if fmt not in ALL_FORMATS:
        return False
    if fmt == "diarized_json":
        return kind == "diarize"
    return True


def compute_result(kind, nonce):
    if kind == "diarize":
        segments = [
            {
                "start": 0.0,
                "end": 2.4,
                "speaker": "A",
                "text": "Bonjour à tous, commençons la réunion.",
            },
            {
                "start": 2.4,
                "end": 5.2,
                "speaker": "B",
                "text": "Bonjour, je suis prêt pour le point hebdomadaire.",
            },
            {
                "start": 5.2,
                "end": 8.0,
                "speaker": "A",
                "text": "Parfait, voici les décisions de la semaine.",
            },
        ]
        if nonce:
            segments[-1]["text"] += " (réf. %s)" % nonce
        text = " ".join(seg["text"] for seg in segments)
        return {"text": text, "segments": segments}
    text = "Bonjour, ceci est une dictée factice de Plume."
    if nonce:
        text += " (réf. %s)" % nonce
    return {"text": text}


def default_duration(kind):
    return 8.0 if kind == "diarize" else 2.0


def format_output(kind, fmt, result, duration, language, no_speakers):
    if not _compatible(kind, fmt):
        raise IncompatibleFormat(fmt)
    text = result.get("text", "")
    if fmt == "json":
        return {"text": text}
    if fmt == "text":
        return text
    if fmt == "diarized_json":
        segs = []
        for seg in result.get("segments", []):
            item = {
                "start": seg.get("start", 0.0),
                "end": seg.get("end", 0.0),
                "text": seg.get("text", ""),
            }
            if not no_speakers and seg.get("speaker"):
                item["speaker"] = seg["speaker"]
            segs.append(item)
        return {"text": text, "segments": segs}
    # verbose_json
    if kind == "diarize":
        segs = []
        for i, seg in enumerate(result.get("segments", [])):
            item = {
                "id": i,
                "start": seg.get("start", 0.0),
                "end": seg.get("end", 0.0),
                "text": seg.get("text", ""),
            }
            if not no_speakers and seg.get("speaker"):
                item["speaker"] = seg["speaker"]
            segs.append(item)
        return {
            "task": "transcribe",
            "language": language or "fr",
            "duration": duration,
            "text": text,
            "segments": segs,
        }
    segs = [{"id": 0, "start": 0.0, "end": float(duration), "text": text}]
    return {
        "task": "transcribe",
        "language": language or "fr",
        "duration": duration,
        "text": text,
        "segments": segs,
    }


def key_id_for(sha256, model, language, prompt, kind):
    raw = json.dumps([sha256, model, language, prompt, kind], ensure_ascii=False)
    return hashlib.sha256(raw.encode("utf-8")).hexdigest()


# ---------------------------------------------------------------------------
# État persistant

class FakeApp:
    def __init__(self, state_dir, args):
        self.state_dir = state_dir
        os.makedirs(state_dir, exist_ok=True)
        self.state_path = os.path.join(state_dir, "state.json")
        self.log_path = os.path.join(state_dir, "server.log")
        self.lock = threading.RLock()
        self.log_lock = threading.Lock()
        self.log_fp = open(self.log_path, "a", encoding="utf-8", buffering=1)
        self.audio_key = os.environ.get("FAKE_AUDIO_KEY") or DEFAULT_AUDIO_KEY
        self.text_key = os.environ.get("FAKE_TEXT_KEY") or DEFAULT_TEXT_KEY
        self.baseline_config = {
            "audio_mode": "normal",
            "text_mode": "normal",
            "polls": int(args.polls),
            "delay_ms": args.delay_ms,
            "ttl_seconds": args.ttl_seconds,
            "models": list(DEFAULT_MODELS),
        }
        self.state = self._default_state()
        self._load()

    def _default_state(self):
        return {
            "version": 1,
            "task_seq": 0,
            "compute_count": 0,
            "requests": 0,
            "requests_audio": 0,
            "requests_text": 0,
            "config": dict(self.baseline_config),
            "tasks": {},
            "results": {},
            "audio_requests": [],
            "text_requests": [],
            "responses": [],
        }

    def _load(self):
        if not os.path.exists(self.state_path):
            return
        try:
            with open(self.state_path, "r", encoding="utf-8") as f:
                data = json.load(f)
        except Exception:
            return
        if not isinstance(data, dict):
            return
        base = self._default_state()
        for key, val in base.items():
            if key not in data:
                data[key] = val
        cfg = dict(self.baseline_config)
        try:
            loaded_cfg = data.get("config")
            if isinstance(loaded_cfg, dict):
                for key in ("audio_mode", "text_mode", "polls", "delay_ms", "ttl_seconds", "models"):
                    if key in loaded_cfg:
                        cfg[key] = loaded_cfg[key]
        except Exception:
            pass
        data["config"] = cfg
        for key in ("tasks", "results"):
            if not isinstance(data.get(key), dict):
                data[key] = {}
        for key in ("audio_requests", "text_requests", "responses"):
            if not isinstance(data.get(key), list):
                data[key] = []
        self.state = data

    def persist_locked(self):
        tmp = self.state_path + ".tmp"
        try:
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(self.state, f, ensure_ascii=False)
                f.flush()
                os.fsync(f.fileno())
            os.replace(tmp, self.state_path)
        except Exception:
            pass

    def log_line(self, line):
        ts = time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime())
        text = "%s %s\n" % (ts, line)
        with self.log_lock:
            try:
                self.log_fp.write(text)
                self.log_fp.flush()
            except Exception:
                pass
            try:
                sys.stdout.write(text)
                sys.stdout.flush()
            except Exception:
                pass

    # -- configuration / modes ------------------------------------------------

    def config_snapshot_locked(self):
        cfg = self.state["config"]
        return {
            "audio_mode": cfg.get("audio_mode", "normal"),
            "text_mode": cfg.get("text_mode", "normal"),
            "polls": cfg.get("polls", 2),
            "delay_ms": cfg.get("delay_ms", 0),
            "ttl_seconds": cfg.get("ttl_seconds", 86400),
            "models": list(cfg.get("models", DEFAULT_MODELS)),
        }

    def config_snapshot(self):
        with self.lock:
            return self.config_snapshot_locked()

    def expires_for_now(self, now):
        ttl = self.state["config"].get("ttl_seconds", 86400)
        try:
            ttl_f = float(ttl)
        except Exception:
            ttl_f = 86400.0
        if ttl_f.is_integer():
            return int(now) + int(ttl_f)
        return round(now + ttl_f, 3)

    # -- purge / compteurs ----------------------------------------------------

    def purge_expired_locked(self, now):
        tasks = self.state["tasks"]
        removed = 0
        for tid in list(tasks.keys()):
            task = tasks.get(tid)
            if not isinstance(task, dict):
                del tasks[tid]
                continue
            expires = task.get("expires_at")
            if expires is not None and now >= expires:
                del tasks[tid]
                removed += 1
        results = self.state["results"]
        for kid in list(results.keys()):
            entry = results.get(kid)
            if not isinstance(entry, dict):
                del results[kid]
                continue
            expires = entry.get("expires_at")
            if expires is not None and now >= expires:
                del results[kid]
        return removed

    def bump_requests_locked(self, audio=False, text=False):
        self.state["requests"] = int(self.state.get("requests", 0)) + 1
        if audio:
            self.state["requests_audio"] = int(self.state.get("requests_audio", 0)) + 1
        if text:
            self.state["requests_text"] = int(self.state.get("requests_text", 0)) + 1

    def log_audio_upload_locked(
        self, model, response_format, background, sha256, nonce, status, task_id=None
    ):
        entry = {
            "time": _now_ts(),
            "method": "POST",
            "path": "/v1/audio/transcriptions",
            "model": model,
            "response_format": response_format,
            "background": bool(background),
            "sha256": sha256,
            "nonce": nonce,
            "status": status,
        }
        if task_id is not None:
            entry["task_id"] = task_id
        self.state["audio_requests"].append(entry)
        _trimmed(self.state["audio_requests"])

    def log_text_request_locked(self, model, messages, status):
        entry = {
            "time": _now_ts(),
            "method": "POST",
            "path": "/v1/chat/completions",
            "model": model,
            "messages": messages if messages is not None else [],
            "status": status,
        }
        self.state["text_requests"].append(entry)
        _trimmed(self.state["text_requests"])

    def log_response_locked(self, kind, method, path, status, body, task_id=None):
        entry = {
            "time": _now_ts(),
            "kind": kind,
            "method": method,
            "path": path,
            "status": status,
            "body": body,
        }
        if task_id is not None:
            entry["task_id"] = task_id
        self.state["responses"].append(entry)
        _trimmed(self.state["responses"], 300)

    # -- tâches ---------------------------------------------------------------

    def create_task_locked(
        self,
        model,
        kind,
        fmt,
        language,
        prompt,
        sha256,
        nonce,
        duration,
        key_id,
        now,
        immediate_result=None,
        expires_override=None,
        compute_pending=True,
    ):
        self.state["task_seq"] = int(self.state.get("task_seq", 0)) + 1
        tid = "trn_%d" % self.state["task_seq"]
        config = self.state["config"]
        task = {
            "id": tid,
            "object": "transcription",
            "status": "queued",
            "progress": 0,
            "created_at": int(now),
            "expires_at": expires_override
            if expires_override is not None
            else self.expires_for_now(now),
            "duration": duration,
            "_format": fmt,
            "_kind": kind,
            "_model": model,
            "_language": language,
            "_prompt": prompt,
            "_sha256": sha256,
            "_nonce": nonce,
            "_key_id": key_id,
            "_poll_count": 0,
            "_ready_at": now + (float(config.get("delay_ms", 0)) / 1000.0),
        }
        if immediate_result is not None:
            task["status"] = "completed"
            task["progress"] = 1.0
            task["completed_at"] = int(now)
            task["_result"] = immediate_result
            task["_pending_compute"] = False
        else:
            task["_pending_compute"] = bool(compute_pending)
        self.state["tasks"][tid] = task
        return task

    def refresh_task_locked(self, task, now, is_get):
        status = task.get("status")
        if status in ("completed", "failed", "cancelled"):
            return
        if is_get:
            task["_poll_count"] = int(task.get("_poll_count", 0)) + 1
        polls = self.state["config"].get("polls", 2)
        try:
            polls = int(polls)
        except Exception:
            polls = 0
        ready = now >= float(task.get("_ready_at", 0))
        if ready and (polls <= 0 or int(task.get("_poll_count", 0)) >= polls):
            if self.state["config"].get("audio_mode") == "task_fail":
                task["status"] = "failed"
                task["progress"] = 1.0
                task["completed_at"] = int(now)
                task["error"] = {
                    "code": "transcription_failed",
                    "message": "Échec simulé de la transcription.",
                }
                task["_pending_compute"] = False
            else:
                task["status"] = "completed"
                task["progress"] = 1.0
                task["completed_at"] = int(now)
                result = compute_result(task.get("_kind", "clean"), task.get("_nonce"))
                task["_result"] = result
                if task.get("_pending_compute"):
                    self.state["compute_count"] = int(self.state.get("compute_count", 0)) + 1
                    task["_pending_compute"] = False
                self.state["results"][task["_key_id"]] = {
                    "sha256": task.get("_sha256"),
                    "model": task.get("_model"),
                    "language": task.get("_language", ""),
                    "prompt": task.get("_prompt", ""),
                    "kind": task.get("_kind", "clean"),
                    "result": result,
                    "duration": task.get("duration", default_duration(task.get("_kind", "clean"))),
                    "created_at": task.get("created_at", int(now)),
                    "expires_at": task.get("expires_at", self.expires_for_now(now)),
                }
        else:
            if int(task.get("_poll_count", 0)) >= 1 or (polls <= 0 and is_get):
                task["status"] = "in_progress"
                task["progress"] = 0.5
            else:
                task["status"] = "queued"

    def public_task_locked(self, task, fmt, now):
        pub = {
            "id": task["id"],
            "object": "transcription",
            "status": task["status"],
            "progress": task.get("progress", 0),
            "created_at": task.get("created_at", 0),
            "expires_at": task.get("expires_at", 0),
            "duration": task.get("duration", 0),
        }
        if task.get("completed_at") is not None:
            pub["completed_at"] = task["completed_at"]
        if task["status"] == "completed":
            no_speakers = self.state["config"].get("audio_mode") == "no_speakers"
            pub["output"] = format_output(
                task.get("_kind", "clean"),
                fmt,
                task.get("_result", {"text": ""}),
                task.get("duration", 0),
                task.get("_language", ""),
                no_speakers,
            )
        if task["status"] == "failed":
            pub["error"] = task.get(
                "error",
                {"code": "transcription_failed", "message": "Échec simulé."},
            )
        return pub

    # -- état public ----------------------------------------------------------

    def snapshot_locked(self, now):
        cfg = self.config_snapshot_locked()
        tasks_pub = {}
        for tid, task in self.state["tasks"].items():
            try:
                tasks_pub[tid] = self.public_task_locked(
                    task, task.get("_format", "json"), now
                )
            except Exception:
                continue
        return {
            "compute_count": int(self.state.get("compute_count", 0)),
            "requests": int(self.state.get("requests", 0)),
            "requests_audio": int(self.state.get("requests_audio", 0)),
            "requests_text": int(self.state.get("requests_text", 0)),
            "counters": {
                "compute_count": int(self.state.get("compute_count", 0)),
                "requests": int(self.state.get("requests", 0)),
                "requests_audio": int(self.state.get("requests_audio", 0)),
                "requests_text": int(self.state.get("requests_text", 0)),
            },
            "config": cfg,
            "audio_mode": cfg["audio_mode"],
            "text_mode": cfg["text_mode"],
            "polls": cfg["polls"],
            "delay_ms": cfg["delay_ms"],
            "ttl_seconds": cfg["ttl_seconds"],
            "models": list(cfg["models"]),
            "tasks": tasks_pub,
            "audio_requests": list(self.state["audio_requests"]),
            "text_requests": list(self.state["text_requests"]),
            "responses": list(self.state["responses"]),
        }

    def apply_control(self, payload):
        """Applique un contrôle. Rend (ok, message_erreur_ou_None, config, expired)."""
        if not isinstance(payload, dict):
            return False, "payload must be a JSON object", None, 0
        validated = {}
        if "audio_mode" in payload:
            if payload["audio_mode"] not in ALLOWED_MODES:
                return False, "invalid audio_mode", None, 0
            validated["audio_mode"] = payload["audio_mode"]
        if "text_mode" in payload:
            if payload["text_mode"] not in ALLOWED_MODES:
                return False, "invalid text_mode", None, 0
            validated["text_mode"] = payload["text_mode"]
        if "delay_ms" in payload:
            val = payload["delay_ms"]
            if isinstance(val, bool) or not isinstance(val, (int, float)) or val < 0:
                return False, "invalid delay_ms", None, 0
            validated["delay_ms"] = int(val) if float(val).is_integer() else float(val)
        if "polls" in payload:
            val = payload["polls"]
            if isinstance(val, bool) or not isinstance(val, (int, float)) or val < 0:
                return False, "invalid polls", None, 0
            validated["polls"] = int(val)
        if "ttl_seconds" in payload:
            val = payload["ttl_seconds"]
            if isinstance(val, bool) or not isinstance(val, (int, float)) or val < 0:
                return False, "invalid ttl_seconds", None, 0
            validated["ttl_seconds"] = (
                int(val) if float(val).is_integer() else float(val)
            )
        if "models" in payload:
            val = payload["models"]
            if not isinstance(val, list):
                return False, "invalid models", None, 0
            models = []
            for item in val:
                if isinstance(item, str) and item:
                    models.append(item)
                elif isinstance(item, dict) and isinstance(item.get("id"), str) and item["id"]:
                    models.append(item["id"])
                else:
                    return False, "invalid models item", None, 0
            validated["models"] = models
        reset = bool(payload.get("reset"))
        expire_now = bool(payload.get("expire_tasks_now"))

        with self.lock:
            if reset:
                self.state = self._default_state()
            cfg = self.state["config"]
            for key, val in validated.items():
                cfg[key] = val
            expired = 0
            if expire_now:
                now = time.time()
                for task in self.state["tasks"].values():
                    if isinstance(task, dict):
                        task["expires_at"] = 0
                for entry in self.state["results"].values():
                    if isinstance(entry, dict):
                        entry["expires_at"] = 0
                expired = self.purge_expired_locked(now)
            self.persist_locked()
            return True, None, self.config_snapshot_locked(), expired


# ---------------------------------------------------------------------------
# Handler HTTP

class FakeHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "PlumeFakeServer/1.0"
    sys_version = ""

    def log_message(self, fmt, *args):
        # On journalise nous-mêmes, sans en-têtes ni corps.
        return

    def log_error(self, fmt, *args):
        try:
            self.server.app.log_line("%s %s -> 400" % (self.command, self._log_path))
        except Exception:
            pass

    @property
    def app(self):
        return self.server.app

    # -- lecture du corps -----------------------------------------------------

    def _init_body(self):
        try:
            cl = int(self.headers.get("Content-Length") or 0)
        except Exception:
            cl = 0
        self._content_length = max(0, cl)
        self._body_consumed = self._content_length == 0

    def _drain_body(self):
        if self._body_consumed:
            return
        remaining = self._content_length
        while remaining > 0:
            try:
                chunk = self.rfile.read(min(65536, remaining))
            except Exception:
                break
            if not chunk:
                break
            remaining -= len(chunk)
        self._body_consumed = True

    def _read_body(self, max_bytes=8 * 1024 * 1024):
        if self._content_length > max_bytes:
            self._drain_body()
            raise ValueError("body too large")
        chunks = []
        remaining = self._content_length
        while remaining > 0:
            chunk = self.rfile.read(min(65536, remaining))
            if not chunk:
                break
            chunks.append(chunk)
            remaining -= len(chunk)
        self._body_consumed = True
        return b"".join(chunks)

    # -- réponses -------------------------------------------------------------

    def _send_raw(self, status, body, content_type):
        if isinstance(body, str):
            body = body.encode("utf-8")
        try:
            self.send_response(status)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            if body:
                self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError, OSError):
            pass
        self.close_connection = True
        try:
            self.app.log_line("%s %s -> %d" % (self.command, self._log_path, status))
        except Exception:
            pass

    def _send_json(self, status, obj):
        self._send_raw(
            status,
            json.dumps(obj, ensure_ascii=False),
            "application/json; charset=utf-8",
        )

    def _send_text(self, status, text):
        self._send_raw(status, text, "text/plain; charset=utf-8")

    # -- auth -----------------------------------------------------------------

    def _authorized(self, expected_key):
        header = self.headers.get("Authorization")
        if not header:
            return False
        parts = header.strip().split(None, 1)
        if len(parts) != 2 or parts[0].lower() != "bearer":
            return False
        candidate = parts[1].strip()
        try:
            return hmac.compare_digest(candidate, expected_key)
        except Exception:
            return False

    # -- dispatch -------------------------------------------------------------

    def do_GET(self):
        self._dispatch("GET")

    def do_POST(self):
        self._dispatch("POST")

    def _dispatch(self, method):
        parsed = urlsplit(self.path)
        path = parsed.path
        query = parse_qs(parsed.query)
        self._log_path = path
        self._current_path = path
        self._init_body()
        try:
            if path == "/_fake/state" and method == "GET":
                return self._handle_state()
            if path == "/_fake/control" and method == "POST":
                return self._handle_control()
            if path == "/v1/models" and method == "GET":
                return self._handle_models()
            if path == "/v1/chat/completions" and method == "POST":
                return self._handle_chat()
            if path == "/v1/audio/transcriptions" and method == "POST":
                return self._handle_audio_post()
            m = re.fullmatch(r"/v1/audio/transcriptions/([^/]+)(/cancel)?", path)
            if m:
                task_id = m.group(1)
                if m.group(2):
                    if method != "POST":
                        return self._method_not_allowed("POST")
                    return self._handle_audio_cancel(task_id)
                if method != "GET":
                    return self._method_not_allowed("GET")
                return self._handle_audio_get(task_id, query)
            self._drain_body()
            return self._send_json(404, _error_body("not_found", "Not found"))
        except Exception:
            self.close_connection = True
            try:
                self._send_json(500, _error_body("internal_error", "Internal fake server error.", "server_error"))
            except Exception:
                pass

    def _method_not_allowed(self, allow):
        self._drain_body()
        self._send_raw(405, "Method not allowed", "text/plain; charset=utf-8")

    # -- /_fake/state ---------------------------------------------------------

    def _handle_state(self):
        app = self.app
        with app.lock:
            now = time.time()
            removed = app.purge_expired_locked(now)
            snap = app.snapshot_locked(now)
            if removed:
                app.persist_locked()
        self._send_json(200, snap)

    # -- /_fake/control -------------------------------------------------------

    def _handle_control(self):
        app = self.app
        try:
            raw = self._read_body(max_bytes=1024 * 1024)
            payload = json.loads(raw.decode("utf-8") or "{}")
        except Exception:
            self._drain_body()
            return self._send_json(400, _error_body("invalid_json", "Invalid JSON body"))
        ok, err, cfg, expired = app.apply_control(payload)
        if not ok:
            return self._send_json(400, _error_body("invalid_control", err or "invalid control"))
        self._send_json(200, {"ok": True, "config": cfg, "expired": expired})

    # -- /v1/models -----------------------------------------------------------

    def _handle_models(self):
        app = self.app
        cfg = app.config_snapshot()
        if cfg["text_mode"] == "reject401" or not self._authorized(app.text_key):
            with app.lock:
                app.bump_requests_locked(text=True)
                app.log_response_locked(
                    "text",
                    "GET",
                    "/v1/models",
                    401,
                    _error_body("invalid_api_key", "Incorrect API key provided."),
                )
                app.persist_locked()
            return self._send_json(401, _error_body("invalid_api_key", "Incorrect API key provided."))
        if cfg["text_mode"] == "error500":
            with app.lock:
                app.bump_requests_locked(text=True)
                app.log_response_locked(
                    "text",
                    "GET",
                    "/v1/models",
                    500,
                    _error_body("internal_error", "Internal fake server error.", "server_error"),
                )
                app.persist_locked()
            return self._send_json(
                500, _error_body("internal_error", "Internal fake server error.", "server_error")
            )
        if cfg["text_mode"] == "slow" and cfg["delay_ms"]:
            time.sleep(float(cfg["delay_ms"]) / 1000.0)
        with app.lock:
            app.bump_requests_locked(text=True)
            now = time.time()
            app.purge_expired_locked(now)
            cfg2 = app.config_snapshot_locked()
            body = {"object": "list", "data": [{"id": m} for m in cfg2["models"]]}
            app.log_response_locked("text", "GET", "/v1/models", 200, body)
            app.persist_locked()
        self._send_json(200, body)

    # -- /v1/chat/completions -------------------------------------------------

    def _handle_chat(self):
        app = self.app
        cfg = app.config_snapshot()
        raw = b""
        try:
            raw = self._read_body(max_bytes=16 * 1024 * 1024)
        except ValueError:
            raw = b""
        data = None
        try:
            data = json.loads(raw.decode("utf-8"))
        except Exception:
            data = None
        model = data.get("model") if isinstance(data, dict) else None
        messages = data.get("messages") if isinstance(data, dict) else None
        if messages is not None and not isinstance(messages, list):
            messages = []

        if cfg["text_mode"] != "reject401" and self._authorized(app.text_key):
            auth_ok = True
        else:
            auth_ok = False
        if not auth_ok:
            with app.lock:
                app.bump_requests_locked(text=True)
                app.log_text_request_locked(model, messages, 401)
                err = _error_body("invalid_api_key", "Incorrect API key provided.")
                app.log_response_locked("text", "POST", "/v1/chat/completions", 401, err)
                app.persist_locked()
            return self._send_json(401, err)

        if cfg["text_mode"] == "error500":
            with app.lock:
                app.bump_requests_locked(text=True)
                app.log_text_request_locked(model, messages, 500)
                err = _error_body("internal_error", "Internal fake server error.", "server_error")
                app.log_response_locked("text", "POST", "/v1/chat/completions", 500, err)
                app.persist_locked()
            return self._send_json(500, err)

        if not isinstance(data, dict) or not isinstance(model, str) or not isinstance(messages, list):
            with app.lock:
                app.bump_requests_locked(text=True)
                app.log_text_request_locked(model, messages, 400)
                err = _error_body("invalid_request", "Invalid chat completions request body.")
                app.log_response_locked("text", "POST", "/v1/chat/completions", 400, err)
                app.persist_locked()
            return self._send_json(400, err)

        if cfg["text_mode"] == "slow" and cfg["delay_ms"]:
            time.sleep(float(cfg["delay_ms"]) / 1000.0)

        if cfg["text_mode"] == "incompatible":
            with app.lock:
                app.bump_requests_locked(text=True)
                app.log_text_request_locked(model, messages, 400)
                err = _error_body(
                    "incompatible_response_format",
                    "Incompatible response_format.",
                )
                app.log_response_locked("text", "POST", "/v1/chat/completions", 400, err)
                app.persist_locked()
            return self._send_json(400, err)

        known = model in cfg["models"]
        if cfg["text_mode"] == "unknown_model" or not known:
            with app.lock:
                app.bump_requests_locked(text=True)
                app.log_text_request_locked(model, messages, 404)
                err = _error_body(
                    "model_not_found",
                    "The model '%s' does not exist" % model,
                )
                app.log_response_locked("text", "POST", "/v1/chat/completions", 404, err)
                app.persist_locked()
            return self._send_json(404, err)

        # Étiquettes [[1A]] / [[1B]] dans les messages utilisateur, uniques et ordonnées.
        labels = []
        for msg in messages:
            if not isinstance(msg, dict):
                continue
            if msg.get("role") != "user":
                continue
            content = msg.get("content")
            if isinstance(content, list):
                parts = []
                for item in content:
                    if isinstance(item, dict) and isinstance(item.get("text"), str):
                        parts.append(item["text"])
                    elif isinstance(item, str):
                        parts.append(item)
                content = " ".join(parts)
            if not isinstance(content, str):
                continue
            for label in LABEL_RE.findall(content):
                if label not in labels:
                    labels.append(label)

        content_out = "Résumé factice par %s." % model
        for label in labels:
            content_out += " %s : point factice." % label

        now = _now_ts()
        response = {
            "id": "chatcmpl-fake-%d" % now,
            "object": "chat.completion",
            "created": now,
            "model": model,
            "choices": [
                {
                    "index": 0,
                    "message": {"role": "assistant", "content": content_out},
                    "finish_reason": "stop",
                }
            ],
            "usage": {
                "prompt_tokens": len(raw) // 4,
                "completion_tokens": max(1, len(content_out) // 4),
                "total_tokens": len(raw) // 4 + max(1, len(content_out) // 4),
            },
        }
        with app.lock:
            app.bump_requests_locked(text=True)
            app.log_text_request_locked(model, messages, 200)
            app.log_response_locked("text", "POST", "/v1/chat/completions", 200, response)
            app.persist_locked()
        self._send_json(200, response)

    # -- /v1/audio/transcriptions (POST) --------------------------------------

    def _handle_audio_post(self):
        app = self.app
        cfg = app.config_snapshot()
        if cfg["audio_mode"] == "reject401" or not self._authorized(app.audio_key):
            self._drain_body()
            with app.lock:
                app.bump_requests_locked(audio=True)
                app.log_audio_upload_locked(None, None, False, None, None, 401)
                app.log_response_locked(
                    "audio",
                    "POST",
                    "/v1/audio/transcriptions",
                    401,
                    _error_body("invalid_api_key", "Incorrect API key provided."),
                )
                app.persist_locked()
            return self._send_json(401, _error_body("invalid_api_key", "Incorrect API key provided."))

        if cfg["audio_mode"] == "error500":
            self._drain_body()
            with app.lock:
                app.bump_requests_locked(audio=True)
                app.log_audio_upload_locked(None, None, False, None, None, 500)
                err = _error_body("internal_error", "Internal fake server error.", "server_error")
                app.log_response_locked("audio", "POST", "/v1/audio/transcriptions", 500, err)
                app.persist_locked()
            return self._send_json(500, err)

        if cfg["audio_mode"] == "slow" and cfg["delay_ms"]:
            time.sleep(float(cfg["delay_ms"]) / 1000.0)

        content_type = self.headers.get("Content-Type", "")
        file_obj = None
        try:
            fields, file_obj, file_size, sha256 = parse_multipart(
                self.rfile, self._content_length, content_type
            )
            self._body_consumed = True
        except MultipartError:
            self.close_connection = True
            with app.lock:
                app.bump_requests_locked(audio=True)
                app.log_audio_upload_locked(None, None, False, None, None, 400)
                err = _error_body("invalid_file", "Invalid multipart body.")
                app.log_response_locked("audio", "POST", "/v1/audio/transcriptions", 400, err)
                app.persist_locked()
            return self._send_json(400, err)
        except Exception:
            self.close_connection = True
            with app.lock:
                app.bump_requests_locked(audio=True)
                app.log_audio_upload_locked(None, None, False, None, None, 400)
                err = _error_body("invalid_file", "Invalid multipart body.")
                app.log_response_locked("audio", "POST", "/v1/audio/transcriptions", 400, err)
                app.persist_locked()
            return self._send_json(400, err)

        try:
            model = fields.get("model") or "dictee"
            response_format = fields.get("response_format") or "json"
            background = (fields.get("background") or "").strip().lower() in (
                "true",
                "1",
                "yes",
                "on",
            )
            language = fields.get("language") or ""
            prompt = fields.get("prompt") or ""

            if file_obj is None or file_size <= 0 or sha256 is None:
                err = _error_body("invalid_file", "Empty or missing audio file.")
                with app.lock:
                    app.bump_requests_locked(audio=True)
                    app.log_audio_upload_locked(model, response_format, background, sha256, None, 400)
                    app.log_response_locked("audio", "POST", "/v1/audio/transcriptions", 400, err)
                    app.persist_locked()
                return self._send_json(400, err)

            file_obj.seek(0)
            ok_magic, nonce, streaminfo_duration = inspect_flac(file_obj)

            if not ok_magic:
                err = _error_body("invalid_file", "File is not a valid FLAC (missing fLaC magic).")
                with app.lock:
                    app.bump_requests_locked(audio=True)
                    app.log_audio_upload_locked(model, response_format, background, sha256, nonce, 400)
                    app.log_response_locked("audio", "POST", "/v1/audio/transcriptions", 400, err)
                    app.persist_locked()
                return self._send_json(400, err)

            if cfg["audio_mode"] == "unknown_model":
                err = _error_body(
                    "model_not_found", "The model '%s' does not exist" % model
                )
                with app.lock:
                    app.bump_requests_locked(audio=True)
                    app.log_audio_upload_locked(model, response_format, background, sha256, nonce, 404)
                    app.log_response_locked("audio", "POST", "/v1/audio/transcriptions", 404, err)
                    app.persist_locked()
                return self._send_json(404, err)

            if cfg["audio_mode"] == "incompatible" or response_format not in ALL_FORMATS:
                err = _error_body(
                    "incompatible_response_format",
                    "Incompatible response_format '%s'." % response_format,
                )
                with app.lock:
                    app.bump_requests_locked(audio=True)
                    app.log_audio_upload_locked(model, response_format, background, sha256, nonce, 400)
                    app.log_response_locked("audio", "POST", "/v1/audio/transcriptions", 400, err)
                    app.persist_locked()
                return self._send_json(400, err)

            kind = (
                "diarize"
                if (model in DIARIZE_MODELS or response_format == "diarized_json")
                else "clean"
            )
            duration = streaminfo_duration or default_duration(kind)
            key_id = key_id_for(sha256, model, language, prompt, kind)
            no_speakers = cfg["audio_mode"] == "no_speakers"

            with app.lock:
                now = time.time()
                app.purge_expired_locked(now)
                app.bump_requests_locked(audio=True)

                active = None
                for task in app.state["tasks"].values():
                    if (
                        isinstance(task, dict)
                        and task.get("_key_id") == key_id
                        and task.get("status") in ("queued", "in_progress")
                    ):
                        active = task
                        break
                cached = app.state["results"].get(key_id)

                if background:
                    if active is not None:
                        task = active
                    elif cached is not None:
                        found = None
                        for task_candidate in app.state["tasks"].values():
                            if (
                                isinstance(task_candidate, dict)
                                and task_candidate.get("_key_id") == key_id
                                and task_candidate.get("status") == "completed"
                            ):
                                found = task_candidate
                                break
                        if found is not None:
                            task = found
                        else:
                            task = app.create_task_locked(
                                model,
                                kind,
                                response_format,
                                language,
                                prompt,
                                sha256,
                                nonce,
                                cached.get("duration", duration),
                                key_id,
                                now,
                                immediate_result=cached.get("result"),
                                expires_override=cached.get("expires_at"),
                                compute_pending=False,
                            )
                    else:
                        task = app.create_task_locked(
                            model,
                            kind,
                            response_format,
                            language,
                            prompt,
                            sha256,
                            nonce,
                            duration,
                            key_id,
                            now,
                        )
                        app.refresh_task_locked(task, now, is_get=False)
                    pub = app.public_task_locked(task, response_format, now)
                    app.log_audio_upload_locked(
                        model,
                        response_format,
                        True,
                        sha256,
                        nonce,
                        200,
                        task_id=task["id"],
                    )
                    app.log_response_locked(
                        "audio",
                        "POST",
                        "/v1/audio/transcriptions",
                        200,
                        pub,
                        task_id=task["id"],
                    )
                    app.persist_locked()
                    return self._send_json(200, pub)

                # Synchrone
                if active is not None:
                    result = compute_result(active.get("_kind", kind), active.get("_nonce"))
                    out = format_output(
                        active.get("_kind", kind),
                        response_format,
                        result,
                        active.get("duration", duration),
                        language,
                        no_speakers,
                    )
                elif cached is not None:
                    out = format_output(
                        cached.get("kind", kind),
                        response_format,
                        cached.get("result", {"text": ""}),
                        cached.get("duration", duration),
                        language,
                        no_speakers,
                    )
                else:
                    result = compute_result(kind, nonce)
                    app.state["compute_count"] = int(app.state.get("compute_count", 0)) + 1
                    expires_at = app.expires_for_now(now)
                    app.state["results"][key_id] = {
                        "sha256": sha256,
                        "model": model,
                        "language": language,
                        "prompt": prompt,
                        "kind": kind,
                        "result": result,
                        "duration": duration,
                        "created_at": int(now),
                        "expires_at": expires_at,
                    }
                    out = format_output(
                        kind, response_format, result, duration, language, no_speakers
                    )
                log_body = out if response_format != "text" else {"text": out}
                app.log_audio_upload_locked(
                    model, response_format, False, sha256, nonce, 200
                )
                app.log_response_locked(
                    "audio", "POST", "/v1/audio/transcriptions", 200, log_body
                )
                app.persist_locked()

            if response_format == "text":
                return self._send_text(200, out)
            return self._send_json(200, out)
        finally:
            if file_obj is not None:
                try:
                    file_obj.close()
                except Exception:
                    pass

    # -- GET /v1/audio/transcriptions/<id> -------------------------------------

    def _handle_audio_get(self, task_id, query):
        app = self.app
        cfg = app.config_snapshot()
        if cfg["audio_mode"] == "reject401" or not self._authorized(app.audio_key):
            with app.lock:
                app.bump_requests_locked(audio=True)
                err = _error_body("invalid_api_key", "Incorrect API key provided.")
                app.log_response_locked("audio", "GET", "/v1/audio/transcriptions/" + task_id, 401, err)
                app.persist_locked()
            return self._send_json(401, _error_body("invalid_api_key", "Incorrect API key provided."))
        if cfg["audio_mode"] == "error500":
            with app.lock:
                app.bump_requests_locked(audio=True)
                err = _error_body("internal_error", "Internal fake server error.", "server_error")
                app.log_response_locked("audio", "GET", "/v1/audio/transcriptions/" + task_id, 500, err)
                app.persist_locked()
            return self._send_json(500, err)
        if cfg["audio_mode"] == "slow" and cfg["delay_ms"]:
            time.sleep(float(cfg["delay_ms"]) / 1000.0)

        with app.lock:
            now = time.time()
            app.purge_expired_locked(now)
            app.bump_requests_locked(audio=True)
            task = app.state["tasks"].get(task_id)
            if task is None or not isinstance(task, dict):
                err = _error_body("task_not_found", "Task not found or expired.")
                app.log_response_locked("audio", "GET", "/v1/audio/transcriptions/" + task_id, 404, err)
                app.persist_locked()
                return self._send_json(404, err)

            requested = None
            vals = query.get("response_format")
            if vals:
                requested = vals[0]
            fmt = requested if requested else task.get("_format", "json")
            if app.state["config"].get("audio_mode") == "incompatible" or not _compatible(
                task.get("_kind", "clean"), fmt
            ):
                err = _error_body(
                    "incompatible_response_format",
                    "Incompatible response_format '%s' for this task." % fmt,
                )
                app.log_response_locked("audio", "GET", "/v1/audio/transcriptions/" + task_id, 400, err)
                app.persist_locked()
                return self._send_json(400, err)

            app.refresh_task_locked(task, now, is_get=True)
            # Une tâche peut expirer pendant le traitement : on repurge par sécurité.
            if time.time() >= float(task.get("expires_at", 0) or 0) and task.get("expires_at") is not None:
                if app.purge_expired_locked(time.time()) > 0:
                    err = _error_body("task_not_found", "Task not found or expired.")
                    app.log_response_locked("audio", "GET", "/v1/audio/transcriptions/" + task_id, 404, err)
                    app.persist_locked()
                    return self._send_json(404, err)
            pub = app.public_task_locked(task, fmt, now)
            app.log_response_locked(
                "audio",
                "GET",
                "/v1/audio/transcriptions/" + task_id,
                200,
                pub,
                task_id=task_id,
            )
            app.persist_locked()
        self._send_json(200, pub)

    # -- POST /v1/audio/transcriptions/<id>/cancel -----------------------------

    def _handle_audio_cancel(self, task_id):
        app = self.app
        cfg = app.config_snapshot()
        if cfg["audio_mode"] == "reject401" or not self._authorized(app.audio_key):
            with app.lock:
                app.bump_requests_locked(audio=True)
                err = _error_body("invalid_api_key", "Incorrect API key provided.")
                app.log_response_locked(
                    "audio", "POST", "/v1/audio/transcriptions/" + task_id + "/cancel", 401, err
                )
                app.persist_locked()
            return self._send_json(401, _error_body("invalid_api_key", "Incorrect API key provided."))
        if cfg["audio_mode"] == "error500":
            with app.lock:
                app.bump_requests_locked(audio=True)
                err = _error_body("internal_error", "Internal fake server error.", "server_error")
                app.log_response_locked(
                    "audio", "POST", "/v1/audio/transcriptions/" + task_id + "/cancel", 500, err
                )
                app.persist_locked()
            return self._send_json(500, err)
        if cfg["audio_mode"] == "slow" and cfg["delay_ms"]:
            time.sleep(float(cfg["delay_ms"]) / 1000.0)

        with app.lock:
            now = time.time()
            app.purge_expired_locked(now)
            app.bump_requests_locked(audio=True)
            task = app.state["tasks"].get(task_id)
            if task is None or not isinstance(task, dict):
                err = _error_body("task_not_found", "Task not found or expired.")
                app.log_response_locked(
                    "audio", "POST", "/v1/audio/transcriptions/" + task_id + "/cancel", 404, err
                )
                app.persist_locked()
                return self._send_json(404, err)
            if task.get("status") not in ("completed", "failed", "cancelled"):
                task["status"] = "cancelled"
                task["completed_at"] = int(now)
                task["_pending_compute"] = False
            pub = app.public_task_locked(task, task.get("_format", "json"), now)
            app.log_response_locked(
                "audio",
                "POST",
                "/v1/audio/transcriptions/" + task_id + "/cancel",
                200,
                pub,
                task_id=task_id,
            )
            app.persist_locked()
        self._send_json(200, pub)


# ---------------------------------------------------------------------------
# Serveur et CLI

class FakeHTTPServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self, server_address, handler_class, app):
        self.app = app
        super().__init__(server_address, handler_class)

    def server_bind(self):
        # HTTPServer cherche ici le nom réseau de la machine, ce qui prend plusieurs secondes sous macOS 26.
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address[:2]


def build_arg_parser():
    parser = argparse.ArgumentParser(
        description="Faux serveur local Plume (dictee + serveur de texte factices)."
    )
    parser.add_argument("--port", type=int, required=True, help="Port d'écoute (0 = éphémère)")
    parser.add_argument("--host", default="127.0.0.1", help="Adresse d'écoute (défaut 127.0.0.1)")
    parser.add_argument(
        "--state-dir",
        default=None,
        help="Dossier d'état persistant (défaut : dossier temporaire)",
    )
    parser.add_argument("--tls-cert", default=None, help="Certificat PEM pour HTTPS")
    parser.add_argument("--tls-key", default=None, help="Clé PEM pour HTTPS")
    parser.add_argument("--ttl-seconds", type=float, default=86400, help="Durée de vie des tâches")
    parser.add_argument("--polls", type=int, default=2, help="Nombre de GET avant complétion")
    parser.add_argument("--delay-ms", type=float, default=0, help="Délai de traitement simulé (ms)")
    return parser


def main(argv=None):
    args = build_arg_parser().parse_args(argv)
    if int(args.ttl_seconds) == args.ttl_seconds:
        args.ttl_seconds = int(args.ttl_seconds)
    if float(args.delay_ms).is_integer():
        args.delay_ms = int(args.delay_ms)

    state_dir = args.state_dir
    if not state_dir:
        state_dir = tempfile.mkdtemp(prefix="plume-fake-server-")
    state_dir = os.path.abspath(state_dir)
    os.makedirs(state_dir, exist_ok=True)

    app = FakeApp(state_dir, args)
    httpd = FakeHTTPServer((args.host, args.port), FakeHandler, app)

    use_tls = bool(args.tls_cert or args.tls_key)
    if use_tls:
        if not (args.tls_cert and args.tls_key):
            app.log_line("TLS requires both --tls-cert and --tls-key")
            try:
                app.log_fp.close()
            except Exception:
                pass
            return 2
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(certfile=args.tls_cert, keyfile=args.tls_key)
        httpd.socket = ctx.wrap_socket(httpd.socket, server_side=True)

    actual_port = httpd.server_address[1]
    scheme = "https" if use_tls else "http"
    app.log_line(
        "Fake server listening on %s://%s:%d (state: %s)"
        % (scheme, args.host, actual_port, state_dir)
    )
    try:
        httpd.serve_forever(poll_interval=0.05)
    except KeyboardInterrupt:
        pass
    finally:
        try:
            httpd.server_close()
        except Exception:
            pass
        try:
            app.log_fp.close()
        except Exception:
            pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
