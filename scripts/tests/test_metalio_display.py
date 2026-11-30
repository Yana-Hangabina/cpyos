"""Exercise the actual reader cadence against the actual SDK panel driver."""
import importlib.util
import pathlib
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
RUNNER = ROOT / "freeink-sdk/libs/display/FreeInkDisplay/test/host/test_ssd1677.py"
spec = importlib.util.spec_from_file_location("ssd1677_trace", RUNNER)
trace = importlib.util.module_from_spec(spec)
spec.loader.exec_module(trace)


class MetalioDisplayTest(unittest.TestCase):
    # ReaderRefresh.h pulls in <Logging.h> for one LOG_INF. The trace only needs the
    # macro, so give it the same no-op double the other host seams use instead of
    # dragging Arduino's HardwareSerial into a host build.
    INCLUDES = (ROOT / "test/metalio_refresh/stubs", ROOT / "lib/hal",
                ROOT / "src/activities/reader")

    def run_reader_trace(self, defines=()):
        with tempfile.TemporaryDirectory() as directory:
            pathlib.Path(directory, "Logging.h").write_text(
                "#pragma once\n"
                "#define LOG_DBG(origin, format, ...)\n"
                "#define LOG_INF(origin, format, ...)\n"
                "#define LOG_ERR(origin, format, ...)\n")
            trace.run_trace(ROOT / "test/metalio_refresh/test_reader_refresh.cpp",
                            self.INCLUDES + (pathlib.Path(directory),), defines=defines)

    def test_driver_and_reader_sequences(self):
        self.run_reader_trace()

    def test_transition_reader_sequences(self):
        self.run_reader_trace(defines=("FREEINK_SSD1677_READER_TRANSITIONS=1",))


if __name__ == "__main__":
    unittest.main()
