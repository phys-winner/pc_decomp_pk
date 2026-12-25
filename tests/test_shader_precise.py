"""Mali's GLES compiler rejects 'precise' on a function's return type (S0042)."""
from pathlib import Path
import re

import pytest

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / "android/render/shaders"
LIBRARY = ROOT / "build/shaders/pkr_shaderlib.bin"
RETURN_TYPE = (r"^[ \t]*(?:PKR_PRECISE|precise)\s+(?:(?:highp|mediump|lowp)\s+)?"
               r"\w+\s+\w+\s*\(")


def test_no_precise_return_type():
    files = sorted(SHADERS.glob("*.vert")) + sorted(SHADERS.glob("*.frag"))
    assert files
    bad = [f"{p.name}: {m.group(0)}" for p in files
           for m in re.finditer(RETURN_TYPE, p.read_text(encoding="utf-8"), re.M)]
    assert not bad, bad


def test_no_precise_return_type_in_translated_shaders():
    if not LIBRARY.is_file():
        pytest.skip("shader library not built")
    text = LIBRARY.read_bytes().decode("latin-1")
    assert "float pkr_dot(vec4 a, vec4 b)" in text
    bad = re.findall(RETURN_TYPE, text, re.M)
    assert not bad, (len(bad), bad[:4])
