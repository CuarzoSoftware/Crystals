#ifndef TABLET_H
#define TABLET_H

#include <Louvre/Seat/LTablet.h>
#include <Core/Types.h>
#include <Core/TabletSettings.h>
#include <vector>

/**
 * @brief Graphics tablets.
 *
 * Pens move the pointer, so everything Crystals draws or handles by itself (decorations, Exposé, the
 * screenshot interface...) works as with a mouse, see Pointer. Only over the windows of the apps that support
 * tablets the events go directly to them.
 *
 * The screen tablets cover, how firmly pens have to be pressed and what the buttons do are chosen in System
 * Settings (Tablet), see TabletSettings.
 */
class Tablet final : public LTablet
{
public:
    using LTablet::LTablet;

    LOutput *outputFor(const CZInputDevice &device) const noexcept override;
    SkPoint toGlobal(const LTabletTool &tool, SkPoint tabletPos) const noexcept override;
    Float32 pressureFor(const CZTabletTool &tool, Float32 pressure) const noexcept override;
    bool emulatesPointer(LTabletTool &tool, LSurface *surface) override;
    void setCursorRequest(LTabletTool &tool, std::shared_ptr<LCursorSource> source) noexcept override;
    void toolProximityEvent(LTabletTool &tool, const CZTabletToolProximityEvent &e) override;
    void toolMoveEvent(LTabletTool &tool, const CZTabletToolMoveEvent &e) override;
    void toolTipEvent(LTabletTool &tool, const CZTabletToolTipEvent &e) override;
    void toolButtonEvent(LTabletTool &tool, const CZTabletToolButtonEvent &e) override;
    void padButtonEvent(LTabletPad &pad, const CZTabletPadButtonEvent &e) override;

    /**
     * @brief Something else may be under the still pen now, see Pointer::scheduleRefresh().
     *
     * @return Whether a surface has a pen's focus, or something is pressed with one: nothing to update in the pointer.
     */
    bool refresh() noexcept;

private:
    // A button being pressed that does something else than what the app wants
    struct Hold
    {
        const void *source; // The tool or pad
        UInt32 button;
        TabletSettings::Action action;
        std::vector<UInt32> keys; // Pressed by it, in order
    };

    // What a button does: @p action if it's being pressed, what its press did if released
    TabletSettings::Action begin(const void *source, UInt32 button, const TabletSettings::Action &action, const CZInputEvent &e) noexcept;
    TabletSettings::Action end(const void *source, UInt32 button, const CZInputEvent &e) noexcept;
    std::vector<Hold> m_holds;

    // What Pointer does when it moves over a surface
    void movedOverSurface(const CZInputEvent &e) noexcept;
};

#endif // TABLET_H
