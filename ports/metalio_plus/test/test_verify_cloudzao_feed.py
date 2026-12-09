"""Host regression for the CloudZao feed verifier's image classification.

The verifier itself talks to the public partner API; this suite covers the part
that decides whether the served bytes are the factory image the market should
carry or a flat app image that only updates an already-installed device.
"""
from __future__ import annotations

import importlib.util
import pathlib
import struct
import sys
import unittest

PORT_DIR = pathlib.Path(__file__).resolve().parents[1]
SCRIPTS = PORT_DIR / "scripts"


def load_script(name: str, filename: str):
    spec = importlib.util.spec_from_file_location(name, SCRIPTS / filename)
    module = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


feed = load_script("verify_cloudzao_feed", "verify_cloudzao_feed.py")


def make_app(version: str = "0.8.9-e4p", project: str = "cpyos_metalio_plus",
             size: int = 0x1000) -> bytes:
    data = bytearray(b"\0" * size)
    data[0] = 0xE9
    struct.pack_into("<I", data, 0x20, 0xABCD5432)
    data[0x30:0x30 + len(version)] = version.encode()
    data[0x50:0x50 + len(project)] = project.encode()
    return bytes(data)


def make_factory(app: bytes) -> bytes:
    image = bytearray(b"\xff" * (0x10000 + len(app)))
    image[0x2000] = 0xE9
    image[0x8000:0x8002] = b"\xaa\x50"
    image[0x10000:] = app
    return bytes(image)


class FeedClassificationTest(unittest.TestCase):
    def test_flat_app(self) -> None:
        app = make_app()
        self.assertEqual(feed.classify(app, len(app)), ("app", 0))
        feed.describe(app, 0, "0.8.9-e4p")

    def test_factory(self) -> None:
        app = make_app()
        image = make_factory(app)
        self.assertEqual(feed.classify(image, len(image)), ("factory", 0x10000))
        feed.describe(image, 0x10000, "0.8.9-e4p")

    def test_factory_without_table_is_refused(self) -> None:
        image = bytearray(make_factory(make_app()))
        image[0x8000:0x8002] = b"\xff\xff"
        with self.assertRaises(SystemExit):
            feed.classify(bytes(image), len(image))

    def test_wrong_version_is_refused(self) -> None:
        app = make_app()
        with self.assertRaises(SystemExit):
            feed.describe(app, 0, "9.9.9")

    def test_garbage_is_refused(self) -> None:
        with self.assertRaises(SystemExit):
            feed.classify(b"\xff" * 0x3000, 0x3000)


if __name__ == "__main__":
    unittest.main()