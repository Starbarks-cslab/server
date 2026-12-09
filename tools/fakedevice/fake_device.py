from __future__ import annotations

import argparse
import logging
import os
import tkinter as tk

from tools.fakedevice.com import ApiError, RestClient
from tools.fakedevice.controller import FakeMachine
from tools.fakedevice.presentation import FakeDeviceApp

logger = logging.getLogger(__name__)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", default="http://localhost:18080/api/v1")
    parser.add_argument("--publish-once", action="store_true", help="Publish loaded device state without opening Tk")
    parser.add_argument("--device", default="demo-dispenser", help="Device ID for --publish-once")
    parser.add_argument("--admin-card", default="DEMO-ADMIN-CARD", help="Admin card for --publish-once")
    parser.add_argument("--device-key", default=os.environ.get("DEVICE_KEY", ""),
                        help="Registered machine key (or set DEVICE_KEY)")
    args = parser.parse_args()
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(message)s")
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
    FakeDeviceApp(root, args.url)
    root.mainloop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
