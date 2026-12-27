#ifndef SYSTEMSWIPE_H
#define SYSTEMSWIPE_H

#include <CZ/skia/core/SkPoint.h>

/**
 * @brief What swiping with three fingers does, on a touchpad (see Pointer) or on a touch screen (see Touch).
 *
 * Sideways switches workspaces (see Workspaces, also in Exposé), up opens Exposé (and down closes it, see
 * Expose), or, down while it's closed, shows the desktop (and up leaves it, see ShowDesktop).
 */
class SystemSwipe final
{
public:
    enum class Kind { None, Workspaces, Expose, ShowDesktop };

    /// The swipes that can begin.
    struct Enabled
    {
        bool workspaces { true };
        bool expose { true };
        bool showDesktop { true };
    };

    /// Begins the one the fingers moved towards: @p delta since they landed. `false` if it isn't enabled.
    bool begin(const SkPoint &delta, const Enabled &enabled) noexcept;

    /// The fingers moved, in touchpad units.
    void update(const SkPoint &delta) noexcept;

    /// The fingers were lifted.
    void end(bool cancelled) noexcept;

    Kind kind() const noexcept { return m_kind; }

private:
    Kind m_kind { Kind::None };
};

#endif // SYSTEMSWIPE_H
