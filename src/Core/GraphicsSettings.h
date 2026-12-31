#ifndef GRAPHICSSETTINGS_H
#define GRAPHICSSETTINGS_H

#include <CZ/Settings/CZConfigGraphics.h>

/**
 * @brief The graphics settings, applied when Crystals starts (they need a new session to change).
 *
 * Stored in `$XDG_CONFIG_HOME/cz-crystals/graphics.conf` (`~/.config/cz-crystals/graphics.conf` by
 * default) by System Settings (Displays > Graphics, see its GraphicsSettings; both use CZConfigGraphics):
 *
 * - `MainGPU`: `auto`, or the PCI address (or DRM node) of the GPU Crystals renders with
 *   (`CZ_SRM_MAIN_DEVICE`).
 * - `GraphicsAPI`: `auto`, `gl`, `vk` or `raster` (`CZ_REAM_GAPI`).
 * - `Buffering`: 2 or 3 images per screen (`CZ_SRM_BUFFERING`).
 * - `DirectScanout`: whether fullscreen windows may be presented directly (`CZ_SRM_DISABLE_DIRECT_SCANOUT`).
 * - `DRMAPI`: `atomic` or `legacy` (`CZ_SRM_FORCE_LEGACY_API`).
 * - `LegacyCursor`: whether the cursor is moved with the legacy cursor calls, right away, instead of
 *   atomic commits (`CZ_SRM_FORCE_LEGACY_CURSOR`). On by default: with the atomic ones, a screen of
 *   another card the cursor moves on may make the main card's screens glitch.
 *
 * Environment variables already set (e.g. by the session script) take precedence. What was read is
 * copied to `$XDG_RUNTIME_DIR/cz-crystals/graphics.conf`: System Settings compares both to tell
 * whether logging out and back in is needed.
 */
struct GraphicsSettings : CZ::CZConfigGraphics
{
    /// Reads them and sets the environment variables, before anything is initialized (see main()).
    static void Apply() noexcept;
};

#endif // GRAPHICSSETTINGS_H
