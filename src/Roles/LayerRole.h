#ifndef LAYERROLE_H
#define LAYERROLE_H

#include <Louvre/Roles/LLayerRole.h>
#include <Core/Types.h>

/// Layer surfaces: top bars slide up over fullscreen windows (see TopbarAutoHide).
class LayerRole final : public LLayerRole
{
public:
    using LLayerRole::LLayerRole;
    SkIPoint rolePos() const override;

    /// Where Louvre places it (without sliding it away, see rolePos()).
    SkIPoint baseRolePos() const noexcept { return LLayerRole::rolePos(); }
    void stateChanged(CZBitset<Changes> changes, const State &prev) noexcept override;

    /// Louvre's default, remembering the size sent (see settled()).
    void configureRequest() override;

    /// Whether the client committed the size it was last configured with (see ResizeBlackout).
    bool settled() const noexcept;

    /**
     * @brief The keyboard, as its interactivity and mapping ask.
     *
     * Exclusive and mapped: it grabs it. Else it lets go of it, and the active window gets it
     * back (Louvre only grabs when the interactivity changes, and never gives it back).
     */
    void syncKeyboard() noexcept;

private:
    SkISize m_configuredSize {};
};

#endif // LAYERROLE_H
