"""Compare lossless PNG fixtures across encoder versions, keeping strict release checks."""
import io
import os

from PIL import Image


def assert_fixture_equal(case, actual, expected, name):
    if actual == expected:
        return
    if os.environ.get("SBSBENCH_STRICT_PNG_BYTES") == "1" or not (
            actual.startswith(b"\x89PNG") and expected.startswith(b"\x89PNG")):
        case.assertEqual(actual, expected, name)
        return
    with Image.open(io.BytesIO(actual)) as a, Image.open(io.BytesIO(expected)) as b:
        a.load()
        b.load()
        case.assertEqual((a.mode, a.size, a.info), (b.mode, b.size, b.info), name)
        case.assertEqual(a.getpalette(), b.getpalette(), name)
        case.assertTrue(a.tobytes() == b.tobytes(), f"Decoded pixels differ in {name}")
