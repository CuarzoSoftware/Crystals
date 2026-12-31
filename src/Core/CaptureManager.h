#ifndef CAPTUREMANAGER_H
#define CAPTUREMANAGER_H

#include <Louvre/Manager/LImageCaptureManager.h>
#include <Core/Types.h>
#include <string>
#include <unordered_set>

/**
 * @brief Image capture sessions (ext-image-copy-capture).
 *
 * The user is asked about each one (see CaptureRequest), except those of the desktop itself (see
 * IsTrusted()): the dock, the portal, which asks on its own, and the screen recordings started here.
 *
 * What was allowed is remembered until the app disconnects: a window, or the screens (all of them,
 * and the windows). Also a capture that wasn't allowed twice: the app isn't asked about again.
 *
 * Toplevel captures by Shelf's dock (minimized window thumbnails, see
 * MForeignToplevel::captureImage()) are thumbnails: a small version of the window, title bar
 * included, rendered by ToplevelRole::imageCaptureFrameRequest().
 */
class CaptureManager final : public LImageCaptureManager
{
public:
    using LImageCaptureManager::LImageCaptureManager;

    /// Longest side of a thumbnail (buffer pixels).
    static constexpr Int32 ThumbnailMaxSide { 384 };

    /// Whether @p session captures a dock thumbnail.
    static bool IsThumbnail(const LImageCaptureSession &session) noexcept;

    /// The thumbnail buffer size of @p toplevel (its window, title bar included).
    static SkISize ThumbnailSize(LToplevelRole &toplevel) noexcept;

    /// Redraws the captures of @p toplevel (e.g. its background blur changed, see Output::paintGL()).
    static void ToplevelChanged(LToplevelRole &toplevel) noexcept;

    /// The first session the user has to be asked about, `nullptr` if there are none.
    static LImageCaptureSession *FirstPending() noexcept;

    /// The user's answer about @p session, which its app's others that are covered by it get too.
    static void Answer(LImageCaptureSession &session, bool allow) noexcept;

    /// The name of the program of @p client, to show it. Empty if unknown.
    static std::string ProgramName(LClient *client) noexcept;

    /// The desktop's programs are found (see IsTrusted()).
    static void Init() noexcept;

    void sessionRequest(LImageCaptureSession *session) override;
    void sessionDestroyed(LImageCaptureSession *session) override;

private:
    /**
     * @brief Whether @p session doesn't need the user's permission.
     *
     * Programs are recognized by their executable, the installed one, never by what they say
     * about themselves (a layer surface's scope, an app id).
     */
    static bool IsTrusted(const LImageCaptureSession &session) noexcept;

    std::unordered_set<const LImageCaptureSession*> m_thumbnails;
};

#endif // CAPTUREMANAGER_H
