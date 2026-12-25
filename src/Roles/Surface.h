#ifndef SURFACE_H
#define SURFACE_H

#include <Louvre/Roles/LSurface.h>
#include <Core/Types.h>
#include <Core/Log.h>
#include <Scene/SurfaceView.h>

class Surface final : public LSurface
{
public:
    Surface(const void *params) noexcept : LSurface(params)
    {
        log = Log.newWithContext("Surface");
        log(CZTrace, CZLN, "Surface created");
        initWorkspaceClip();
    };

    void damageChanged() override;
    void opaqueRegionChanged() override;
    void invisibleRegionChanged() override;
    void inputRegionChanged() override;

    void bufferSizeChanged() override;
    void sizeChanged() override;
    void srcRectChanged() override;
    void bufferScaleChanged() override;
    void bufferTransformChanged() override;

    void roleChanged() noexcept override;
    void parentChanged() noexcept override;
    void mappingChanged() override;
    void prefersVSyncChanged() override;
    void appMenuChanged() override;

    void raised() noexcept override;
    void layerChanged() noexcept override;

private:
    void initWorkspaceClip() noexcept;
public:

    /**
     * @brief Sets the parent of a parentless surface's view (e.g. its layer's container, see
     *        Scene::containerFor()), or none.
     *
     * A window's view goes inside workspaceClip, which goes there instead.
     */
    void setRootParent(AKNode *container) noexcept;

    /**
     * @brief Holds a window's view (see setRootParent()): while its output switches workspaces,
     *        it covers its workspace (Workspaces::workspaceRect()) and clips the window to it, so
     *        what's off its workspace (past the screen's edges) isn't seen sliding in. Otherwise it
     *        doesn't clip (a window may span several outputs). See SurfaceView::syncPos().
     *
     * Declared before the view: destroyed after it.
     */
    AKContainer workspaceClip;
    SurfaceView view { *this };
    CZLogger log;
};

#endif // SURFACE_H
