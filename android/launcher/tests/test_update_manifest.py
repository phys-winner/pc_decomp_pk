"""Keep update certificates readable across Android build-tools versions."""
import importlib.util
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

import pytest

spec = importlib.util.spec_from_file_location("update_manifest", Path(__file__).parents[1] / "tools/update_manifest.py")
manifest = importlib.util.module_from_spec(spec)
spec.loader.exec_module(manifest)


@pytest.mark.parametrize("prefix", ["Signer #1", "V3.0 Signer:", "V2 Signer:"])
def test_apk_signer_formats(prefix):
    digest = "b" * 64
    badging = SimpleNamespace(returncode=0, stdout="package: name='org.painkiller.port' versionCode='2' versionName='0.2-dev'\nsdkVersion:'26'\nnative-code: 'arm64-v8a'", stderr="")
    signature = SimpleNamespace(returncode=0, stdout=f"{prefix} certificate SHA-256 digest: {digest}\n", stderr="")
    with patch.object(manifest, "tool", side_effect=lambda tools, name: name), patch.object(manifest, "run", side_effect=[badging, signature]):
        facts = manifest.apk_facts("release.apk", Path("tools"))
    assert facts["signer"] == digest
    assert facts["versionCode"] == 2


def test_missing_certificate_fails_publication():
    badging = SimpleNamespace(returncode=0, stdout="package: name='org.painkiller.port' versionCode='2' versionName='0.2-dev'", stderr="")
    signature = SimpleNamespace(returncode=0, stdout="Unrecognized output", stderr="")
    with patch.object(manifest, "tool", side_effect=lambda tools, name: name), patch.object(manifest, "run", side_effect=[badging, signature]):
        with pytest.raises(ValueError, match="could not verify and identify"):
            manifest.apk_facts("release.apk", Path("tools"))


@pytest.mark.parametrize("listed_ids,latest_id,expected", [([1], 2, [2, 1]), ([2, 1], 2, [2, 1])])
def test_latest_release_survives_stale_listing(listed_ids, latest_id, expected):
    import io
    import json
    responses = [io.BytesIO(json.dumps([{"id": i} for i in listed_ids]).encode()),
                 io.BytesIO(json.dumps({"id": latest_id}).encode())]
    with patch.object(manifest.urllib.request, "urlopen", side_effect=responses):
        found = manifest.releases("owner/repo", None)
    assert [release["id"] for release in found] == expected


def test_releases_without_latest():
    import io
    import urllib.error
    missing = urllib.error.HTTPError("https://api.github.com/latest", 404, "Not Found", {}, None)
    with patch.object(manifest.urllib.request, "urlopen", side_effect=[io.BytesIO(b"[]"), missing]):
        assert manifest.releases("owner/repo", None) == []
