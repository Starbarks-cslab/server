import logging
import tkinter as tk
import unittest
from unittest.mock import Mock, patch

from tools.fakedevice.controller import FakeMachine
from tools.fakedevice.fake_device import main
from tools.fakedevice.presentation import FakeDeviceApp


class FakeDeviceTests(unittest.TestCase):
    def test_gui_loads_local_key_when_no_override_is_given(self):
        with patch.dict("os.environ", {}, clear=True), \
                patch("sys.argv", ["fake_device"]), \
                patch("tools.fakedevice.fake_device.DEVICE_KEY_FILE") as key_file, \
                patch("tools.fakedevice.fake_device.tk.Tk") as root, \
                patch("tools.fakedevice.fake_device.FakeDeviceApp") as app:
            key_file.exists.return_value = True
            key_file.read_text.return_value = "local-test-key\n"
            self.assertEqual(main(), 0)
        app.assert_called_once_with(
            root.return_value, "http://localhost:18080/api/v1",
            "virtual-device", "DEMO-ADMIN-CARD", "local-test-key")

    def test_unreadable_local_key_is_reported(self):
        with patch.dict("os.environ", {}, clear=True), \
                patch("sys.argv", ["fake_device"]), \
                patch("tools.fakedevice.fake_device.DEVICE_KEY_FILE") as key_file, \
                patch("tools.fakedevice.fake_device.tk.Tk") as root:
            key_file.exists.return_value = True
            key_file.read_text.side_effect = PermissionError("test permission denied")
            with self.assertLogs("tools.fakedevice.fake_device", level="ERROR"):
                self.assertEqual(main(), 1)
        root.assert_not_called()

    def test_publish_once_defaults_to_separate_virtual_device(self):
        with patch.dict("os.environ", {"DEVICE_KEY": "test-virtual-key"}), \
                patch("sys.argv", ["fake_device", "--publish-once"]), \
                patch("tools.fakedevice.fake_device.RestClient") as client, \
                patch("tools.fakedevice.fake_device.FakeMachine") as machine:
            self.assertEqual(main(), 0)
        client.assert_called_once_with(
            "http://localhost:18080/api/v1", "DEMO-ADMIN-CARD", "test-virtual-key")
        machine.assert_called_once_with(client.return_value, "virtual-device")
        machine.return_value.connect.assert_called_once_with()

    def test_gui_receives_cli_identity_and_credentials(self):
        with patch("sys.argv", ["fake_device", "--device", "other-virtual",
                               "--admin-card", "ADMIN", "--device-key", "test-key"]), \
                patch("tools.fakedevice.fake_device.tk.Tk") as root, \
                patch("tools.fakedevice.fake_device.FakeDeviceApp") as app:
            self.assertEqual(main(), 0)
        app.assert_called_once_with(
            root.return_value, "http://localhost:18080/api/v1", "other-virtual", "ADMIN", "test-key")

    def test_gui_defaults_and_supplied_key(self):
        try:
            root = tk.Tk()
        except tk.TclError as error:
            self.skipTest(f"Tk display unavailable: {error}")
        self.addCleanup(root.destroy)
        root.withdraw()
        with patch.object(FakeDeviceApp, "connect"):
            app = FakeDeviceApp(root, "http://localhost:18080/api/v1", device_key="test-key")
        self.addCleanup(app.executor.shutdown)
        self.addCleanup(logging.getLogger().removeHandler, app.log_handler)
        self.assertEqual(app.fields["device"].get(), "virtual-device")
        self.assertEqual(app.fields["device_key"].get(), "test-key")
        self.assertIn("Virtual Device", root.title())

    def test_publishing_uses_only_virtual_device_and_loaded_modules(self):
        client = Mock()
        client.request.side_effect = [
            {"modules": [{"moduleId": "virtual-module-espresso", "flavorId": "espresso",
                          "unitWeight": 10, "sensorTolerance": 0.5,
                          "lowStockThreshold": 5, "state": "idle"}]},
            {"result": "applied"}, {"result": "applied"},
        ]
        machine = FakeMachine(client, "virtual-device")
        machine.connect()
        calls = client.request.call_args_list
        self.assertEqual(calls[0].args, ("GET", "/realtime/devices/virtual-device/status"))
        self.assertEqual(calls[1].args[1], "/realtime/devices/virtual-device/status")
        self.assertEqual(calls[2].args[1],
                         "/realtime/devices/virtual-device/modules/virtual-module-espresso/status")
        for call in calls[1:]:
            self.assertEqual(call.args[2]["dispenserId"], "virtual-device")
