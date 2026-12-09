from __future__ import annotations

import logging
from urllib.parse import urlsplit

import requests

logger = logging.getLogger(__name__)


class ApiError(RuntimeError):
    def __init__(self, message: str, status: int | None = None):
        super().__init__(message)
        self.status = status


class RestClient:
    def __init__(self, base_url: str, admin_card: str, device_key: str = "", timeout: float = 3):
        parsed = urlsplit(base_url)
        if parsed.scheme not in ("http", "https") or not parsed.netloc or parsed.query or parsed.fragment:
            raise ValueError("Server URL must be an HTTP(S) API base URL without query/fragment")
        self.base_url = base_url.rstrip("/")
        self.admin_card = admin_card
        self.device_key = device_key
        self.timeout = timeout

    def request(self, method: str, path: str, body: dict | None = None,
                card: str | None = None) -> dict:
        try:
            headers = {"Accept": "application/json"}
            if not path.startswith("/realtime/devices/"):
                headers["X-Card-Identifier"] = self.admin_card if card is None else card
            if self.device_key:
                headers["X-Device-Key"] = self.device_key
            response = requests.request(
                method, self.base_url + path,
                headers=headers,
                json=body, timeout=self.timeout,
            )
        except requests.RequestException as error:
            raise ApiError(f"{method} {path}: server unreachable ({error})") from error
        logger.info("%s %s -> %s", method, path, response.status_code)
        if not response.ok:
            raise ApiError(f"{method} {path}: HTTP {response.status_code}: {response.text[:300]}",
                           response.status_code)
        try:
            result = response.json()
        except requests.exceptions.JSONDecodeError as error:
            raise ApiError(f"{method} {path}: invalid JSON response") from error
        if not isinstance(result, dict):
            raise ApiError(f"{method} {path}: expected a JSON object")
        return result
