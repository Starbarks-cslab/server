from __future__ import annotations

import argparse
import logging
import os
from pathlib import Path
import tkinter as tk

from tools.fakedevice.com import ApiError, RestClient
from tools.fakedevice.controller import FakeMachine
from tools.fakedevice.presentation import FakeDeviceApp

logger = logging.getLogger(__name__)
DEVICE_KEY_FILE = Path(__file__).with_name(".device-key")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", default="http://localhost:18080/api/v1")
    parser.add_argument("--publish-once", action="store_true", help="Publish loaded device state without opening Tk")
    parser.add_argument("--device", default="virtual-device", help="Registered device ID")
    parser.add_argument("--admin-card", default="DEMO-ADMIN-CARD", help="Admin card")
    parser.add_argument("--device-key", default=os.environ.get("DEVICE_KEY", ""),
                        help="Machine key (defaults to DEVICE_KEY or local .device-key file)")
    args = parser.parse_args()
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(message)s")
    if not args.device_key and DEVICE_KEY_FILE.exists():
        try:
            args.device_key = DEVICE_KEY_FILE.read_text(encoding="utf-8").strip()
        except (OSError, UnicodeError) as error:
            logger.error("Cannot read local machine key: %s", error)
            return 1
        if not args.device_key:
            logger.error("Local machine key file is empty")
            return 1
    if args.publish_once:
        try:
            logger.info("%s", FakeMachine(
                RestClient(args.url, args.admin_card, args.device_key), args.device).connect())
        except (ApiError, ValueError, KeyError, TypeError) as error:
            logger.error("%s", error)
            return 1
        return 0
    try:
        root = tk.Tk()
    except tk.TclError as error:
        logger.error("Cannot open Tk UI: %s. Use a graphical desktop/WSLg or --publish-once.", error)
        return 1
    FakeDeviceApp(root, args.url, args.device, args.admin_card, args.device_key)
    root.mainloop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
