#ifndef DISPLAYSETTINGS_H
#define DISPLAYSETTINGS_H

#include <Core/Types.h>
#include <string>

/**
 * @brief Per display settings chosen in System Settings (Displays) that aren't part of an output
 *        configuration (see OutputConfig), applied as soon as they change.
 *
 * Read from `$XDG_CONFIG_HOME/cz-crystals/displays.conf` (`~/.config/cz-crystals/displays.conf` by
 * default), written by System Settings (see its DisplaySettings; both use CZConfigDisplays), and watched:
 *
 * @code
 * [Oversampling]
 * <display>=false
 * @endcode
 *
 * - Oversampling (on by default): with a fractional scale, the display is rendered at the next
 *   integer scale and scaled down (no aliasing artifacts, costs more), else directly at its size (LOutput::enableOversampling()).
 *
 * Displays are named as in OutputConfig: their make, model and serial number, else "Connector "
 * and the connector's name (see OutputConfig::DisplayId()).
 */
class DisplaySettings
{
public:
    /// Reads them, and watches the file (see Crystals' initialization).
    static void Init() noexcept;
    static void Clear() noexcept;

    /// Applies them to @p output (when it's initialized, see Output::initializeGL()).
    static void Apply(LOutput *output) noexcept;
};

#endif // DISPLAYSETTINGS_H
