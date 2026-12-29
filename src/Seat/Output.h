#ifndef OUTPUT_H
#define OUTPUT_H

#include <Louvre/Seat/LOutput.h>
#include <AK/AKTarget.h>
#include <Core/Types.h>
#include <Core/CZObject.h>
#include <Scene/Scene.h>
#include <Core/CZSpringAnimation.h>
#include <Effects/TopbarAutoHide.h>
#include <Core/Workspaces.h>
#include <Effects/ResizeBlackout.h>
#include <memory>

class Output final : public LOutput
{
public:
    class Resources final : public CZObject
    {
    public:
        Resources(Output &output) noexcept;
        Output &output;

        std::array<AKContainer, Scene::LayerLast> layers;

        std::shared_ptr<AKTarget> target;
        bool ignoreKayRepaintCalls { false };
    };

    using LOutput::LOutput;

    void initializeGL() override;
    void paintGL() override;
    void moveGL() override;
    void resizeGL() override;

    /// Its windows stay inside it (see ToplevelRole::keepReachable()).
    void availableGeometryChanged() override;

    /// An output configuration is being applied (see Seat::configureOutputsRequest()): windows are
    /// handled once it's done, and outputs are left where it puts them.
    static inline bool Configuring { false };

    /// The outputs' last rects become the current ones (see resizeGL(): not rearranged then).
    static void SyncLastRects() noexcept;
    void uninitializeGL() override;

    void initLayers() noexcept;
    void updateLayers() noexcept;
    void syncSurfaceViews() noexcept;

    /// V-sync is turned off while it only shows a fullscreen window that asks for it (tearing
    /// control), not sliding to or from another workspace, nor under an effect; on otherwise.
    void syncVSync() noexcept;
    void handleSurfaceCallbacks() noexcept;
    void updateCapturedBlurs() noexcept;

    std::unique_ptr<Resources> res;

    /// Hides the top bars while showing a fullscreen window (created by TopbarAutoHide::UpdateAll()).
    std::unique_ptr<TopbarAutoHide> autoHide;

    /// Its workspaces (created by Workspaces::Of()).
    std::unique_ptr<Workspaces> workspaces;

    /// Black while its shell catches up with a new size (see resizeGL()).
    std::unique_ptr<ResizeBlackout> blackout;

    /// Screen zoom (see Zoom): how much it's magnified (1: not at all), and the top-left corner of
    /// the part magnified (compositor-global coordinates).
    Float32 zoomFactor { 1.f };
    SkPoint zoomOrigin {};
    /// Frames without trying direct scanout after it failed (see paintGL()).
    static constexpr UInt32 ScanoutCooldownFrames { 60 };

    /// A window that keeps failing to be presented directly is retried less and less often (each
    /// failure costs a full repaint): the cooldown doubles up to this many times.
    static constexpr UInt32 ScanoutMaxBackoff { 4 };

    /// Auto-hidden shell panels (layer surfaces: the dock, top bars) leave a strip on the screen edge
    /// to be revealed with the pointer: up to this thick (points), it doesn't prevent direct scanout.
    /// The dock leaves 2 points, but with fractional sizes at scale 2 its edge lands on half points and
    /// the strip measures up to 4: some margin for rounding at any scale.
    static constexpr Int32 ScanoutPanelEdgeTolerance { 6 };

    /// CZ_CRYSTALS_SCANOUT_DRY_RUN=1: every check runs (also nested), the result is logged, but frames
    /// are always painted (debugging).
    static bool ScanoutDryRun() noexcept;

private:
    /* Direct scanout: a fullscreen window with nothing drawn on top is presented directly (see paintGL()) */

    // The fullscreen window's surface if it may be presented directly this frame (cheap checks, before rendering)
    Surface *scanoutCandidate() noexcept;

    // Logs (once per change) why a fullscreen window isn't presented directly (empty: it may be)
    void logScanoutBlocker(std::string_view reason) noexcept;
    std::string m_scanoutBlocker;

    // Whether nothing visible is drawn on top of @p surface on this output (once the scene is laid out)
    // @reason: why not (for logs)
    bool nothingAbove(Surface &surface, std::string *reason = nullptr) const noexcept;

    // Clients allocate buffers this output can present directly while fullscreen on it
    void updateScanoutFeedback() noexcept;

    CZWeak<LSurface> m_scanoutFeedbackSurface;
    UInt32 m_scanoutCooldown { 0 };
    UInt32 m_scanoutFailures { 0 }; // In a row, presenting the same window (each doubles the cooldown)
    LScanoutResult m_lastScanoutResult { LScanoutResult::Unsupported };
    std::string m_lastScanoutMessage; // Logged on changes
    bool m_scanoutTried { false };

    SkIRect m_lastRect {}; // See resizeGL()
    SkIRect m_lastViewport {}; // The part rendered on the previous frame (see paintGL(), Zoom)
    CZTransform m_lastTransform { CZTransform::Normal }; // See paintGL()
    bool m_lastOversampling { false }; // Whether the previous frame was oversampled (see paintGL())
    bool m_onlyNewDamage { false }; // The previous frame was cleared (see AccessibilitySettings::OnlyNewDamage())
};

#endif // OUTPUT_H
