from __future__ import annotations

from collections import deque
from dataclasses import replace
from datetime import datetime, timedelta, timezone
import logging
import math
import time
from typing import Callable
from urllib.parse import quote
from uuid import uuid4

from tools.fakedevice.com import ApiError, RestClient
from tools.fakedevice.model import Module

logger = logging.getLogger(__name__)


class FlowRejected(ValueError):
    """A machine-side decision rejected the operation before actuation."""


class FakeMachine:
    def __init__(self, client: RestClient, device_id: str, dispense_seconds: float = 1):
        if not device_id.strip():
            raise ValueError("Device ID must not be empty")
        self.client = client
        self.device_id = device_id
        self.path = f"/realtime/devices/{quote(device_id, safe='')}"
        self.dispense_seconds = dispense_seconds
        self.modules: dict[str, Module] = {}
        self.pending: deque[dict] = deque()
        self.budget: int | None = None
        self.current_card: str | None = None
        self.last_timestamp = datetime.min.replace(tzinfo=timezone.utc)
        self.on_state: Callable[[tuple[Module, ...], int | None, int], None] | None = None

    def notify(self) -> None:
        if self.on_state:
            self.on_state(tuple(replace(module) for module in self.modules.values()),
                          self.budget, len(self.pending))

    def post(self, path: str, body: dict, allowed: tuple[str, ...]) -> None:
        result = self.client.request("POST", path, body)
        if result.get("result") not in allowed:
            raise ApiError(f"POST {path}: unexpected result {result.get('result')!r}; not acknowledged")

    def timestamp(self) -> str:
        # SQLite compares observations at millisecond resolution.
        now = datetime.now(timezone.utc)
        self.last_timestamp = max(now, self.last_timestamp + timedelta(milliseconds=2))
        return self.last_timestamp.isoformat(timespec="milliseconds").replace("+00:00", "Z")

    def connect(self) -> str:
        if self.pending:
            raise FlowRejected("Deliver pending events before reloading configuration")
        snapshot = self.client.request("GET", self.path + "/status")
        modules: dict[str, Module] = {}
        for item in snapshot["modules"]:
            unit_weight, tolerance = float(item["unitWeight"]), float(item["sensorTolerance"])
            if not math.isfinite(unit_weight) or unit_weight <= 0 or not math.isfinite(tolerance) or tolerance < 0:
                raise ApiError("Server returned invalid module calibration")
            module = Module(item["moduleId"], item["flavorId"], unit_weight, tolerance,
                            item["lowStockThreshold"], float(item.get("weightGrams", 0)),
                            "fault" if item["state"] == "fault" else "idle", item.get("fault"))
            modules[module.module_id] = module
        if not modules:
            raise ApiError("Device has no registered modules; provision them before testing")
        self.modules = modules
        return self.publish()

    def send_status(self) -> None:
        self.notify()
        fault = next((module.fault for module in self.modules.values() if module.fault), "none")
        self.post(self.path + "/status", {
            "dispenserId": self.device_id, "timestamp": self.timestamp(),
            "connection": "primary", "fault": fault,
        }, ("applied",))
        for module in self.modules.values():
            body = {
                "dispenserId": self.device_id, "moduleId": module.module_id,
                "timestamp": self.timestamp(), "flavorId": module.flavor_id,
                "weightGrams": module.weight, "state": module.state,
            }
            if module.fault:
                body["fault"] = module.fault
            self.post(self.path + f"/modules/{quote(module.module_id, safe='')}/status", body, ("applied",))

    def publish(self) -> str:
        if not self.modules:
            return self.connect()
        while self.pending:
            self.post(self.path + "/events", self.pending[0], ("applied", "duplicate"))
            self.pending.popleft()
        self.send_status()
        return "Status published; server reachable"

    def event(self, module: Module, kind: str, quantity: int, card: str | None = None) -> None:
        body = {
            "eventId": str(uuid4()), "dispenserId": self.device_id,
            "moduleId": module.module_id, "timestamp": self.timestamp(),
            "kind": kind, "flavorId": module.flavor_id, "quantity": quantity,
        }
        if card is not None:
            body["cardIdentifier"] = card
        if module.fault:
            body["fault"] = module.fault
        self.pending.append(body)
        self.notify()
        logger.info("Queued %s event %s (quantity %s)", kind, body["eventId"], quantity)

    def read_budget(self, card: str) -> int:
        self.budget = None
        self.current_card = None
        self.notify()
        data = self.client.request("GET", "/users/me/budget", card=card)
        remaining = data.get("remainingCapsules")
        if type(remaining) is not int or remaining < 0:
            raise ApiError("Server returned an invalid capsule budget")
        self.budget, self.current_card = remaining, card
        self.notify()
        return remaining

    def invalid_card(self, card: str) -> str:
        try:
            self.read_budget(card)
        except ApiError as error:
            if error.status == 401:
                return "PASS: invalid card rejected; no capsule dispensed"
            raise
        raise FlowRejected("FAIL: test card was accepted by the server")

    def dispense(self, module_id: str, card: str, jam: bool = False) -> str:
        self.publish()
        if self.read_budget(card) < 1:
            raise FlowRejected("Budget exhausted; servo not actuated")
        module = self.modules[module_id]
        if any(value.fault for value in self.modules.values()):
            raise FlowRejected("Machine disabled by a fault; clear it before dispensing")
        if module.stock < 1:
            raise FlowRejected("Empty stock; servo not actuated")
        module.state = "dispensing"
        try:
            self.send_status()
        except ApiError:
            module.state = "idle"
            raise
        logger.info("Simulated servo actuation for %s", module.flavor_id)
        time.sleep(self.dispense_seconds)
        if jam:
            module.state, module.fault = "fault", "servo_jam"
            self.event(module, "dispenseFailed", 0, card)
        else:
            module.weight = max(0, module.weight - module.unit_weight)
            module.state = "idle"
            self.event(module, "dispenseSucceeded", 1, card)
        self.publish()
        self.read_budget(card)
        return ("Jam detected; machine disabled, admin warning raised; user not charged"
                if jam else "Dispense succeeded; one capsule delivered and charged")

    def set_stock(self, module_id: str, count: int) -> str:
        self.modules[module_id].set_stock(count)
        self.publish()
        return "Simulated sensor stock updated (not a refill event)"

    def set_budget(self, card: str, count: int) -> str:
        if count < 0:
            raise ValueError("Budget must be nonnegative")
        self.publish()
        users = self.client.request("GET", "/users")["items"]
        user = next((item for item in users if item["cardIdentifier"] == card), None)
        if user is None:
            raise FlowRejected("Card is not registered")
        self.client.request("PUT", f"/users/{quote(user['userId'], safe='')}/budget",
                            {"capsuleBudget": count})
        self.read_budget(card)
        return "User budget updated on server"

    def refill(self, module_id: str, quantity: int, admin_card: str) -> str:
        if quantity < 1:
            raise ValueError("Refill quantity must be positive")
        self.client.request("GET", "/users", card=admin_card)
        self.publish()
        module = self.modules[module_id]
        module.set_stock(module.stock + quantity)
        self.event(module, "refillConfirmed", quantity)
        self.publish()
        return "Admin refill confirmed; new measured weight published"

    def clear_fault(self, module_id: str, admin_card: str) -> str:
        self.client.request("GET", "/users", card=admin_card)
        self.publish()
        module = self.modules[module_id]
        if not module.fault:
            raise FlowRejected("Selected module has no fault")
        self.event(module, "faultCleared", 0)
        module.fault, module.state = None, "idle"
        self.publish()
        return "Fault cleared after simulated admin inspection"
