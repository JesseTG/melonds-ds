"""Creation of the core's system and save directories on first use."""

from __future__ import annotations

from pathlib import Path

import pytest

from melondsds import SessionFactory
from melondsds.options import DIRECT_BOOT_BUILTIN, system_option_path


@pytest.mark.mem_regions_nds
def test_deferred_directories(
    session: SessionFactory,
    mem_regions_nds: Path,
    core_system_dir: Path,
    core_save_dir: Path,
    wfcsettings_path: Path,
) -> None:
    """Only flushing the built-in firmware's Wi-Fi settings needs a directory."""
    # The staging fixtures create both directories even without system files.
    core_system_dir.rmdir()
    core_save_dir.rmdir()
    options = {
        **DIRECT_BOOT_BUILTIN,
        "melonds_homebrew_sdcard": "disabled",
        "melonds_homebrew_sync_sdcard_to_host": "enabled",
    }

    # libretro.py 0.12.0 raises when opening a missing directory.
    # Use libretro-common's native filesystem fallback for this scan.
    with session(mem_regions_nds, options=options, vfs=None) as emulator:
        assert not core_system_dir.exists()
        assert not core_save_dir.exists()
        emulator.run()

    assert wfcsettings_path.is_file()
    assert wfcsettings_path.stat().st_size > 0
    assert not core_save_dir.exists()


@pytest.mark.mem_regions_nds
def test_homebrew_sd_creates_save_directory(
    session: SessionFactory, mem_regions_nds: Path, dldi_sd_card_path: Path
) -> None:
    """The homebrew SD image creates its parent even with folder sync off."""
    dldi_sd_card_path.parent.rmdir()
    options = {
        **DIRECT_BOOT_BUILTIN,
        "melonds_homebrew_sdcard": "enabled",
        "melonds_homebrew_sync_sdcard_to_host": "disabled",
    }

    with session(mem_regions_nds, options=options) as emulator:
        emulator.run()
        assert dldi_sd_card_path.is_file()
        assert dldi_sd_card_path.stat().st_size > 0


@pytest.mark.dsi_sysfiles
@pytest.mark.parametrize("sdcard", ["disabled", "enabled"])
def test_dsi_sd_save_directory(session: SessionFactory, core_save_dir: Path, sdcard: str) -> None:
    """Booting the DSi menu needs a save directory only for an enabled SD card."""
    core_save_dir.rmdir()
    options = {
        "melonds_console_mode": "dsi",
        "melonds_firmware_dsi_path": system_option_path("DSI_FIRMWARE"),
        "melonds_dsi_nand_path": system_option_path("DSI_NAND"),
        "melonds_dsi_sdcard": sdcard,
        "melonds_dsi_sdcard_sync_sdcard_to_host": "disabled",
    }

    with session(None, options=options) as emulator:
        emulator.run()
        if sdcard == "enabled":
            image = core_save_dir / "dsi_sd_card.bin"
            assert image.is_file()
            assert image.stat().st_size > 0
        else:
            assert not core_save_dir.exists()
