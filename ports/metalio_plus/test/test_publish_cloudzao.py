"""Host regression for the CloudZao market upload contract.

The market serves one file per version to two different readers: the browser
burner (writes from 0x0 and only recognises a factory image) and the device OTA
(strips 0x10000 and validates the app). These tests pin the discriminator and
the refusal that keeps an app-only image from being published again.
"""
from __future__ import annotations

import contextlib
import importlib.util
import io
import json
import pathlib
import sys
import struct
import tempfile
import unittest
from unittest import mock

PORT_DIR = pathlib.Path(__file__).resolve().parents[1]
SCRIPTS = PORT_DIR / "scripts"


def load_script(name: str, filename: str):
    spec = importlib.util.spec_from_file_location(name, SCRIPTS / filename)
    module = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


publish = load_script("publish_cloudzao", "publish_cloudzao_plus.py")


def make_app(version: str = "0.8.9-e4p", project: str = "cpyos_metalio_plus",
             size: int = 0x2000) -> bytes:
    data = bytearray(b"\x00" * size)
    data[0] = 0xE9
    struct.pack_into("<I", data, 0x20, 0xABCD5432)
    data[0x30:0x30 + len(version)] = version.encode("ascii")
    data[0x50:0x50 + len(project)] = project.encode("ascii")
    return bytes(data)


def make_factory(app: bytes) -> bytes:
    image = bytearray(b"\xff" * (0x10000 + len(app)))
    image[0x2000] = 0xE9
    image[0x8000:0x8002] = b"\xaa\x50"
    image[0x10000:] = app
    return bytes(image)


class MarketImageTest(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.tmp.name)

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def write(self, name: str, data: bytes) -> pathlib.Path:
        path = self.root / name
        path.write_bytes(data)
        return path

    def test_flat_app_is_recognised(self) -> None:
        image = publish.load_image(self.write("app.bin", make_app()), "0.8.9-e4p")
        self.assertEqual(image.kind, "app")
        self.assertEqual(image.app_offset, 0)
        self.assertEqual(image.app_size, 0x2000)

    def test_factory_image_is_recognised(self) -> None:
        image = publish.load_image(self.write("factory.bin", make_factory(make_app())), "0.8.9-e4p")
        self.assertEqual(image.kind, "factory")
        self.assertEqual(image.app_offset, 0x10000)
        self.assertEqual(image.app_size, 0x2000)

    def test_factory_without_table_is_refused(self) -> None:
        broken = bytearray(make_factory(make_app()))
        broken[0x8000:0x8002] = b"\xff\xff"
        with self.assertRaises(SystemExit):
            publish.load_image(self.write("broken.bin", bytes(broken)), "0.8.9-e4p")

    def test_version_mismatch_is_refused(self) -> None:
        with self.assertRaises(SystemExit):
            publish.load_image(self.write("app.bin", make_app()), "9.9.9")

    def test_app_only_publish_needs_the_explicit_override(self) -> None:
        image = publish.load_image(self.write("app.bin", make_app()), "0.8.9-e4p")
        with self.assertRaises(SystemExit):
            publish.validate_market_image(image, 0x10000, allow_app_only=False)
        publish.validate_market_image(image, 0x10000, allow_app_only=True)

    def test_factory_must_start_at_zero(self) -> None:
        image = publish.load_image(self.write("factory.bin", make_factory(make_app())), "0.8.9-e4p")
        publish.validate_market_image(image, 0, allow_app_only=False)
        with self.assertRaises(SystemExit):
            publish.validate_market_image(image, 0x10000, allow_app_only=False)

    def test_main_uploads_the_factory_at_zero(self) -> None:
        factory = self.write("factory.bin", make_factory(make_app()))
        captured = {}

        def fake_upload(token, url, fields, path, method="POST"):
            captured.update(token=token, url=url, fields=fields, path=path)
            return {"id": "v1"}

        argv = ["publish", "--firmware", str(factory), "--version", "0.8.9-e4p",
                "--skip-enable-ota"]
        mine = [{"id": "fid", "firmwareName": "脆皮鸭CPYOS", "hardwareModelId": "44"}]
        with mock.patch.object(publish, "access_token", return_value="t"), \
             mock.patch.object(publish, "list_mine", return_value=mine), \
             mock.patch.object(publish, "upload", side_effect=fake_upload), \
             mock.patch.object(sys, "argv", argv), contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(publish.main(), 0)
        self.assertTrue(captured["url"].endswith("/api/firmwares/community/fid/versions"))
        self.assertEqual(captured["fields"]["flashStartAddress"], "0x0")
        self.assertEqual(captured["fields"]["version"], "0.8.9-e4p")
        self.assertEqual(captured["fields"]["versionStatus"], "latest")
        self.assertEqual(captured["path"], factory)

    def test_market_descriptor_must_describe_a_factory_image(self) -> None:
        factory = self.write("factory.bin", make_factory(make_app()))
        image = publish.load_image(factory, "0.8.9-e4p")
        descriptor = {
            "schemaVersion": 1, "product": "cpyos", "boardId": "plus", "chipId": 32,
            "layoutKey": "a" * 64, "appVersion": "0.8.9-e4p", "artifactKind": "ota-app",
            "capabilities": [], "dependencies": [], "sha256": image.sha256,
            "size": len(image.data), "primaryArtifact": factory.name,
        }
        wrong_kind = self.write("descriptor.json", json.dumps(descriptor).encode())
        with self.assertRaises(SystemExit):
            publish.validate_descriptor_for_image(image, wrong_kind)
        descriptor["artifactKind"] = "factory"
        descriptor["boardId"] = "readpico"
        wrong_board = self.write("descriptor-board.json", json.dumps(descriptor).encode())
        with self.assertRaises(SystemExit):
            publish.validate_descriptor_for_image(image, wrong_board)

    def test_main_refuses_an_app_only_upload(self) -> None:
        app = self.write("app.bin", make_app())
        argv = ["publish", "--firmware", str(app), "--version", "0.8.9-e4p", "--skip-enable-ota"]
        with mock.patch.object(sys, "argv", argv), contextlib.redirect_stdout(io.StringIO()), \
             self.assertRaises(SystemExit):
            publish.main()


if __name__ == "__main__":
    unittest.main()