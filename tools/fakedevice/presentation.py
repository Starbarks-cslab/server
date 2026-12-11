from __future__ import annotations

from concurrent.futures import Future, ThreadPoolExecutor
import logging
import math
from queue import Empty, Queue
import time
import tkinter as tk
from tkinter import messagebox, scrolledtext, ttk
from typing import Callable

from tools.fakedevice.com import ApiError, RestClient
from tools.fakedevice.controller import FakeMachine, FlowRejected
from tools.fakedevice.model import Module

logger = logging.getLogger(__name__)
STATUS_PUBLISHING_TIME = 5


class UiLogHandler(logging.Handler):
    def __init__(self, messages: Queue[str]):
        super().__init__()
        self.messages = messages

    def emit(self, record: logging.LogRecord) -> None:
        self.messages.put(self.format(record))


class FakeDeviceApp:
    def __init__(self, root: tk.Tk, base_url: str, device_id: str = "virtual-device",
                 admin_card: str = "DEMO-ADMIN-CARD", device_key: str = ""):
        self.root = root
        self.machine: FakeMachine | None = None
        self.executor = ThreadPoolExecutor(max_workers=1)
        self.future: Future[str] | None = None
        self.messages: Queue[str] = Queue()
        self.states: Queue[tuple[tuple[Module, ...], int | None, int]] = Queue()
        self.log_handler = UiLogHandler(self.messages)
        logging.getLogger().addHandler(self.log_handler)
        self.closing = False
        self.next_publish = 0.0
        self.interval = STATUS_PUBLISHING_TIME
        root.title("Virtual Device - REST test app")
        root.geometry("980x740")
        root.protocol("WM_DELETE_WINDOW", self.close)

        settings = ttk.LabelFrame(root, text="REST connection (separate virtual device)", padding=10)
        settings.pack(fill="x", padx=10, pady=8)
        self.fields: dict[str, tk.StringVar] = {}
        for index, (key, label, default) in enumerate([
            ("url", "API URL", base_url), ("device", "Device ID", device_id),
            ("device_key", "Machine key", device_key),
            ("admin", "Transport admin card", admin_card),
            ("interval", "Publish interval (s)", str(STATUS_PUBLISHING_TIME)),
            ("card", "User card / NFC keyboard input", "DEMO-USER-CARD"),
            ("invalid", "Invalid-card test input", "INVALID-CARD"),
        ]):
            self.fields[key] = tk.StringVar(value=default)
            row, col = divmod(index, 2)
            ttk.Label(settings, text=label).grid(row=row, column=col * 2, sticky="w", padx=4, pady=3)
            entry = ttk.Entry(settings, textvariable=self.fields[key], width=32,
                              show="*" if key == "device_key" else "")
            entry.grid(row=row, column=col * 2 + 1, sticky="ew", padx=4)
            if key == "card":
                entry.bind("<Return>", lambda _: self.run_flow("budget"))
        self.buttons: list[ttk.Button] = []
        self.button(settings, "Connect / reload configuration", self.connect).grid(row=4, column=0, columnspan=2, pady=8)
        self.button(settings, "Publish now / retry pending", lambda: self.run_flow("publish")).grid(row=4, column=2, columnspan=2)
        self.status = tk.StringVar(value="Not connected")
        ttk.Label(root, textvariable=self.status, wraplength=930).pack(fill="x", padx=14)

        self.table = ttk.Treeview(root, columns=("flavor", "stock", "weight", "state", "fault", "low"),
                                  show="headings", height=5, selectmode="browse")
        for column in self.table["columns"]:
            self.table.heading(column, text=column.title())
            self.table.column(column, width=140)
        self.table.pack(fill="x", padx=10, pady=8)
        self.budget_label = tk.StringVar(value="Budget: unknown (scan card / read budget)")
        ttk.Label(root, textvariable=self.budget_label).pack(anchor="w", padx=14)

        controls = ttk.LabelFrame(root, text="Selected module: controls and automated flows", padding=10)
        controls.pack(fill="x", padx=10, pady=8)
        self.stock = tk.StringVar(value="10")
        self.budget = tk.StringVar(value="10")
        self.quantity = tk.StringVar(value="10")
        for row, (label, variable, button, flow) in enumerate([
            ("Sensor stock (capsules)", self.stock, "Apply stock", "stock"),
            ("User budget (capsules)", self.budget, "Set server budget", "set_budget"),
            ("Refill quantity", self.quantity, "Admin refill", "refill"),
        ]):
            ttk.Label(controls, text=label).grid(row=row, column=0, sticky="w", pady=3)
            ttk.Entry(controls, textvariable=variable, width=12).grid(row=row, column=1, padx=8)
            self.button(controls, button, lambda name=flow: self.run_flow(name)).grid(row=row, column=2, sticky="ew")
        for col, (label, flow) in enumerate([
            ("Successful dispense", "dispense"), ("Invalid card", "invalid"),
            ("Dispense failure / jam", "jam"), ("Admin clear fault", "clear"),
            ("Read budget / scan card", "budget"),
        ]):
            self.button(controls, label, lambda name=flow: self.run_flow(name)).grid(row=3, column=col, padx=3, pady=10)
        ttk.Label(root, text="Stop the server to test unavailability. Dispensing is blocked if REST checks fail. "
                  "Stock controls simulate weight; no MQTT is used.", wraplength=930).pack(fill="x", padx=14)
        self.log = scrolledtext.ScrolledText(root, height=12, state="disabled")
        self.log.pack(fill="both", expand=True, padx=10, pady=8)
        root.after(100, self.poll)
        self.connect()

    def button(self, parent: ttk.LabelFrame, label: str, callback: Callable[[], None]) -> ttk.Button:
        button = ttk.Button(parent, text=label, command=callback)
        self.buttons.append(button)
        return button

    def submit(self, operation: Callable[[], str]) -> None:
        if self.future:
            return
        for button in self.buttons:
            button.configure(state="disabled")
        self.status.set("Running...")
        self.future = self.executor.submit(operation)

    def connect(self) -> None:
        try:
            interval = float(self.fields["interval"].get())
            if not math.isfinite(interval) or interval <= 0:
                raise ValueError("Publish interval must be positive and finite")
            if self.machine and self.machine.pending:
                raise FlowRejected("Retry pending events before changing the connection")
            client = RestClient(self.fields["url"].get(), self.fields["admin"].get(),
                                self.fields["device_key"].get())
            self.machine = FakeMachine(client, self.fields["device"].get())
            self.machine.on_state = lambda modules, budget, pending: self.states.put((modules, budget, pending))
            self.interval = interval
        except ValueError as error:
            messagebox.showerror("Invalid configuration", str(error))
            return
        self.submit(self.machine.connect)

    def run_flow(self, flow: str) -> None:
        machine = self.machine
        if not machine:
            messagebox.showerror("Not connected", "Connect to a registered device first")
            return
        selection = self.table.selection()
        module_id = selection[0] if selection else ""
        card, admin = self.fields["card"].get(), self.fields["admin"].get()
        try:
            if flow in ("stock", "refill", "dispense", "jam", "clear") and not module_id:
                raise ValueError("Select a module first")
            if flow == "stock":
                count = int(self.stock.get())
                operation = lambda: machine.set_stock(module_id, count)
            elif flow == "set_budget":
                count = int(self.budget.get())
                operation = lambda: machine.set_budget(card, count)
            elif flow == "refill":
                count = int(self.quantity.get())
                operation = lambda: machine.refill(module_id, count, admin)
            elif flow in ("dispense", "jam"):
                operation = lambda: machine.dispense(module_id, card, jam=flow == "jam")
            elif flow == "invalid":
                invalid = self.fields["invalid"].get()
                operation = lambda: machine.invalid_card(invalid)
            elif flow == "clear":
                operation = lambda: machine.clear_fault(module_id, admin)
            elif flow == "budget":
                operation = lambda: f"Authenticated; remaining budget: {machine.read_budget(card)}"
            else:
                operation = machine.publish
        except ValueError as error:
            messagebox.showerror("Invalid input", str(error))
            return
        self.submit(operation)

    def render(self, modules: tuple[Module, ...], budget: int | None, pending: int) -> None:
        selected = self.table.selection()
        for module in modules:
            values = (module.flavor_id, module.stock, f"{module.weight:.2f} g", module.state,
                      module.fault or "none", "LOW" if module.stock <= module.low_stock_threshold else "OK")
            if self.table.exists(module.module_id):
                self.table.item(module.module_id, values=values)
            else:
                self.table.insert("", "end", iid=module.module_id, values=values)
        for item in self.table.get_children():
            if item not in {module.module_id for module in modules}:
                self.table.delete(item)
        if not selected and self.table.get_children():
            self.table.selection_set(self.table.get_children()[0])
        self.budget_label.set(f"Last confirmed budget: {budget if budget is not None else 'unknown'}"
                              f" | Pending events: {pending}")

    def poll(self) -> None:
        if self.future and self.future.done():
            try:
                result = self.future.result()
            except (ApiError, FlowRejected, ValueError, KeyError, TypeError) as error:
                result = f"BLOCKED / ERROR: {error}"
                logger.error("%s", result)
            self.status.set(result)
            logger.info("%s", result)
            self.future = None
            if self.machine:
                self.machine.notify()
            for button in self.buttons:
                button.configure(state="normal")
            self.next_publish = time.monotonic() + self.interval
        while True:
            try:
                state = self.states.get_nowait()
            except Empty:
                break
            self.render(*state)
        while True:
            try:
                line = self.messages.get_nowait()
            except Empty:
                break
            self.log.configure(state="normal")
            self.log.insert("end", line + "\n")
            if int(self.log.index("end-1c").split(".")[0]) > 500:
                self.log.delete("1.0", "2.0")
            self.log.see("end")
            self.log.configure(state="disabled")
        if self.closing:
            if self.future:
                self.root.after(100, self.poll)
                return
            if self.machine and self.machine.pending and not messagebox.askyesno(
                    "Undelivered events", "Pending events exist only in memory. Close and lose them?"):
                self.closing = False
            else:
                self.executor.shutdown(wait=False)
                logging.getLogger().removeHandler(self.log_handler)
                self.root.destroy()
                return
        if not self.future and self.machine and time.monotonic() >= self.next_publish:
            self.submit(self.machine.publish)
        self.root.after(100, self.poll)

    def close(self) -> None:
        self.closing = True
        self.status.set("Waiting for active REST operation before closing...")

