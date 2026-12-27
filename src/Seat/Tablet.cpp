#include <Seat/Tablet.h>
#include <Seat/Pointer.h>
#include <Seat/DND.h>
#include <Seat/Output.h>
#include <Louvre/Cursor/LCursor.h>
#include <Louvre/Roles/LSurface.h>
#include <Louvre/Seat/LSeat.h>
#include <Louvre/Seat/LTabletTool.h>
#include <Core/Events/CZPointerButtonEvent.h>
#include <Core/Events/CZPointerMoveEvent.h>
#include <Core/Events/CZTabletToolButtonEvent.h>
#include <Core/Events/CZTabletToolMoveEvent.h>
#include <Core/Events/CZTabletToolProximityEvent.h>
#include <Core/Events/CZTabletToolTipEvent.h>
#include <Core/CZCore.h>
#include <Core/SessionLock.h>
#include <Decorations/SSD.h>
#include <Effects/Expose.h>
#include <Effects/ShowDesktop.h>
#include <Effects/TopbarAutoHide.h>
#include <Effects/WindowSwitcher.h>
#include <Effects/Zoom.h>
#include <Capture/CaptureUI.h>
#include <Capture/FloatingThumbnail.h>
#include <Capture/ScreenRecorder.h>
#include <AK/AKApp.h>
#include <Core/ShellBus.h>
#include <Core/CZInputDevice.h>
#include <Core/Events/CZKeyboardKeyEvent.h>
#include <Core/Events/CZTabletPadButtonEvent.h>
#include <Louvre/LCompositor.h>
#include <Louvre/Seat/LKeyboard.h>
#include <Louvre/Seat/LTabletPad.h>
#include <linux/input-event-codes.h>
#include <algorithm>

LOutput *Tablet::outputFor(const CZInputDevice &device) const noexcept
{
    // Those with a screen of their own always use it. If the chosen one isn't connected: as if none was
    if (device.outputName.empty() && !TabletSettings::Display().empty())
        for (LOutput *output : compositor()->outputs())
            if (output->name() == TabletSettings::Display())
                return output;

    return LTablet::outputFor(device);
}

SkPoint Tablet::toGlobal(const LTabletTool &tool, SkPoint tabletPos) const noexcept
{
    const LOutput *output { tool.output() };
    const SkSize tablet { tool.device()->sizeMm };

    // Only the centered part of the tablet with the shape of the screen
    if (TabletSettings::KeepProportions() && output && tool.device()->outputName.empty() && !tablet.isEmpty() && !output->size().isEmpty())
    {
        const SkScalar ratio { (tablet.width() / tablet.height()) / (SkScalar(output->size().width()) / SkScalar(output->size().height())) };

        if (ratio > 1.f) // Wider than the screen
            tabletPos.fX = 0.5f + (tabletPos.x() - 0.5f) * ratio;
        else
            tabletPos.fY = 0.5f + (tabletPos.y() - 0.5f) / ratio;

        tabletPos.set(std::clamp(tabletPos.x(), 0.f, 1.f), std::clamp(tabletPos.y(), 0.f, 1.f));
    }

    return LTablet::toGlobal(tool, tabletPos);
}

Float32 Tablet::pressureFor(const CZTabletTool &tool, Float32 pressure) const noexcept
{
    CZ_UNUSED(tool)
    return TabletSettings::Pressure(pressure);
}

static void SendKey(UInt32 code, bool pressed, const CZInputEvent &from) noexcept
{
    CZKeyboardKeyEvent key {};
    key.ms = from.ms;
    key.us = from.us;
    key.device = from.device;
    key.code = code;
    key.isPressed = pressed;
    CZCore::Get()->sendEvent(key, *seat());
}

TabletSettings::Action Tablet::begin(const void *source, UInt32 button, const TabletSettings::Action &action, const CZInputEvent &e) noexcept
{
    using Action = TabletSettings::Action;
    const Action a { action }; // The settings may change meanwhile
    std::vector<UInt32> keys;

    // Not those the user is already pressing: they're released when the user does it
    for (UInt32 code : a.keys)
        if (!seat()->keyboard()->isKeyCodePressed(code) && std::find(keys.begin(), keys.end(), code) == keys.end())
            keys.emplace_back(code);

    m_holds.push_back({ source, button, a, keys });

    for (UInt32 code : keys)
        SendKey(code, true, e);

    // Like the keyboard shortcuts (see Keyboard)
    if (SessionLockManager::IsLocked() || CaptureUI::Active())
        return a;

    switch (a.type)
    {
    case Action::Expose:
        Expose::Toggle();
        break;
    case Action::ShowDesktop:
        ShowDesktop::Toggle();
        break;
    case Action::Launchpad:
        ShellBus::Launchpad(ShellBus::LaunchpadAction::Toggle);
        break;
    default:
        break;
    }

    return a;
}

TabletSettings::Action Tablet::end(const void *source, UInt32 button, const CZInputEvent &e) noexcept
{
    const auto it { std::find_if(m_holds.begin(), m_holds.end(), [&](const Hold &hold) {
        return hold.source == source && hold.button == button;
    }) };

    if (it == m_holds.end())
        return {};

    const Hold hold { std::move(*it) };
    m_holds.erase(it);

    for (auto code = hold.keys.rbegin(); code != hold.keys.rend(); code++)
        if (seat()->keyboard()->isKeyCodePressed(*code))
            SendKey(*code, false, e);

    return hold.action;
}

bool Tablet::emulatesPointer(LTabletTool &tool, LSurface *surface)
{
    return LTablet::emulatesPointer(tool, surface) || SessionLockManager::IsLocked() ||
        CaptureUI::Active() || Expose::Active() || ShowDesktop::Active() || WindowSwitcher::Active() ||
        SSD::ButtonPressed() || SSD::HitAt(tool.globalPos()).ssd ||
        (FloatingThumbnail::Shown() && FloatingThumbnail::PointerMove(tool.globalPos()));
}

void Tablet::setCursorRequest(LTabletTool &tool, std::shared_ptr<LCursorSource> source) noexcept
{
    if (!static_cast<DND*>(seat()->dnd())->setsCursor())
        LTablet::setCursorRequest(tool, source);
}

void Tablet::movedOverSurface(const CZInputEvent &e) noexcept
{
    // The magnified part follows the cursor
    if (Zoom::CursorFactor() > 1.f && cursor()->output())
        cursor()->output()->repaint();

    TopbarAutoHide::PointerMoved();

    // No decorations hovered
    SSD::PointerMotion({});

    CZPointerMoveEvent move {};
    move.ms = e.ms;
    move.us = e.us;
    move.device = e.device;
    move.pen = e.pen;
    move.pos = cursor()->pos();
    CZCore::Get()->sendEvent(move, *AKApp::Get());
}

void Tablet::toolProximityEvent(LTabletTool &tool, const CZTabletToolProximityEvent &e)
{
    LTablet::toolProximityEvent(tool, e);

    if (tool.focus())
        movedOverSurface(e);
}

void Tablet::toolMoveEvent(LTabletTool &tool, const CZTabletToolMoveEvent &e)
{
    const SkPoint prev { cursor()->pos() };
    const CZWeak<LSurface> prevFocus { tool.focus() };
    LTablet::toolMoveEvent(tool, e);

    // Not with changes of only its pressure
    if (tool.focus() && (tool.focus() != prevFocus || cursor()->pos() != prev))
        movedOverSurface(e);
}

void Tablet::toolTipEvent(LTabletTool &tool, const CZTabletToolTipEvent &e)
{
    const CZWeak<LSurface> surface { tool.focus() };

    // Otherwise Pointer does the same
    if (surface)
        ScreenRecorder::PointerButton(e.down);

    LTablet::toolTipEvent(tool, e);

    if (!surface)
        return;

    auto &pointer { *static_cast<Pointer*>(seat()->pointer()) };
    pointer.surfaceClicked(surface, BTN_LEFT, e.down);

    if (!e.down)
        pointer.scheduleRefresh();
}

void Tablet::toolButtonEvent(LTabletTool &tool, const CZTabletToolButtonEvent &event)
{
    using Action = TabletSettings::Action;
    CZTabletToolButtonEvent e { event };

    // The buttons of pens do what the user chose. Those of mice are always the same
    if (e.button == BTN_STYLUS || e.button == BTN_STYLUS2)
    {
        const Action action { e.pressed ? begin(&tool, e.button, TabletSettings::PenButton(e.button), e) : end(&tool, e.button, e) };

        if (action.type == Action::RightClick)
            e.button = BTN_STYLUS;
        else if (action.type == Action::MiddleClick)
            e.button = BTN_STYLUS2;
        else if (action.type != Action::App)
            return;
    }

    const CZWeak<LSurface> surface { tool.focus() };

    if (surface)
        ScreenRecorder::PointerButton(e.pressed);

    LTablet::toolButtonEvent(tool, e);

    if (!surface)
        return;

    auto &pointer { *static_cast<Pointer*>(seat()->pointer()) };
    pointer.surfaceClicked(surface, LTabletTool::PointerButton(e.button), e.pressed);

    if (!e.pressed)
        pointer.scheduleRefresh();
}

void Tablet::padButtonEvent(LTabletPad &pad, const CZTabletPadButtonEvent &e)
{
    const auto action { e.pressed ? begin(&pad, e.button, TabletSettings::PadButton(e.button), e) : end(&pad, e.button, e) };

    if (action.type == TabletSettings::Action::App)
        LTablet::padButtonEvent(pad, e);
}

bool Tablet::refresh() noexcept
{
    for (LTabletTool *tool : tools())
    {
        // The last one that moved the cursor
        if (!tool->inProximity() || (tool->globalPos() != cursor()->pos() && !tool->isHeld()))
            continue;

        if (tool->isHeld())
            return true;

        const CZWeak<LSurface> prevFocus { tool->focus() };
        updateToolFocus(*tool);

        if (!tool->focus())
            return false;

        if (tool->focus() != prevFocus)
            tool->moveCursor();

        return true;
    }

    return false;
}
