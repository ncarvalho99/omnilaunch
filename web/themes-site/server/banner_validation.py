"""Pure validation for the public banner catalog and uploaded artwork.

No HTTP framework, filesystem, credentials or mutable process state. Used by
banners_service and isolated host tests. Never trust a client-supplied path.
"""
import hashlib
import io
import re
import warnings
from urllib.parse import urlsplit

from PIL import Image, UnidentifiedImageError

# Must equal themeshop::banners::kMaxImageBytes / kMaxArtworkBytes in the client
# (BannerCatalog.hpp); the client pins up to four catalogs, 4 x 6 MiB, inside
# its 48 MiB preview cache without ever evicting a protected banner.
MAX_IMAGE_BYTES = 4 * 1024 * 1024
MAX_ACTIVE_ARTWORK_BYTES = 6 * 1024 * 1024
# Match nxui::image::kMaxPixels; larger images cannot decode on the console.
MAX_IMAGE_PIXELS = 3840 * 2160
MAX_IMAGE_SIDE = 4096
MAX_ITEMS_PER_TAB = 24
MAX_CATALOG_BYTES = 256 * 1024
ID_PATTERN = re.compile(r"^[A-Za-z0-9_-]{1,80}$", re.ASCII)
COLOR_PATTERN = re.compile(r"^#[0-9a-fA-F]{6}$", re.ASCII)
NAME_PATTERN = re.compile(r"^[A-Za-z0-9_-][A-Za-z0-9_.-]{0,220}$", re.ASCII)
CONTENT_NAME_PATTERN = re.compile(r"^banner_([0-9a-fA-F]{64})\.(?:png|jpg)$", re.ASCII)
BADGES = frozenset(("star", "youtube", "music", "fire"))
CATEGORIES = ("icons", "music")
IMAGE_FORMATS = {"PNG": ".png", "JPEG": ".jpg"}


def approved_image_url(value):
    if not isinstance(value, str) or len(value) > 512:
        return False
    prefix_themes = "https://themes.nclabs.dev/banners/"
    prefix_banners = "https://banners.nclabs.dev/banners/"
    if value.startswith(prefix_themes):
        name = value[len(prefix_themes):]
        expected_host = "themes.nclabs.dev"
    elif value.startswith(prefix_banners):
        name = value[len(prefix_banners):]
        expected_host = "banners.nclabs.dev"
    else:
        return False
    if not NAME_PATTERN.fullmatch(name) or ".." in name:
        return False
    parts = urlsplit(value)
    return (parts.scheme == "https" and parts.netloc == expected_host and
            not parts.query and not parts.fragment and parts.path == "/banners/" + name)


def content_digest_from_url(value):
    """Return the lower-case sha256 hex of `banner_<64 hex>.<png|jpg>` URLs, else None."""
    if not approved_image_url(value):
        return None
    name = value.rsplit("/", 1)[-1]
    match = CONTENT_NAME_PATTERN.fullmatch(name)
    return match.group(1).lower() if match else None


def validate_items(banners):
    """Return a normalized copy or raise ValueError, leaving input untouched.

    A valid empty category is deliberately permitted. The service publishes
    only after the entire object passes; a malformed update cannot clear a
    previously valid catalog. Extra fields are rejected to prevent silent loss.
    """
    if not isinstance(banners, dict) or set(banners) != set(CATEGORIES):
        raise ValueError("icons and music categories are required")
    allowed = {"id", "title", "subtitle", "badge", "imageUrl", "bgStart",
               "bgEnd", "order", "active", "textInImage", "artworkRevision"}
    ids = set()
    result = {}
    for tab in CATEGORIES:
        items = banners[tab]
        if not isinstance(items, list) or len(items) > MAX_ITEMS_PER_TAB:
            raise ValueError("invalid category size")
        clean = []
        for index, item in enumerate(items):
            if not isinstance(item, dict) or set(item) - allowed:
                raise ValueError("invalid item fields")
            ident = item.get("id")
            title = item.get("title")
            subtitle = item.get("subtitle", "")
            badge = item.get("badge", "star")
            image_url = item.get("imageUrl", "")
            start = item.get("bgStart", "#001d4a")
            end = item.get("bgEnd", "#003882")
            order = item.get("order", index + 1)
            active = item.get("active", True)
            composed = item.get("textInImage", ident == "music_banner_01" and
                                (image_url == "https://themes.nclabs.dev/banners/music_banner_01.png" or
                                 image_url == "https://banners.nclabs.dev/banners/music_banner_01.png"))
            revision = item.get("artworkRevision", "")
            digest = content_digest_from_url(image_url) if isinstance(image_url, str) else None
            if digest is not None:
                # A content-addressed URL fixes its own revision. An explicit,
                # different revision would let changed bytes hide under an old
                # cache key on the console, so it is refused.
                if revision and revision != "sha256:" + digest:
                    raise ValueError("artwork revision does not match its content address")
                revision = "sha256:" + digest
            if (not isinstance(ident, str) or not ID_PATTERN.fullmatch(ident) or ident in ids or
                not isinstance(title, str) or not title or len(title.encode("utf-8")) > 200 or
                not isinstance(subtitle, str) or len(subtitle.encode("utf-8")) > 400 or
                not isinstance(badge, str) or badge not in BADGES or
                not isinstance(image_url, str) or (image_url and not approved_image_url(image_url)) or
                not isinstance(start, str) or not COLOR_PATTERN.fullmatch(start) or
                not isinstance(end, str) or not COLOR_PATTERN.fullmatch(end) or
                type(order) is not int or not 0 <= order <= 10000 or
                type(active) is not bool or type(composed) is not bool or
                not isinstance(revision, str) or len(revision.encode("utf-8")) > 128):
                raise ValueError("invalid banner item")
            ids.add(ident)
            clean.append({"id": ident, "title": title, "subtitle": subtitle,
                          "badge": badge, "imageUrl": image_url,
                          "bgStart": start, "bgEnd": end, "order": index + 1,
                          "active": active, "textInImage": composed,
                          "artworkRevision": revision})
        result[tab] = clean
    return result


def validate_image(data):
    """Validate full PNG/JPEG bytes and return immutable content identity.

    Verify container integrity and force pixel decode. Image.MAX_IMAGE_PIXELS is
    not modified globally; explicit side/pixel caps apply before load. Animated
    files and other formats are refused so the console decoder sees only a
    single, known image. The filename extension is never trusted.
    """
    if not isinstance(data, bytes) or not 0 < len(data) <= MAX_IMAGE_BYTES:
        raise ValueError("image size")
    try:
        with warnings.catch_warnings():
            warnings.simplefilter("error", Image.DecompressionBombWarning)
            with Image.open(io.BytesIO(data)) as image:
                fmt, (width, height) = image.format, image.size
                if (fmt not in IMAGE_FORMATS or width < 1 or height < 1 or
                    width > MAX_IMAGE_SIDE or height > MAX_IMAGE_SIDE or
                    width * height > MAX_IMAGE_PIXELS or getattr(image, "n_frames", 1) != 1):
                    raise ValueError("unsupported image")
                image.verify()
            with Image.open(io.BytesIO(data)) as image:
                image.load()  # detect truncated or otherwise undecodable pixel data
    except (UnidentifiedImageError, OSError, SyntaxError, Image.DecompressionBombError,
            Image.DecompressionBombWarning) as exc:
        raise ValueError("invalid image") from exc
    digest = hashlib.sha256(data).hexdigest()
    return digest, IMAGE_FORMATS[fmt], width, height
