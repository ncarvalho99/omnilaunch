#!/usr/bin/env python3
"""OmniLaunch ThemeShop Dynamic Banners Service & Admin Panel

Provides an API and modern admin dashboard for managing dynamic carousel banners
in OmniLaunch (Icons and YouTube Music tabs).
Persists to /srv/themes/banners.json and /srv/themes/banners/.
"""

import os
import json
import uuid
import secrets
import time
import threading
import tempfile
from pathlib import Path
from urllib.parse import urlsplit
from typing import Dict, List, Optional, Any
from datetime import datetime, timezone

from fastapi import FastAPI, Request, HTTPException, Depends, UploadFile, File, Form, status
from fastapi.responses import HTMLResponse, JSONResponse, RedirectResponse
from fastapi.staticfiles import StaticFiles
from starlette.middleware.cors import CORSMiddleware
from pydantic import BaseModel, Field
from banner_validation import (MAX_IMAGE_BYTES, MAX_ACTIVE_ARTWORK_BYTES, MAX_CATALOG_BYTES,
                               content_digest_from_url,
                               validate_image, validate_items)

BANNERS_FILE = Path(os.getenv("SWITCHU_BANNERS_FILE", "/srv/themes/banners.json"))
BANNERS_DIR = Path(os.getenv("SWITCHU_BANNERS_DIR", "/srv/themes/banners"))
ADMIN_PASSWORD = os.getenv("SWITCHU_BANNERS_ADMIN_PASSWORD") or os.getenv("SWITCHU_BANNERS_PASSWORD", "")
COOKIE_NAME = "omnilaunch_admin_session"
SESSION_TTL = 60 * 60 * 8
MAX_SESSIONS = 128
VALID_SESSIONS: dict[str, float] = {}
NO_STORE = {"Cache-Control": "no-store"}
ADMIN_ALLOWED_ORIGINS = [
    "https://admin.nclabs.dev",
]
LEGACY_ADMIN_ORIGINS = [
    "https://themes.nclabs.dev",
]
ALL_ADMIN_ORIGINS = set(ADMIN_ALLOWED_ORIGINS + LEGACY_ADMIN_ORIGINS)
WRITE_LOCK = threading.Lock()

app = FastAPI(title="OmniLaunch ThemeShop Banner Admin", docs_url=None, redoc_url=None)
app.add_middleware(
    CORSMiddleware,
    allow_origins=ADMIN_ALLOWED_ORIGINS + LEGACY_ADMIN_ORIGINS,
    allow_credentials=True,
    allow_methods=["GET", "POST", "OPTIONS"],
    allow_headers=["*"],
)

def ensure_storage():
    BANNERS_DIR.mkdir(parents=True, exist_ok=True)
    if not BANNERS_FILE.exists():
        initial = {
            "version": 1,
            "updated_at": datetime.now(timezone.utc).isoformat(),
            "banners": {
                "icons": [],
                "music": []
            }
        }
        with open(BANNERS_FILE, "w", encoding="utf-8") as f:
            json.dump(initial, f, indent=2, ensure_ascii=False)

def read_banners() -> dict:
    try:
        ensure_storage()
        with open(BANNERS_FILE, "r", encoding="utf-8") as f:
            data = json.load(f)
            if (not isinstance(data, dict) or data.get("version") != 1 or
                    not isinstance(data.get("banners"), dict)):
                raise ValueError("invalid catalog structure")
            # Verify the stored document before ever using it as a save base.
            # Legacy catalogs may omit composition/revision; they remain valid.
            validate_items(data["banners"])
            revision = data.get("revision", "")
            if not isinstance(revision, str) or len(revision) > 128:
                raise ValueError("invalid catalog revision")
            return data
    except (OSError, ValueError, TypeError, json.JSONDecodeError):
        # Never expose filesystem paths or return a valid-looking empty catalog.
        return {"version": 1, "banners": {"icons": [], "music": []}, "error": "catalog unavailable"}

def write_banners(data: dict):
    """Publish through a unique same-directory temp file and atomic replace.

    The configured catalog directory must be writable by the service; merely
    making the existing catalog file writable is not enough for os.replace().
    """
    ensure_storage()
    data["updated_at"] = datetime.now(timezone.utc).isoformat()
    encoded = json.dumps(data, indent=2, ensure_ascii=False).encode("utf-8")
    if len(encoded) > MAX_CATALOG_BYTES:
        raise ValueError("catalog too large")
    temp_name = None
    try:
        with tempfile.NamedTemporaryFile(mode="wb", dir=BANNERS_FILE.parent,
                                         prefix=".banners-", suffix=".tmp", delete=False) as f:
            temp_name = f.name
            f.write(encoded)
            f.flush()
            os.fsync(f.fileno())
        os.chmod(temp_name, 0o644)
        os.replace(temp_name, BANNERS_FILE)
        temp_name = None
        # Persist the directory entry where the platform supports it.
        if hasattr(os, "O_DIRECTORY"):
            fd = os.open(str(BANNERS_FILE.parent), os.O_RDONLY | os.O_DIRECTORY)
            try:
                os.fsync(fd)
            finally:
                os.close(fd)
    finally:
        if temp_name is not None:
            try:
                os.unlink(temp_name)
            except FileNotFoundError:
                pass

def check_auth(request: Request) -> bool:
    token = request.cookies.get(COOKIE_NAME, "")
    return bool(ADMIN_PASSWORD) and VALID_SESSIONS.get(token, 0) > time.monotonic()


def require_auth(request: Request) -> None:
    if not check_auth(request):
        raise HTTPException(status_code=401, detail="Não autorizado", headers=NO_STORE)
    # Browsers send Origin for the dashboard's POST requests. SameSite cookies
    # are helpful, but explicit origin checking also covers same-site siblings.
    if request.method not in ("GET", "HEAD"):
        origin = request.headers.get("origin")
        if origin and origin not in ALL_ADMIN_ORIGINS:
            raise HTTPException(status_code=403, detail="Origem inválida", headers=NO_STORE)


@app.get("/api/admin/banners", dependencies=[Depends(require_auth)])
async def get_admin_banners():
    data = read_banners()
    if "error" in data:
        raise HTTPException(status_code=503, detail="Catálogo indisponível", headers=NO_STORE)
    return JSONResponse(data, headers=NO_STORE)

# Public read endpoint for fallback/direct access
@app.get("/api/banners")
async def get_banners():
    data = read_banners()
    if "error" in data:
        raise HTTPException(status_code=503, detail="Catálogo indisponível", headers=NO_STORE)
    return JSONResponse(data, headers={"Cache-Control": "no-cache"})

@app.post("/api/login")
async def login(request: Request, password: str = Form(...)):
    origin = request.headers.get("origin")
    if origin and origin not in ALL_ADMIN_ORIGINS:
        raise HTTPException(status_code=403, detail="Origem inválida", headers=NO_STORE)
    if not ADMIN_PASSWORD:
        raise HTTPException(status_code=503, detail="Administração indisponível", headers=NO_STORE)
    if not secrets.compare_digest(password.encode("utf-8"), ADMIN_PASSWORD.encode("utf-8")):
        raise HTTPException(status_code=401, detail="Senha incorreta", headers=NO_STORE)
    now = time.monotonic()
    for token, expires in list(VALID_SESSIONS.items()):
        if expires <= now:
            del VALID_SESSIONS[token]
    if len(VALID_SESSIONS) >= MAX_SESSIONS:
        VALID_SESSIONS.pop(next(iter(VALID_SESSIONS)))
    token = secrets.token_urlsafe(32)
    VALID_SESSIONS[token] = now + SESSION_TTL
    response = JSONResponse({"status": "ok"}, headers=NO_STORE)
    response.set_cookie(COOKIE_NAME, token, httponly=True, secure=True,
                        max_age=SESSION_TTL, samesite="strict")
    return response


@app.post("/api/logout")
async def logout(request: Request):
    origin = request.headers.get("origin")
    if origin and origin not in ALL_ADMIN_ORIGINS:
        raise HTTPException(status_code=403, detail="Origem inválida", headers=NO_STORE)
    VALID_SESSIONS.pop(request.cookies.get(COOKIE_NAME, ""), None)
    response = JSONResponse({"status": "ok"}, headers=NO_STORE)
    response.delete_cookie(COOKIE_NAME, secure=True, httponly=True, samesite="strict")
    return response


class BannerItem(BaseModel):
    id: Optional[str] = None
    title: str
    subtitle: str = ""
    badge: str = "star"
    imageUrl: str = ""
    bgStart: str = "#001d4a"
    bgEnd: str = "#003882"
    order: int = 1
    active: bool = True
    textInImage: bool = False
    artworkRevision: str = ""

    class Config:
        extra = "forbid"

class SaveBannersPayload(BaseModel):
    # Keep raw values for strict validation: Pydantic's coercion would turn
    # strings such as "false" into booleans before we can reject them.
    banners: Dict[str, Any]
    # Mandatory optimistic-concurrency token; empty string represents the
    # initial legacy catalog with no revision. Missing tokens never bypass it.
    revision: str

    class Config:
        extra = "forbid"

@app.post("/api/banners", dependencies=[Depends(require_auth)])
async def save_banners(payload: SaveBannersPayload):
    try:
        normalized = validate_items(payload.banners)
    except ValueError as exc:
        raise HTTPException(status_code=422, detail=str(exc), headers=NO_STORE) from exc
    with WRITE_LOCK:
        current = read_banners()
        if "error" in current:
            # Do not turn a corrupt existing catalog into a successful empty save.
            raise HTTPException(status_code=503, detail="Catálogo existente inválido", headers=NO_STORE)
        current_revision = current.get("revision", "")
        if payload.revision != current_revision:
            raise HTTPException(status_code=409, detail="Catálogo alterado; recarregue antes de salvar", headers=NO_STORE)
        # The console stages every active image before accepting a catalog.
        # All artwork is served from this server's immutable local directory;
        # reject missing or excessive aggregate data before publication.
        seen_urls = set()
        total_bytes = 0
        for items in normalized.values():
            for item in items:
                url = item["imageUrl"]
                if not item["active"] or not url or url in seen_urls:
                    continue
                seen_urls.add(url)
                name = urlsplit(url).path.rsplit("/", 1)[-1]
                path = BANNERS_DIR / name
                try:
                    if path.is_symlink() or not path.is_file():
                        raise OSError("missing artwork")
                    size = path.stat().st_size
                    if size <= 0 or size > MAX_IMAGE_BYTES:
                        raise ValueError("artwork size")
                    total_bytes += size
                    if total_bytes > MAX_ACTIVE_ARTWORK_BYTES:
                        raise ValueError("aggregate artwork size")
                    # Existing assets may predate the upload validator.
                    digest = validate_image(path.read_bytes())[0]
                    # A content-addressed name must still hold its own bytes;
                    # otherwise a swapped file would keep the old cache key.
                    addressed = content_digest_from_url(url)
                    if addressed is not None and addressed != digest:
                        raise ValueError("artwork content differs from its address")
                except (OSError, ValueError) as exc:
                    raise HTTPException(status_code=422, detail="Arte inválida, ausente ou grande demais", headers=NO_STORE) from exc
        current["version"] = 1
        current["banners"] = normalized
        current["revision"] = uuid.uuid4().hex
        try:
            write_banners(current)
        except (OSError, ValueError) as exc:
            raise HTTPException(status_code=503, detail="Não foi possível salvar o catálogo", headers=NO_STORE) from exc
    return JSONResponse({"status": "ok", "banners": current["banners"],
                         "revision": current["revision"], "updated_at": current["updated_at"]}, headers=NO_STORE)

@app.post("/api/upload", dependencies=[Depends(require_auth)])
async def upload_artwork(file: UploadFile = File(...)):
    # Read at most the hard cap plus one byte; the supplied name/extension is
    # ignored. Validate full container and decoded pixels before publication.
    data = await file.read(MAX_IMAGE_BYTES + 1)
    try:
        digest, ext, width, height = validate_image(data)
    except ValueError as exc:
        raise HTTPException(status_code=400, detail="Imagem inválida ou grande demais", headers=NO_STORE) from exc
    filename = f"banner_{digest}{ext}"
    dest = BANNERS_DIR / filename
    with WRITE_LOCK:
        ensure_storage()
        if dest.exists():
            # Never overwrite a content-addressed URL; a mismatch is a server
            # integrity problem rather than permission to replace cached bytes.
            if dest.read_bytes() != data:
                raise HTTPException(status_code=409, detail="Conflito de imagem", headers=NO_STORE)
        else:
            temp_name = None
            try:
                with tempfile.NamedTemporaryFile(mode="wb", dir=BANNERS_DIR,
                                                 prefix=".upload-", suffix=".tmp", delete=False) as f:
                    temp_name = f.name
                    f.write(data)
                    f.flush()
                    os.fsync(f.fileno())
                os.chmod(temp_name, 0o644)
                # Link creates the immutable destination exclusively; unlike
                # replace it cannot overwrite an existing cached asset.
                try:
                    os.link(temp_name, dest)
                except FileExistsError:
                    if dest.read_bytes() != data:
                        raise HTTPException(status_code=409, detail="Conflito de imagem", headers=NO_STORE)
            finally:
                if temp_name is not None:
                    try:
                        os.unlink(temp_name)
                    except FileNotFoundError:
                        pass
    url = f"https://themes.nclabs.dev/banners/{filename}"
    return JSONResponse({"status": "ok", "filename": filename, "url": url,
                         "artworkRevision": "sha256:" + digest,
                         "width": width, "height": height}, headers=NO_STORE)

# Dashboard HTML template
LOGIN_HTML = """<!DOCTYPE html>
<html lang="pt-BR">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>OmniLaunch - Login Administrativo</title>
  <style>
    :root {
      --bg-dark: #0a0d14;
      --card-bg: rgba(18, 25, 40, 0.95);
      --accent-blue: #00a3ff;
      --accent-glow: rgba(0, 163, 255, 0.45);
      --text-main: #f0f4fc;
      --text-sub: #8ea1c1;
    }
    * { box-sizing: border-box; margin: 0; padding: 0; }
    body {
      background: var(--bg-dark);
      color: var(--text-main);
      font-family: -apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, Helvetica, Arial, sans-serif;
      min-height: 100vh;
      display: flex;
      align-items: center;
      justify-content: center;
      padding: 20px;
    }
    .login-box {
      background: var(--card-bg);
      border: 1px solid var(--accent-blue);
      border-radius: 20px;
      padding: 40px;
      width: 100%;
      max-width: 400px;
      text-align: center;
      box-shadow: 0 0 30px var(--accent-glow);
    }
    .logo-box {
      display: flex;
      align-items: center;
      justify-content: center;
      gap: 12px;
      font-size: 20px;
      font-weight: 700;
      letter-spacing: -0.5px;
      margin-bottom: 20px;
    }
    .logo-diamond {
      width: 22px;
      height: 22px;
      background: linear-gradient(135deg, #00d2ff, #0065ff);
      transform: rotate(45deg);
      border-radius: 4px;
      box-shadow: 0 0 12px #00a3ff;
    }
    .form-input {
      width: 100%;
      background: rgba(0,0,0,0.4);
      border: 1px solid rgba(255,255,255,0.15);
      border-radius: 10px;
      padding: 12px 14px;
      color: var(--text-main);
      font-size: 15px;
      outline: none;
      margin-bottom: 16px;
    }
    .form-input:focus { border-color: var(--accent-blue); }
    .btn {
      width: 100%;
      background: linear-gradient(135deg, #0065ff, #00d2ff);
      color: #fff;
      border: none;
      border-radius: 10px;
      padding: 12px;
      font-size: 15px;
      font-weight: 600;
      cursor: pointer;
    }
    .error-msg {
      color: #ff4757;
      font-size: 13px;
      margin-top: 12px;
      display: none;
    }
  </style>
</head>
<body>
  <div class="login-box">
    <div class="logo-box">
      <div class="logo-diamond"></div>
      <span>OmniLaunch</span>
    </div>
    <h3 style="margin-bottom: 8px;">Painel de Banners</h3>
    <p style="color: var(--text-sub); font-size: 14px; margin-bottom: 24px;">Digite a senha de administrador para acessar.</p>
    <form id="login-form">
      <input type="password" id="login-pass" class="form-input" placeholder="Senha do Administrador" required autofocus>
      <button type="submit" class="btn">Entrar</button>
      <div id="error" class="error-msg">Senha incorreta ou acesso bloqueado.</div>
    </form>
  </div>
  <script>
    document.getElementById('login-form').addEventListener('submit', async (e) => {
      e.preventDefault();
      const err = document.getElementById('error');
      err.style.display = 'none';
      const pass = document.getElementById('login-pass').value;
      const formData = new FormData();
      formData.append('password', pass);
      try {
        const res = await fetch('/api/login', { method: 'POST', body: formData });
        if (res.ok) {
          window.location.reload();
        } else {
          err.style.display = 'block';
        }
      } catch (e) {
        err.textContent = 'Erro de conexão.';
        err.style.display = 'block';
      }
    });
  </script>
</body>
</html>
"""

DASHBOARD_HTML = """<!DOCTYPE html>
<html lang="pt-BR">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>OmniLaunch - Painel de Banners</title>
  <style>
    :root {
      --bg-dark: #0a0d14;
      --card-bg: rgba(18, 25, 40, 0.7);
      --card-border: rgba(0, 163, 255, 0.25);
      --accent-blue: #00a3ff;
      --accent-glow: rgba(0, 163, 255, 0.45);
      --text-main: #f0f4fc;
      --text-sub: #8ea1c1;
      --danger: #ff4757;
      --success: #2ed573;
    }
    * { box-sizing: border-box; margin: 0; padding: 0; }
    body {
      background: var(--bg-dark);
      color: var(--text-main);
      font-family: -apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, Helvetica, Arial, sans-serif;
      min-height: 100vh;
      display: flex;
      flex-direction: column;
    }
    header {
      background: rgba(13, 19, 33, 0.85);
      backdrop-filter: blur(16px);
      border-bottom: 1px solid rgba(255, 255, 255, 0.08);
      padding: 16px 32px;
      display: flex;
      align-items: center;
      justify-content: space-between;
      flex-wrap: wrap;
      gap: 12px;
    }
    @media (max-width: 600px) {
      header { padding: 12px 16px; }
      .container { padding: 20px 12px; }
      .tabs-bar { flex-wrap: wrap; }
      .tab-btn { padding: 10px 14px; }
    }
    .logo-box {
      display: flex;
      align-items: center;
      gap: 12px;
      font-size: 20px;
      font-weight: 700;
      letter-spacing: -0.5px;
    }
    .logo-diamond {
      width: 32px;
      height: 32px;
      background: linear-gradient(135deg, #00d2ff, #0055ff);
      clip-path: polygon(50% 0%, 100% 50%, 50% 100%, 0% 50%);
    }
    .container {
      max-width: 1280px;
      width: 100%;
      margin: 0 auto;
      padding: 32px 20px;
      flex: 1;
    }
    .tabs-bar {
      display: flex;
      gap: 12px;
      margin-bottom: 24px;
      border-bottom: 1px solid rgba(255, 255, 255, 0.08);
      padding-bottom: 12px;
    }
    .tab-btn {
      background: rgba(255, 255, 255, 0.04);
      color: var(--text-sub);
      border: 1px solid rgba(255, 255, 255, 0.1);
      padding: 10px 24px;
      border-radius: 20px;
      font-size: 15px;
      font-weight: 600;
      cursor: pointer;
      transition: all 0.2s ease;
    }
    .tab-btn.active {
      background: var(--accent-blue);
      color: #fff;
      border-color: var(--accent-blue);
      box-shadow: 0 0 16px var(--accent-glow);
    }
    .actions-bar {
      display: flex;
      justify-content: space-between;
      align-items: center;
      margin-bottom: 24px;
    }
    .btn {
      background: var(--accent-blue);
      color: #fff;
      border: none;
      padding: 10px 20px;
      border-radius: 8px;
      font-weight: 600;
      font-size: 14px;
      cursor: pointer;
      display: inline-flex;
      align-items: center;
      gap: 8px;
      transition: all 0.2s;
    }
    .btn:hover {
      box-shadow: 0 0 16px var(--accent-glow);
      filter: brightness(1.1);
    }
    .btn-save {
      background: #2ed573;
    }
    .btn-save:hover {
      box-shadow: 0 0 16px rgba(46, 213, 115, 0.4);
    }
    .btn-danger {
      background: rgba(255, 71, 87, 0.15);
      color: var(--danger);
      border: 1px solid var(--danger);
    }
    .btn-secondary {
      background: rgba(255, 255, 255, 0.08);
      color: var(--text-main);
    }
    .banner-card {
      background: var(--card-bg);
      border: 1px solid rgba(255, 255, 255, 0.08);
      border-radius: 16px;
      padding: 20px;
      margin-bottom: 24px;
      backdrop-filter: blur(12px);
      transition: border 0.2s;
    }
    .banner-card:hover {
      border-color: var(--card-border);
    }
    /* Banner Preview replica */
    .banner-preview-box {
      width: 100%;
      height: 160px;
      border-radius: 18px;
      position: relative;
      overflow: hidden;
      display: flex;
      align-items: center;
      justify-content: space-between;
      padding: 24px 36px;
      border: 1.5px solid rgba(0, 163, 255, 0.5);
      box-shadow: 0 8px 32px rgba(0, 0, 0, 0.5), inset 0 0 20px rgba(0, 163, 255, 0.15);
      margin-bottom: 16px;
    }
    .preview-left {
      display: flex;
      align-items: center;
      gap: 20px;
      z-index: 2;
    }
    .preview-badge {
      width: 52px;
      height: 52px;
      border-radius: 50%;
      background: rgba(0, 163, 255, 0.15);
      border: 2px solid var(--accent-blue);
      display: flex;
      align-items: center;
      justify-content: center;
      font-size: 24px;
      box-shadow: 0 0 16px var(--accent-glow);
    }
    .preview-badge.youtube {
      background: #ff0000;
      border-color: #ff3333;
      border-radius: 14px;
      color: #fff;
    }
    .preview-texts {
      display: flex;
      flex-direction: column;
      gap: 6px;
    }
    .preview-title {
      font-size: 22px;
      font-weight: 700;
      color: #ffffff;
      text-shadow: 0 2px 10px rgba(0, 0, 0, 0.7);
    }
    .preview-sub {
      font-size: 14px;
      color: #d0e0ff;
      opacity: 0.9;
    }
    .preview-art {
      position: absolute;
      right: 0;
      top: 0;
      height: 100%;
      width: 55%;
      object-fit: cover;
      mask-image: linear-gradient(to right, transparent 0%, black 35%);
      -webkit-mask-image: linear-gradient(to right, transparent 0%, black 35%);
      pointer-events: none;
    }
    /* In composed mode the complete uploaded banner fills the preview. */
    .preview-art.composed {
      width: 100%; height: 100%; object-fit: cover;
      mask-image: none; -webkit-mask-image: none;
    }
    .preview-dots {
      position: absolute;
      bottom: 10px;
      left: 50%;
      transform: translateX(-50%);
      display: flex;
      gap: 6px;
      align-items: center;
    }
    .dot {
      width: 7px;
      height: 7px;
      border-radius: 50%;
      background: rgba(255, 255, 255, 0.3);
    }
    .dot.active {
      width: 22px;
      border-radius: 4px;
      background: var(--accent-blue);
      box-shadow: 0 0 8px var(--accent-glow);
    }
    .form-grid {
      display: grid;
      grid-template-columns: repeat(auto-fit, minmax(min(260px, 100%), 1fr));
      gap: 16px;
      margin-top: 16px;
    }
    .form-group {
      display: flex;
      flex-direction: column;
      gap: 6px;
      min-width: 0;
    }
    .form-group .form-input { min-width: 0; max-width: 100%; }
    .form-group label {
      font-size: 13px;
      font-weight: 600;
      color: var(--text-sub);
    }
    .form-input {
      background: rgba(0, 0, 0, 0.4);
      border: 1px solid rgba(255, 255, 255, 0.12);
      border-radius: 8px;
      padding: 10px 14px;
      color: #fff;
      font-size: 14px;
      outline: none;
      transition: border 0.2s;
    }
    .form-input:focus {
      border-color: var(--accent-blue);
    }
    .card-footer {
      display: flex;
      justify-content: space-between;
      align-items: center;
      margin-top: 20px;
      padding-top: 16px;
      border-top: 1px solid rgba(255, 255, 255, 0.08);
    }
    .order-controls {
      display: flex;
      gap: 8px;
    }
    .toast {
      position: fixed;
      bottom: 24px;
      right: 24px;
      background: #2ed573;
      color: #fff;
      padding: 14px 24px;
      border-radius: 8px;
      font-weight: 600;
      box-shadow: 0 8px 24px rgba(0,0,0,0.5);
      transform: translateY(100px);
      opacity: 0;
      transition: all 0.3s ease;
      z-index: 999;
    }
    .toast.show {
      transform: translateY(0);
      opacity: 1;
    }
    /* Modal Login */
    #login-overlay {
      position: fixed;
      inset: 0;
      background: rgba(10, 13, 20, 0.95);
      backdrop-filter: blur(20px);
      display: flex;
      align-items: center;
      justify-content: center;
      z-index: 1000;
    }
    .login-box {
      background: rgba(18, 25, 40, 0.9);
      border: 1px solid var(--accent-blue);
      border-radius: 20px;
      padding: 40px;
      width: 100%;
      max-width: 400px;
      text-align: center;
      box-shadow: 0 0 30px var(--accent-glow);
    }
  </style>
</head>
<body>

  <header>
    <div class="logo-box">
      <div class="logo-diamond"></div>
      <span>OmniLaunch ThemeShop</span>
      <span style="font-size: 13px; font-weight: 500; color: var(--accent-blue); background: rgba(0,163,255,0.1); padding: 4px 10px; border-radius: 12px; margin-left: 8px;">Banners Dinâmicos</span>
    </div>
    <div style="display: flex; gap: 12px; align-items: center;">
      <button class="btn btn-save" id="save-banners-btn" onclick="saveAllBanners()">💾 Salvar no Servidor</button>
      <button class="btn btn-secondary" onclick="logout()" style="font-size: 13px; padding: 8px 14px;">Sair</button>
    </div>
  </header>

  <div class="container">
    <div class="tabs-bar">
      <button class="tab-btn active" id="tab-icons-btn" onclick="switchTab('icons')">🎨 Aba Ícones</button>
      <button class="tab-btn" id="tab-music-btn" onclick="switchTab('music')">🎵 Aba Músicas (YouTube)</button>
    </div>

    <div class="actions-bar">
      <div>
        <h2 id="current-tab-title">Banners de Ícones</h2>
        <p style="color: var(--text-sub); font-size: 14px; margin-top: 4px;">Gerencie o carrossel exibido acima da grade de ícones.</p>
      </div>
      <button class="btn" onclick="addNewBanner()">+ Adicionar Novo Banner</button>
    </div>

    <div id="banners-list"></div>
  </div>


  <div id="toast" class="toast">Alterações salvas com sucesso!</div>

  <script>
    let appData = { icons: [], music: [] };
    let currentTab = 'icons';
    let catalogRevision = '';
    let pendingUploads = 0;
    let editRevision = 0;
    let saving = false;

    function normalizeLegacyBanner(banner) {
      // The original shipped music asset includes its title and badge.
      if (typeof banner.textInImage !== 'boolean')
        banner.textInImage = banner.id === 'music_banner_01' &&
          banner.imageUrl === 'https://themes.nclabs.dev/banners/music_banner_01.png';
      if (typeof banner.artworkRevision !== 'string') banner.artworkRevision = '';
      return banner;
    }

    async function checkLogin() {
      try {
        const res = await fetch('/api/admin/banners', { cache: 'no-store' });
        if (res.status === 401) {
          // Only a missing session shows the login page; an unavailable catalog
          // must not turn into an endless reload loop against the server.
          window.location.reload();
          return;
        }
        if (!res.ok) {
          setSaveEnabled(false);
          showToast('Catálogo indisponível no servidor. Nenhuma alteração será publicada.');
          return;
        }
        const data = await res.json();
        if (data.banners) {
          appData.icons = (data.banners.icons || []).map(normalizeLegacyBanner);
          appData.music = (data.banners.music || []).map(normalizeLegacyBanner);
          catalogRevision = data.revision || '';
          renderBanners();
        }
      } catch (e) {
        console.error(e);
      }
    }

    function showLogin() {
      window.location.reload();
    }

    async function logout() {
      await fetch('/api/logout', { method: 'POST' });
      window.location.reload();
    }

    function switchTab(tab) {
      currentTab = tab;
      document.getElementById('tab-icons-btn').classList.toggle('active', tab === 'icons');
      document.getElementById('tab-music-btn').classList.toggle('active', tab === 'music');
      document.getElementById('current-tab-title').textContent = tab === 'icons' ? 'Banners de Ícones' : 'Banners de Músicas (YouTube)';
      renderBanners();
    }

    function renderBanners() {
      const list = document.getElementById('banners-list');
      list.innerHTML = '';
      const items = appData[currentTab] || [];

      if (items.length === 0) {
        list.innerHTML = `<div style="text-align: center; padding: 60px; color: var(--text-sub);">Nenhum banner cadastrado para esta aba. Clique em "+ Adicionar Novo Banner" acima!</div>`;
        return;
      }

      items.forEach((banner, idx) => {
        const card = document.createElement('div');
        card.className = 'banner-card';

        const start = /^#[0-9a-f]{6}$/i.test(banner.bgStart) ? banner.bgStart : '#001d4a';
        const end = /^#[0-9a-f]{6}$/i.test(banner.bgEnd) ? banner.bgEnd : '#003882';
        const isYoutube = banner.badge === 'youtube';
        const badgeIcon = isYoutube ? '▶' : (banner.badge === 'music' ? '🎵' : (banner.badge === 'fire' ? '🔥' : '★'));
        const badgeClass = isYoutube ? 'preview-badge youtube' : 'preview-badge';

        card.innerHTML = `
          <div class="banner-preview-box" style="background: linear-gradient(135deg, ${start}, ${end});">
            ${!banner.textInImage ? `<div class="preview-left">
              <div class="${badgeClass}">${badgeIcon}</div>
              <div class="preview-texts">
                <div class="preview-title">${escapeHtml(banner.title)}</div>
                <div class="preview-sub">${escapeHtml(banner.subtitle)}</div>
              </div>
            </div>` : ''}
            ${banner.imageUrl ? `<img src="${escapeHtml(banner.imageUrl)}" class="preview-art ${banner.textInImage ? 'composed' : ''}" alt="Artwork">` : ''}
            <div class="preview-dots">
              <div class="dot active"></div>
              <div class="dot"></div>
              <div class="dot"></div>
              <div class="dot"></div>
            </div>
          </div>

          <div class="form-grid">
            <div class="form-group" style="grid-column: span 2;">
              <label>Composição da imagem</label>
              <select class="form-input" onchange="updateField(${idx}, 'textInImage', this.value === 'composed')">
                <option value="dynamic" ${!banner.textInImage ? 'selected' : ''}>Dinâmica: título, subtítulo, badge e cores do console</option>
                <option value="composed" ${banner.textInImage ? 'selected' : ''}>Completa: imagem já inclui texto e arte</option>
              </select>
            </div>
            <div class="form-group" style="grid-column: span 2;">
              <label>Título Principal</label>
              <input type="text" class="form-input" value="${escapeHtml(banner.title)}" onchange="updateField(${idx}, 'title', this.value)">
            </div>
            <div class="form-group" style="grid-column: span 2;">
              <label>Subtítulo / Descrição</label>
              <input type="text" class="form-input" value="${escapeHtml(banner.subtitle)}" onchange="updateField(${idx}, 'subtitle', this.value)">
            </div>
            <div class="form-group">
              <label>Ícone / Badge</label>
              <select class="form-input" onchange="updateField(${idx}, 'badge', this.value)">
                <option value="star" ${banner.badge === 'star' ? 'selected' : ''}>★ Estrela (Destaque)</option>
                <option value="youtube" ${banner.badge === 'youtube' ? 'selected' : ''}>▶ YouTube (Logo Oficial)</option>
                <option value="music" ${banner.badge === 'music' ? 'selected' : ''}>🎵 Nota Musical</option>
                <option value="fire" ${banner.badge === 'fire' ? 'selected' : ''}>🔥 Em Alta / Novidade</option>
              </select>
            </div>
            <div class="form-group">
              <label>Cor Gradiente (Início / Fim)</label>
              <div style="display: flex; gap: 8px;">
                <input type="color" class="form-input" style="padding: 2px 4px; height: 40px; width: 60px; cursor: pointer;" value="${start}" onchange="updateField(${idx}, 'bgStart', this.value)">
                <input type="color" class="form-input" style="padding: 2px 4px; height: 40px; width: 60px; cursor: pointer;" value="${end}" onchange="updateField(${idx}, 'bgEnd', this.value)">
              </div>
            </div>
            <div class="form-group" style="grid-column: 1 / -1;">
              <label>Imagem de Arte (URL ou Upload)</label>
              <div style="display: flex; gap: 8px; flex-wrap: wrap;">
                <input type="text" class="form-input" style="flex: 1; min-width: 0;" value="${escapeHtml(banner.imageUrl || '')}" onchange="updateField(${idx}, 'imageUrl', this.value)">
                <label class="btn btn-secondary" style="margin: 0; cursor: pointer;">
                  📁 Enviar Imagem
                  <input type="file" style="display: none;" accept="image/*" onchange="uploadImage(${idx}, this)">
                </label>
              </div>
            </div>
          </div>

          <div class="card-footer">
            <div class="order-controls">
              <button class="btn btn-secondary" onclick="moveBanner(${idx}, -1)" ${idx === 0 ? 'disabled' : ''}>▲ Subir</button>
              <button class="btn btn-secondary" onclick="moveBanner(${idx}, 1)" ${idx === items.length - 1 ? 'disabled' : ''}>▼ Descer</button>
              <label style="display: flex; align-items: center; gap: 6px; font-size: 14px; margin-left: 12px; cursor: pointer;">
                <input type="checkbox" ${banner.active ? 'checked' : ''} onchange="updateField(${idx}, 'active', this.checked)">
                Ativo no Console
              </label>
            </div>
            <button class="btn btn-danger" onclick="deleteBanner(${idx})">🗑 Excluir</button>
          </div>
        `;
        list.appendChild(card);
      });
    }

    function updateField(index, field, value) {
      const banner = (appData[currentTab] || [])[index];
      if (banner) {
        banner[field] = value;
        if (field === 'imageUrl') banner.artworkRevision = '';
        editRevision++;
        renderBanners();
      }
    }

    async function uploadImage(index, input) {
      // Retain stable object identity across tab switches/reordering; never use
      // the later currentTab/index to target an asynchronous result.
      const tab = currentTab;
      const banner = appData[tab][index];
      if (saving || !banner || !input.files || input.files.length === 0) return;
      const file = input.files[0];
      const originalUrl = banner.imageUrl || '';
      pendingUploads++;
      setSaveEnabled(false);
      const formData = new FormData();
      formData.append('file', file);
      try {
        const res = await fetch('/api/upload', { method: 'POST', body: formData });
        if (res.status === 401) {
          showLogin();
          return;
        }
        if (!res.ok) throw new Error('upload failed');
        const data = await res.json();
        if (data.url && appData[tab].includes(banner) && (banner.imageUrl || '') === originalUrl) {
          banner.imageUrl = data.url;
          banner.artworkRevision = data.artworkRevision || '';
          editRevision++;
          if (tab === currentTab) renderBanners();
          showToast('Imagem enviada com sucesso!');
        } else if (data.url) {
          showToast('Upload concluído, mas o banner foi removido ou editado.');
        }
      } catch (e) {
        alert('Falha ao enviar imagem');
      } finally {
        pendingUploads--;
        setSaveEnabled(pendingUploads === 0);
      }
    }

    function addNewBanner() {
      const newId = currentTab + '_' + crypto.randomUUID().replace(/-/g, '');
      const newBanner = {
        id: newId,
        title: currentTab === 'icons' ? 'Novo Pacote de Ícones!' : 'Nova Playlist em Destaque!',
        subtitle: 'Confira as novidades disponíveis.',
        badge: currentTab === 'icons' ? 'star' : 'youtube',
        imageUrl: currentTab === 'icons' ? 'https://themes.nclabs.dev/banners/icons_banner_01.png' : 'https://themes.nclabs.dev/banners/music_banner_01.png',
        bgStart: currentTab === 'icons' ? '#001d4a' : '#13032b',
        bgEnd: currentTab === 'icons' ? '#003882' : '#340763',
        order: (appData[currentTab] || []).length + 1,
        active: true,
        textInImage: false,
        artworkRevision: ''
      };
      appData[currentTab].push(newBanner);
      editRevision++;
      renderBanners();
      showToast('Banner adicionado! Clique em Salvar para publicar.');
    }

    function deleteBanner(index) {
      if (!confirm('Deseja realmente remover este banner?')) return;
      appData[currentTab].splice(index, 1);
      editRevision++;
      renderBanners();
      showToast('Banner removido. Lembre-se de salvar.');
    }

    function moveBanner(idx, dir) {
      const items = appData[currentTab];
      const target = idx + dir;
      if (target < 0 || target >= items.length) return;
      const temp = items[idx];
      items[idx] = items[target];
      items[target] = temp;
      editRevision++;
      renderBanners();
    }

    function setSaveEnabled(enabled) {
      document.getElementById('save-banners-btn').disabled = !enabled;
    }

    async function saveAllBanners() {
      if (pendingUploads || saving) {
        alert('Aguarde a operação em andamento antes de salvar.');
        return;
      }
      // A save captures a snapshot. A later edit remains unsaved; it must not
      // be silently overwritten by a late response.
      // Browsers do not always emit change for the focused text input before a
      // programmatic save. Flush it while the card and its index still exist.
      const focused = document.activeElement;
      if (focused && typeof focused.blur === 'function') focused.blur();
      const snapshotRevision = editRevision;
      saving = true;
      setSaveEnabled(false);
      try {
        const res = await fetch('/api/banners', {
          method: 'POST',
          headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify({ banners: appData, revision: catalogRevision })
        });
        if (res.status === 401) {
          showLogin();
          return;
        }
        if (res.status === 409) {
          alert('O catálogo mudou em outra sessão. Recarregue e revise suas alterações.');
        } else if (res.ok) {
          const data = await res.json();
          catalogRevision = data.revision || '';
          showToast(snapshotRevision === editRevision ? 'Catálogo salvo!' : 'Salvo; há novas alterações pendentes.');
        } else {
          alert('Erro ao salvar.');
        }
      } catch (e) {
        alert('Erro de conexão ao salvar.');
      } finally {
        saving = false;
        setSaveEnabled(pendingUploads === 0);
      }
    }

    function showToast(msg) {
      const t = document.getElementById('toast');
      t.textContent = msg;
      t.classList.add('show');
      setTimeout(() => t.classList.remove('show'), 3000);
    }

    function escapeHtml(text) {
      if (!text) return '';
      return text.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
    }

    checkLogin();
  </script>
</body>
</html>
"""

@app.get("/", response_class=HTMLResponse)
@app.head("/")
@app.get("/admin/banners", response_class=HTMLResponse)
@app.head("/admin/banners")
async def dashboard(request: Request):
    if not check_auth(request):
        return HTMLResponse(content=LOGIN_HTML, headers=NO_STORE)
    return HTMLResponse(content=DASHBOARD_HTML, headers=NO_STORE)

if __name__ == "__main__":
    import uvicorn
    uvicorn.run(app, host="127.0.0.1", port=8084)
