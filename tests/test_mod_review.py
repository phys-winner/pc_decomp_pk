"""Regression fixtures added separately from the external acceptance suite."""
from pathlib import Path
import subprocess
import tempfile

from test_upgrade_migration import toolchain

ROOT = Path(__file__).resolve().parents[1]


def test_additional_script_formats():
    with tempfile.TemporaryDirectory(prefix="pk-review-java-") as temp:
        subprocess.run([toolchain("javac"), "--release", "8", "-encoding", "UTF-8", "-d", temp,
                        str(ROOT / "android/app/src/org/painkiller/port/GameScripts.java"),
                        str(ROOT / "tests/GameScriptsTest.java"),
                        str(ROOT / "tests/ModReviewTest.java")], check=True)
        subprocess.run([toolchain("java"), "-cp", temp, "org.painkiller.port.ModReviewTest"], check=True)


def test_preparation_lifecycle_boundaries():
    source = (ROOT / "android/app/src/org/painkiller/port/GameActivity.java").read_text(encoding="utf-8")
    start = source[source.index("private void startGame()") :]
    assert start.index("!surfaceReady") < start.index("File game = gameFolder()")
    callback = start[start.index("runOnUiThread(() -> {") :]
    assert callback.index("generation != scriptsGeneration") < callback.index("scriptsPreparing = false")
    assert callback.index("isFinishing()") < callback.index("modLoader = checked")
    assert callback.index("isDestroyed()") < callback.index("modLoader = checked")
    assert callback.index("!game.equals(gameFolder())") < callback.index("modLoader = checked")
    assert callback.index('launcherFlag("fixes", true)') < callback.index("modLoader = checked")
    assert callback.index('launcherFlag("fixes_gameplay", false)') < callback.index("modLoader = checked")
    destroy = source[source.index("@Override protected void onDestroy()") :]
    assert destroy.index("++scriptsGeneration") < destroy.index("super.onDestroy()")
    intent = source[source.index("@Override protected void onNewIntent") :]
    assert intent.index("fixesChecked = false") < intent.index("launch = attachLauncher()") < intent.index("startGame()")
    fixpack = (ROOT / "android/app/src/org/painkiller/port/FixPack.java").read_text(encoding="utf-8")
    assert "static synchronized File prepare(" in fixpack


def test_loader_survives_layer_listing_failure():
    source = (ROOT / "android/app/src/org/painkiller/port/GameActivity.java").read_text(encoding="utf-8")
    block = source[source.index("conflict = scripts.conflicts(FixPack.paths"):]
    block = block[:block.index('android.util.Log.i("painkiller", "game scripts:')]
    assert "catch (IOException | RuntimeException e)" in block
    assert "conflict = true;" in block
    assert "scripts = null" not in block


def test_overlay_preserves_never_shipped_game_loader():
    source = (ROOT / "android/app/src/org/painkiller/port/GameActivity.java").read_text(encoding="utf-8")
    assert "GameLoader.lua" not in source
    block = source[source.index("private void writeLanguageLoader("):]
    assert 'Files.deleteIfExists(new File(scripts, "Loader.lua").toPath());' in block


def test_menu_init_layout_guard():
    import sys
    sys.path.insert(0, str(ROOT / "tools"))
    import engine_menu
    import x87_scalar
    original = (ROOT / "generated/engine/functions_0006.c").read_bytes()
    guarded = engine_menu.rewrite(original)
    assert guarded != original and engine_menu.rewrite(guarded) == guarded
    assert b"MEM32(ecx + 8) != 4 || !MEM32(ecx + 0x10)" in guarded
    assert b"void_process_exit(65, 0);" in guarded
    assert b"RECOMP_CALL_INT(sub_10146CC0); /* 0x1001D8B1" in x87_scalar.rewrite(guarded)
    try:
        engine_menu.rewrite(original.replace(b"0x1001D8B1: call", b"0x1001D8B2: call"))
    except RuntimeError:
        pass
    else:
        raise AssertionError("layout change accepted")
