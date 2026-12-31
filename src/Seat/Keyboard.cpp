#include <xkbcommon/xkbcommon-keysyms.h>
#include <Louvre/LCompositor.h>
#include <Core/AccessibilitySettings.h>
#include <Core/Crystals.h>
#include <Core/Events/CZKeyboardKeyEvent.h>
#include <Core/CZCore.h>
#include <Core/Tabs.h>
#include <Roles/ToplevelRole.h>
#include <Seat/Keyboard.h>
#include <Seat/TextInput.h>
#include <Core/Volume.h>
#include <Scene/Scene.h>
#include <Louvre/Roles/LSurface.h>
#include <Louvre/Roles/LToplevelRole.h>
#include <Louvre/Cursor/LCursor.h>
#include <Louvre/Seat/LOutput.h>
#include <AK/AKApp.h>
#include <Decorations/SSD.h>
#include <Core/Workspaces.h>
#include <Effects/Expose.h>
#include <Effects/ShowDesktop.h>
#include <Effects/WindowSwitcher.h>
#include <Core/SessionLock.h>
#include <Capture/CaptureUI.h>
#include <Capture/CaptureRequest.h>
#include <Capture/FloatingThumbnail.h>
#include <Core/ShellBus.h>

// Louvre's shortcuts for development: Ctrl+Shift+Esc (quits), Ctrl+Shift+T (rotates the screen) and
// F1 (foot). On the release, see LKeyboard::keyEvent()
static bool IsDebugShortcut(const LKeyboard &keyboard, const CZKeyboardKeyEvent &e) noexcept
{
    const bool lCtrl { keyboard.isKeyCodePressed(KEY_LEFTCTRL) }, lShift { keyboard.isKeyCodePressed(KEY_LEFTSHIFT) };

    if (e.isPressed)
        return false;

    if (e.code == KEY_ESC || e.code == KEY_T)
        return lCtrl && lShift;

    return e.code == KEY_F1 && !lCtrl && !lShift && !keyboard.isKeyCodePressed(KEY_RIGHTCTRL) && !keyboard.isKeyCodePressed(KEY_LEFTALT);
}

// Louvre's default, without those shortcuts when they're turned off in System Settings
void Keyboard::defaultKeyEvent(const CZKeyboardKeyEvent &e)
{
    if (!AccessibilitySettings::DebugShortcuts() && IsDebugShortcut(*this, e))
        sendKeyEvent(e);
    else
        LKeyboard::keyEvent(e);
}

void Keyboard::keyEvent(const CZKeyboardKeyEvent &e)
{
    // Volume keys: taken by the compositor (see Volume), never sent to clients.
    if (Volume::Get().keyEvent(e.code, e.isPressed))
        return;

    // Locked: only to the lock surface (no shortcuts, see SessionLockManager)
    if (SessionLockManager::IsLocked())
    {
        WindowSwitcher::Cancel();
        defaultKeyEvent(e);
        return;
    }

    // An app asks to capture the screen: every key while the question is shown (see CaptureRequest)
    if (CaptureRequest::KeyEvent(e))
        return;

    // Screenshots and screen recordings (⇧⌘3, ⇧⌘4, ⇧⌘5, ⌃⌘Esc, Print Screen; Super is ⌘), and
    // their interface while shown: never sent to clients (see CaptureUI)
    if (CaptureUI::ShortcutKey(e) || CaptureUI::KeyEvent(e))
        return;

    // Escape closes the floating thumbnail's menu (its release too)
    {
        static bool escapeTaken { false };

        if (e.code == KEY_ESC && e.isPressed && !e.isRepeat && FloatingThumbnail::Escape())
        {
            escapeTaken = true;
            return;
        }

        if (e.code == KEY_ESC && !e.isPressed && escapeTaken)
        {
            escapeTaken = false;
            return;
        }
    }

    // Alt+Tab (the window switcher) and every key while it's choosing: never sent to clients, except
    // the modifiers
    if (WindowSwitcher::KeyEvent(e))
        return;

    // Ctrl+Super+Up/Down (Exposé), Escape while it's shown, Ctrl+Super+Left/Right (workspaces),
    // Super+D (Show Desktop): never sent to clients
    if (Expose::KeyEvent(e) || Workspaces::KeyEvent(e) || ShowDesktop::KeyEvent(e))
        return;

    // Ctrl+Super+Space: the emojis, for the text field being edited. Never sent to clients
    if (TextInput::KeyEvent(e))
        return;

    // Alt+Super+Esc: Firmament's Force Quit window. Never sent to clients (nor its release)
    if (e.code == KEY_ESC)
    {
        static bool taken { false };

        if (e.isPressed && !e.isRepeat &&
            (isKeyCodePressed(KEY_LEFTALT) || isKeyCodePressed(KEY_RIGHTALT)) &&
            (isKeyCodePressed(KEY_LEFTMETA) || isKeyCodePressed(KEY_RIGHTMETA)) &&
            !isKeyCodePressed(KEY_LEFTCTRL) && !isKeyCodePressed(KEY_RIGHTCTRL) &&
            !isKeyCodePressed(KEY_LEFTSHIFT) && !isKeyCodePressed(KEY_RIGHTSHIFT))
        {
            taken = true;
            ShellBus::ShowForceQuit();
            return;
        }

        if (taken)
        {
            taken = e.isPressed;
            return;
        }
    }

    // F4 alone: Launchpad (with a modifier it's the clients', e.g. Alt+F4). Never sent to clients
    if (e.code == KEY_F4)
    {
        static bool taken { false };
        const bool modifier { isKeyCodePressed(KEY_LEFTALT) || isKeyCodePressed(KEY_RIGHTALT) ||
                              isKeyCodePressed(KEY_LEFTCTRL) || isKeyCodePressed(KEY_RIGHTCTRL) ||
                              isKeyCodePressed(KEY_LEFTSHIFT) || isKeyCodePressed(KEY_RIGHTSHIFT) ||
                              isKeyCodePressed(KEY_LEFTMETA) || isKeyCodePressed(KEY_RIGHTMETA) };

        if (e.isPressed && !modifier)
        {
            if (!e.isRepeat && !taken)
                ShellBus::Launchpad(ShellBus::LaunchpadAction::Toggle);

            taken = true;
            return;
        }

        // Its release too
        if (!e.isPressed && taken)
        {
            taken = false;
            return;
        }
    }

    // Ctrl+Q: Louvre's default disconnects the focused surface's client, so apps were killed with
    // their unsaved work. It's the app's to handle (it quits, asking to save first, like on macOS;
    // the desktop shell ignores it), so it only gets the key
    if (!e.isPressed && focus() && (isKeyCodePressed(KEY_LEFTCTRL) || isKeyCodePressed(KEY_RIGHTCTRL)) &&
        (keySymbol(e.code) == XKB_KEY_q || keySymbol(e.code) == XKB_KEY_Q))
    {
        sendKeyEvent(e);
        return;
    }

    // Ctrl+M: Louvre's default minimizes the focused window itself. In a group, the group is
    // minimized instead (see Tabs)
    if (!e.isPressed && focus() && focus()->toplevel() && (isKeyCodePressed(KEY_LEFTCTRL) || isKeyCodePressed(KEY_RIGHTCTRL)) &&
        (keySymbol(e.code) == XKB_KEY_m || keySymbol(e.code) == XKB_KEY_M) &&
        Tabs::Minimize(*static_cast<ToplevelRole*>(focus()->toplevel())))
    {
        sendKeyEvent(e);
        return;
    }

    defaultKeyEvent(e);
    SSD::KeyEvent(e.code); // Alt: the green buttons maximize instead

    if (AccessibilitySettings::DebugShortcuts() && isKeyCodePressed(KEY_LEFTMETA) && e.code == KEY_M && e.isPressed == false && cursor()->output())
    {
        auto *o { cursor()->output() };
        std::shared_ptr<LOutputMode> mode {};

        for (auto m = o->modes().begin(); m != o->modes().end(); m++)
        {
            if (*m == o->currentMode())
            {
                if (*m == cursor()->output()->modes().back())
                    mode = o->modes().front();
                else
                    mode = *std::next(m);

                break;
            }
        }

        o->setMode(mode);
    }

    CZCore::Get()->sendEvent(e, *AKApp::Get());
}

void Keyboard::focusChanged()
{
    LKeyboard::focusChanged();

    // Locked: never another client (e.g. a window activated meanwhile), it'd get what's typed (the
    // password): back to the lock surface, or nothing (the lock client died)
    if (SessionLockManager::IsLocked())
    {
        if (!SessionLockManager::IsLockClientSurface(focus()))
            if (LSurface *target { SessionLockManager::FocusSurface() }; target != focus())
                setFocus(target);

        return;
    }

    // A popup (e.g. a menu) took the keyboard: its window stays activated. The closest window above
    // it, not the topmost one: a window can be the child of another app's (e.g. a portal's file
    // chooser over the app that opened it), which must not be activated instead
    if (!focus() || focus()->toplevel()) return;
    LSurface *parent { focus()->parent() };
    while (parent && !parent->toplevel()) parent = parent->parent();
    if (!parent) return;
    auto *tl { parent->toplevel() };
    tl->configureState(tl->pendingConfiguration().windowState | CZWinActivated);
}
