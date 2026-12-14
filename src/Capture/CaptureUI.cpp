#include <Capture/CaptureUI.h>
#include <Capture/CaptureMenu.h>
#include <Capture/CaptureSettings.h>
#include <Capture/CanvasNode.h>
#include <Capture/FloatingThumbnail.h>
#include <Capture/MainQueue.h>
#include <Capture/ScreenRecorder.h>
#include <Core/Crystals.h>
#include <Core/Log.h>
#include <Core/CZTimer.h>
#include <Decorations/SSD.h>
#include <Roles/ToplevelRole.h>
#include <Scene/Scene.h>
#include <Seat/Output.h>
#include <Seat/Seat.h>
#include <Louvre/LCompositor.h>
#include <Louvre/Cursor/LCursor.h>
#include <Louvre/Cursor/LCursorSource.h>
#include <Louvre/Cursor/LImageCursorSource.h>
#include <Louvre/Cursor/LShapeCursorSource.h>
#include <Louvre/Roles/LSurface.h>
#include <Louvre/Seat/LKeyboard.h>
#include <Louvre/Seat/LPointer.h>
#include <Louvre/Seat/LSeat.h>
#include <AK/Nodes/AKContainer.h>
#include <AK/Nodes/AKFontIcon.h>
#include <AK/Nodes/AKRoundSolidColor.h>
#include <AK/Nodes/AKSolidColor.h>
#include <AK/Nodes/AKText.h>
#include <AK/Effects/AKBackgroundBlurEffect.h>
#include <Core/Events/CZPointerMoveEvent.h>
#include <Ream/RCore.h>
#include <Ream/RDevice.h>
#include <Ream/RImage.h>
#include <CZ/skia/core/SkPath.h>
#include <CZ/skia/core/SkRRect.h>
#include <drm_fourcc.h>
#include <linux/input-event-codes.h>
#include <array>
#include <cmath>
#include <format>
#include <memory>
#include <unordered_set>

namespace fs = std::filesystem;

namespace
{
    // Look
    constexpr SkColor DimColor        { 0x66000000 };   // Outside the selection (toolbar)
    constexpr SkColor QuickFill       { 0x40C8C8C8 };   // Inside the selection (⇧⌘4)
    constexpr SkColor BorderColor     { 0xE6FFFFFF };
    constexpr SkColor BorderShadow    { 0x66000000 };
    constexpr SkColor HighlightColor  { 0x553D8CFF };   // The window under the pointer
    constexpr SkColor LabelColor      { 0xB3000000 };
    constexpr Int32 HandleSize { 9 };
    constexpr Int32 HandleHit { 10 };                   // Grab distance around handles and edges
    constexpr Int32 MinSelection { 4 };                 // Smaller: not a selection (a click)

    // Toolbar (logical px)
    constexpr Int32 BarHeight { 52 };
    constexpr Int32 BarRadius { 13 };
    constexpr Int32 BarPad { 8 };
    constexpr Int32 BarBottom { 34 };                   // From the bottom of the available area
    constexpr Int32 ModeSize { 40 };
    constexpr Int32 ModeGap { 4 };
    constexpr Int32 SepGap { 10 };
    constexpr Int32 CloseSize { 26 };
    constexpr Int32 OptionsWidth { 92 };
    constexpr Int32 ActionWidth { 84 };
    constexpr Int32 StopWidth { 168 };
    constexpr Int32 ButtonHeight { 32 };

    Int32 CX(const SkIRect &r) noexcept { return r.x() + r.width() / 2; }
    Int32 CY(const SkIRect &r) noexcept { return r.y() + r.height() / 2; }

    bool Pressed(UInt32 a, UInt32 b) noexcept
    {
        auto *kb { seat()->keyboard() };
        return kb->isKeyCodePressed(a) || kb->isKeyCodePressed(b);
    }

    bool CtrlHeld()  noexcept { return Pressed(KEY_LEFTCTRL, KEY_RIGHTCTRL); }
    bool AltHeld()   noexcept { return Pressed(KEY_LEFTALT, KEY_RIGHTALT); }
    bool ShiftHeld() noexcept { return Pressed(KEY_LEFTSHIFT, KEY_RIGHTSHIFT); }
    bool SuperHeld() noexcept { return Pressed(KEY_LEFTMETA, KEY_RIGHTMETA); }

    void SetShape(CZCursorShape shape) noexcept
    {
        auto source { cursor()->source() };
        auto shapeSource { source ? source->asShape() : nullptr };

        if (!shapeSource || shapeSource->shape() != shape)
            cursor()->setSource(LShapeCursorSource::MakeShape(shape));

        cursor()->setVisible(true);
    }

    // A camera, like macOS's window capture cursor
    std::shared_ptr<LImageCursorSource> CameraCursor() noexcept
    {
        static std::shared_ptr<LImageCursorSource> source;

        if (source)
            return source;

        auto ream { RCore::Get() };

        if (!ream)
            return {};

        const auto &formats { ream->mainDevice()->textureFormats().formats() };
        auto format { formats.find(DRM_FORMAT_ABGR8888) };

        if (format == formats.end())
            return {};

        constexpr Int32 S { 64 };
        SkBitmap bitmap;

        if (!bitmap.tryAllocPixels(SkImageInfo::Make(S, S, kRGBA_8888_SkColorType, kPremul_SkAlphaType)))
            return {};

        bitmap.eraseColor(SK_ColorTRANSPARENT);
        SkCanvas c { bitmap };
        SkPaint p;
        p.setAntiAlias(true);

        // Body, with the viewfinder bump
        SkPath body;
        body.addRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(8, 20, 48, 32), 7, 7));
        body.addRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(22, 13, 20, 10), 3, 3));

        p.setStyle(SkPaint::kStroke_Style);
        p.setStrokeWidth(5.f);
        p.setColor(SK_ColorWHITE);
        c.drawPath(body, p);

        p.setStyle(SkPaint::kFill_Style);
        p.setColor(SkColorSetRGB(0x1E, 0x1E, 0x1E));
        c.drawPath(body, p);

        // Lens
        p.setColor(SK_ColorWHITE);
        c.drawCircle(32, 36, 11, p);
        p.setColor(SkColorSetRGB(0x1E, 0x1E, 0x1E));
        c.drawCircle(32, 36, 7.5f, p);
        p.setColor(SkColorSetRGB(0x6E, 0x6E, 0x6E));
        c.drawCircle(30, 34, 2.5f, p);

        RPixelBufferInfo info {};
        info.pixels = static_cast<UInt8*>(bitmap.getPixels());
        info.alphaType = kPremul_SkAlphaType;
        info.format = DRM_FORMAT_ABGR8888;
        info.stride = UInt32(bitmap.rowBytes());
        info.size = SkISize::Make(S, S);

        auto image { RImage::MakeFromPixels(info, *format) };

        if (image)
            source = LImageCursorSource::Make(image, SkIPoint::Make(S / 2, S / 2));

        return source;
    }

    void SetCamera() noexcept
    {
        if (auto camera { CameraCursor() })
        {
            if (cursor()->source().get() != camera.get())
                cursor()->setSource(camera);

            cursor()->setVisible(true);
        }
        else
            SetShape(CZCursorShape::Default);
    }

    // The window (title bar included, without its shadow) in global coordinates
    SkIRect WindowRect(ToplevelRole &toplevel) noexcept
    {
        const LSurface &s { *toplevel.surface() };
        const SkIPoint pos { s.pos() };
        const Int32 titlebar { toplevel.titlebarHeight() };

        if (toplevel.ssd() || titlebar > 0)
            return SkIRect::MakeXYWH(pos.x(), pos.y(), s.size().width(), s.size().height() + titlebar);

        const SkIRect &geo { toplevel.windowGeometry() };

        if (!geo.isEmpty())
            return SkIRect::MakeXYWH(pos.x(), pos.y(), geo.width(), geo.height());

        return SkIRect::MakeXYWH(pos.x(), pos.y(), s.size().width(), s.size().height());
    }

    // The window under the pointer (not the desktop, nor the shell's panels)
    ToplevelRole *WindowAt(SkPoint pos) noexcept
    {
        if (const SSD::Hit hit { SSD::HitAt(pos) }; hit.ssd)
            return &hit.ssd->toplevel();

        LSurface *surface { seat()->surfaceAt(SkIPoint::Make(SkScalarFloorToInt(pos.x()), SkScalarFloorToInt(pos.y()))) };

        if (!surface)
            return nullptr;

        // Its window (a popup's or subsurface's)
        while (surface->parent() && !surface->toplevel())
            surface = surface->parent();

        if (!surface->toplevel() || !surface->mapped() || Crystals::IsDesk(surface) || Crystals::IsShell(surface))
            return nullptr;

        return static_cast<ToplevelRole*>(surface->toplevel());
    }

    Output *OutputAt(SkPoint pos) noexcept
    {
        const SkIPoint p { SkScalarFloorToInt(pos.x()), SkScalarFloorToInt(pos.y()) };

        for (auto *o : compositor()->outputs())
            if (o->rect().contains(p.x(), p.y()))
                return static_cast<Output*>(o);

        return static_cast<Output*>(cursor()->output());
    }

    SkIRect AvailableRect(LOutput &output) noexcept
    {
        SkIRect area { output.availableGeometry() };
        area.offset(output.pos());
        return area.isEmpty() ? output.rect() : area;
    }

    // A rounded label: a text centered in a pill
    struct Label
    {
        Label(SkColor bg, SkScalar fontSize, AKNode *parent) noexcept :
            box(bg, CZBorderRadius::Make(6), parent),
            text("", &box)
        {
            const SkRegion empty;
            box.setInputRegion(&empty);
            box.layout().setPositionType(YGPositionTypeAbsolute);
            box.layout().setAlignItems(YGAlignCenter);
            box.layout().setJustifyContent(YGJustifyCenter);
            text.setFontSize(fontSize);
            text.setTextColor(CZAdaptiveColor(SK_ColorWHITE));
            box.setVisible(false);
        }

        void show(const std::string &str, const SkIRect &rect) noexcept
        {
            text.setText(str);
            box.layout().setPosition(YGEdgeLeft, rect.x());
            box.layout().setPosition(YGEdgeTop, rect.y());
            box.layout().setWidth(rect.width());
            box.layout().setHeight(rect.height());
            box.setVisible(true);
        }

        void hide() noexcept { box.setVisible(false); }

        AKRoundSolidColor box;
        AKText text;
    };

    void Place(AKNode &node, const SkIRect &r) noexcept
    {
        node.layout().setPositionType(YGPositionTypeAbsolute);
        node.layout().setPosition(YGEdgeLeft, r.x());
        node.layout().setPosition(YGEdgeTop, r.y());
        node.layout().setWidth(std::max(0, r.width()));
        node.layout().setHeight(std::max(0, r.height()));
    }

    // A toolbar button
    struct Button
    {
        Button(AKNode *parent) noexcept :
            bg(SK_ColorTRANSPARENT, CZBorderRadius::Make(8), parent)
        {
            const SkRegion empty;
            bg.setInputRegion(&empty);
            bg.layout().setPositionType(YGPositionTypeAbsolute);
            bg.layout().setAlignItems(YGAlignCenter);
            bg.layout().setJustifyContent(YGJustifyCenter);
            bg.layout().setFlexDirection(YGFlexDirectionRow);
            bg.layout().setGap(YGGutterColumn, 4.f);
        }

        AKRoundSolidColor bg;
        std::unique_ptr<AKFontIcon> icon, badge, chevron;
        std::unique_ptr<AKText> text;
        SkIRect rect {};          // Global
        std::string tooltip;
        std::function<void()> action;
        bool selected { false }, hovered { false }, pressed { false }, prominent { false }, enabled { true };
    };

    class UI final : public CZObject
    {
    public:
        UI(CaptureUI::Options &&options) noexcept;
        ~UI();

        CaptureUI::Options opts;
        CaptureUI::Mode mode { CaptureUI::Mode::Selection };
        bool toolbar { false };
        bool dark { false };

        AKContainer root { YGFlexDirectionColumn, false };

        /* Selection */
        SkIRect sel {};                // Global, empty: none
        Output *selOutput { nullptr }; // It stays inside it
        std::array<AKSolidColor, 4> dims { AKSolidColor(CZAdaptiveColor(DimColor)), AKSolidColor(CZAdaptiveColor(DimColor)),
                                           AKSolidColor(CZAdaptiveColor(DimColor)), AKSolidColor(CZAdaptiveColor(DimColor)) };
        AKSolidColor dimAll { CZAdaptiveColor(DimColor) }; // No selection yet (toolbar): the whole screen
        AKSolidColor fill { CZAdaptiveColor(QuickFill) };
        std::array<AKSolidColor, 4> borders { AKSolidColor(CZAdaptiveColor(BorderColor)), AKSolidColor(CZAdaptiveColor(BorderColor)),
                                              AKSolidColor(CZAdaptiveColor(BorderColor)), AKSolidColor(CZAdaptiveColor(BorderColor)) };
        std::array<AKSolidColor, 4> borderShadows { AKSolidColor(CZAdaptiveColor(BorderShadow)), AKSolidColor(CZAdaptiveColor(BorderShadow)),
                                                    AKSolidColor(CZAdaptiveColor(BorderShadow)), AKSolidColor(CZAdaptiveColor(BorderShadow)) };
        std::array<CanvasNode, 8> handles;

        enum class Drag { None, New, Move, Resize };
        Drag drag { Drag::None };
        CZBitset<CZEdge> dragEdges;
        SkPoint dragStart {}, anchor {};
        SkIRect dragStartRect {};

        // ⇧⌘4 modifiers while dragging
        bool spaceHeld { false };
        SkPoint spaceStart {}, spaceAnchor {};
        SkIRect spaceRect {};
        bool shiftLock { false };
        SkPoint shiftStart {};
        SkIRect shiftRect {};
        bool altCenter { false };
        SkPoint center {};

        /* Windows */
        CZWeak<ToplevelRole> hoveredWindow;
        AKRoundSolidColor highlight { HighlightColor, CZBorderRadius::Make(10) };

        /* Labels */
        Label coords { LabelColor, 11.f, &root };
        Label hint { LabelColor, 14.f, &root };
        Label tooltip { LabelColor, 12.f, &root };

        /* Toolbar */
        AKContainer bar { YGFlexDirectionRow, false };
        AKBackgroundBlurEffect barBlur { &bar };
        std::vector<std::unique_ptr<Button>> buttons;
        std::vector<std::unique_ptr<AKSolidColor>> separators;
        SkIRect barRect {};
        Output *barOutput { nullptr };
        Button *optionsButton { nullptr }, *actionButton { nullptr };
        CaptureMenu menu;
        bool barDragging { false };
        SkPoint barDragStart {};
        SkIPoint barOffset {}, barDragOffset {};

        /* Timer */
        CZTimer countdownTimer;
        Int32 countdown { 0 };
        AKContainer countdownBox { YGFlexDirectionColumn, false };
        AKBackgroundBlurEffect countdownBlur { &countdownBox };
        AKText countdownText { "", &countdownBox };
        std::function<void()> countdownAction;

        // Keys pressed while shown: they (and their releases) never reach clients
        std::unordered_set<UInt32> takenKeys;

        SkPoint pointer {};

        void begin() noexcept;
        void setMode(CaptureUI::Mode m) noexcept;
        void buildToolbar() noexcept;
        void layoutToolbar() noexcept;
        void updateButtons() noexcept;
        void updateSelection() noexcept;
        void updateHover() noexcept;
        void updateCursor() noexcept;
        void updateHint() noexcept;
        void showOptions() noexcept;
        void runAction() noexcept;

        void pointerMove(SkPoint pos) noexcept;
        void pointerButton(const CZPointerButtonEvent &e) noexcept;
        bool keyEvent(const CZKeyboardKeyEvent &e) noexcept;

        Button *buttonAt(SkPoint pos) noexcept;
        CZBitset<CZEdge> edgesAt(SkPoint pos) const noexcept;
        void dragSelection(SkPoint pos) noexcept;
        SkIRect clampToOutput(SkIRect r) const noexcept;

        bool screenshotMode() const noexcept
        {
            return mode == CaptureUI::Mode::Screen || mode == CaptureUI::Mode::Window || mode == CaptureUI::Mode::Selection;
        }

        bool selectionMode() const noexcept
        {
            return mode == CaptureUI::Mode::Selection || mode == CaptureUI::Mode::RecordSelection;
        }

        /* Finishing */
        Screenshot::Request screenshotRequest(Screenshot::Kind kind) const noexcept;
        void captureScreens(Output *only) noexcept;
        void captureSelection() noexcept;
        void captureWindow(ToplevelRole &toplevel) noexcept;
        void record(Output *output, const SkIRect &rect) noexcept;
        void withTimer(std::function<void()> action) noexcept;
        void close(bool cancelled) noexcept;
        bool closing { false };
    };

    std::unique_ptr<UI> s_ui;

    // Keys taken by the shortcuts (their releases too)
    std::unordered_set<UInt32> s_shortcutKeys;

    void Destroy() noexcept
    {
        if (s_ui && s_ui->closing)
            s_ui.reset();
    }

    UI::UI(CaptureUI::Options &&options) noexcept : opts(std::move(options))
    {
        dark = GetCompositor()->colorScheme() == CZColorScheme::Dark;
        pointer = cursor()->pos();

        const SkRegion empty;
        root.setInputRegion(&empty);
        root.layout().setPositionType(YGPositionTypeAbsolute);
        root.enableChildrenClipping(false);

        // Bottom to top: the dim, the highlight, the selection, the labels, the toolbar, its menu
        std::vector<AKNode*> nodes;

        for (auto &d : dims) nodes.push_back(&d);
        nodes.push_back(&dimAll);
        nodes.push_back(&highlight);
        nodes.push_back(&fill);
        for (auto &b : borderShadows) nodes.push_back(&b);
        for (auto &b : borders) nodes.push_back(&b);
        for (auto &h : handles) nodes.push_back(&h);

        for (AKNode *n : nodes)
        {
            n->setInputRegion(&empty);
            n->layout().setPositionType(YGPositionTypeAbsolute);
            n->setParent(&root);
            n->setVisible(false);
        }

        for (auto &h : handles)
        {
            h.onDraw = [](SkCanvas &c, SkISize size) {
                SkPaint p;
                p.setAntiAlias(true);
                const SkScalar r { size.width() / 2.f };
                p.setColor(0x80000000);
                c.drawCircle(r, r, r, p);
                p.setColor(SK_ColorWHITE);
                c.drawCircle(r, r, r - 1.5f, p);
            };
        }

        // Labels above the selection
        coords.box.setParent(&root);
        hint.box.setParent(&root);

        bar.setInputRegion(&empty);
        bar.layout().setPositionType(YGPositionTypeAbsolute);
        bar.setParent(&root);
        bar.setVisible(false);
        tooltip.box.setParent(&root);

        countdownBox.setInputRegion(&empty);
        countdownBox.layout().setPositionType(YGPositionTypeAbsolute);
        countdownBox.layout().setAlignItems(YGAlignCenter);
        countdownBox.layout().setJustifyContent(YGJustifyCenter);
        countdownBox.setParent(&root);
        countdownBox.setVisible(false);
        countdownText.setFontSize(64.f);
        countdownText.setFontStyle(SkFontStyle(SkFontStyle::kMedium_Weight, SkFontStyle::kNormal_Width, SkFontStyle::kUpright_Slant));

        countdownTimer.setCallback([this](CZTimer*){
            countdown--;

            if (countdown > 0)
            {
                countdownText.setText(std::to_string(countdown));
                countdownTimer.start(1000);
                return;
            }

            countdownBox.setVisible(false);
            auto action { std::move(countdownAction) };
            countdownAction = nullptr;

            if (action)
                action();
        });

        menu.onHidden = [this]{ updateButtons(); updateCursor(); };

        root.setParent(&GetScene()->captureContent);
    }

    UI::~UI()
    {
        countdownTimer.stop();
        menu.hide();
        menu.setParent(nullptr);
        root.setParent(nullptr);
    }

    void UI::begin() noexcept
    {
        const CaptureSettings settings { CaptureSettings::Load() };

        // While recording, the toolbar only stops it
        if (opts.start == CaptureUI::Options::Start::Toolbar)
        {
            toolbar = true;

            if (!ScreenRecorder::Active())
            {
                const std::string &style { settings.style };
                mode = style == "screen" ? CaptureUI::Mode::Screen : style == "window" ? CaptureUI::Mode::Window :
                       style == "record-screen" ? CaptureUI::Mode::RecordScreen : style == "record-selection" ? CaptureUI::Mode::RecordSelection :
                       CaptureUI::Mode::Selection;

                if (opts.toolbarMode)
                    mode = *opts.toolbarMode;

                // The last portion (if still on a screen)
                if (settings.rememberSelection && settings.lastSelection)
                {
                    const auto &r { *settings.lastSelection };
                    const SkIRect last { SkIRect::MakeXYWH(r[0], r[1], r[2], r[3]) };

                    for (auto *o : compositor()->outputs())
                        if (o->rect().contains(last))
                        {
                            sel = last;
                            selOutput = static_cast<Output*>(o);
                        }
                }
            }

            buildToolbar();
        }
        else
            mode = opts.start == CaptureUI::Options::Start::Window || opts.windowOnly ? CaptureUI::Mode::Window : CaptureUI::Mode::Selection;

        setMode(mode);

        // Nothing under the pointer gets it meanwhile
        seat()->pointer()->setFocus(nullptr);
        pointerMove(cursor()->pos());

        // Its nodes are on no screen yet: Kay can't tell which ones to repaint (it'd only appear with
        // the next frame something else asks for)
        for (auto *o : compositor()->outputs())
            o->repaint();
    }

    void UI::setMode(CaptureUI::Mode m) noexcept
    {
        mode = m;
        drag = Drag::None;

        // Toolbar: a portion selected right away (the last one, or centered)
        if (toolbar && selectionMode() && sel.isEmpty())
        {
            Output *o { barOutput ? barOutput : OutputAt(cursor()->pos()) };

            if (o)
            {
                const SkIRect r { o->rect() };
                sel = SkIRect::MakeXYWH(r.x() + r.width() / 4, r.y() + r.height() / 4, r.width() / 2, r.height() / 2);
                selOutput = o;
            }
        }

        if (!selectionMode())
            coords.hide();

        if (mode != CaptureUI::Mode::Window)
        {
            hoveredWindow.reset();
            highlight.setVisible(false);
        }

        // Remembered for the next time
        if (toolbar && !ScreenRecorder::Active())
        {
            CaptureSettings s { CaptureSettings::Load() };
            const char *style { mode == CaptureUI::Mode::Screen ? "screen" : mode == CaptureUI::Mode::Window ? "window" :
                                mode == CaptureUI::Mode::RecordScreen ? "record-screen" : mode == CaptureUI::Mode::RecordSelection ? "record-selection" : "selection" };

            if (s.style != style)
            {
                s.style = style;
                s.save();
            }
        }

        updateSelection();
        updateButtons();
        updateHover();
        updateHint();
        updateCursor();
    }

    void UI::buildToolbar() noexcept
    {
        buttons.clear();
        separators.clear();
        optionsButton = actionButton = nullptr;

        const SkRegion empty;
        const SkColor fg { dark ? SkColor(0xF2FFFFFF) : SkColor(0xE6000000) };

        const auto makeButton = [&](const char *icon, const char *badge, const std::string &tip, std::function<void()> action) {
            auto b { std::make_unique<Button>(&bar) };

            if (icon)
            {
                b->icon = std::make_unique<AKFontIcon>(icon, 24, &b->bg);
                b->icon->setInputRegion(&empty);
                b->icon->enableReplaceImageColor(true);
                b->icon->setColor(fg);
            }

            // A small record dot over the icon (the recording modes)
            if (badge)
            {
                b->badge = std::make_unique<AKFontIcon>(badge, 11, &b->bg);
                b->badge->setInputRegion(&empty);
                b->badge->enableReplaceImageColor(true);
                b->badge->setColor(fg);
                b->badge->layout().setPositionType(YGPositionTypeAbsolute);
                b->badge->layout().setPosition(YGEdgeRight, 4);
                b->badge->layout().setPosition(YGEdgeBottom, 5);
            }

            b->tooltip = tip;
            b->action = std::move(action);
            buttons.push_back(std::move(b));
            return buttons.back().get();
        };

        const auto makeText = [&](const std::string &title, bool chevron, std::function<void()> action) {
            auto *b { makeButton(nullptr, nullptr, "", std::move(action)) };
            b->text = std::make_unique<AKText>(title, &b->bg);
            b->text->setInputRegion(&empty);
            b->text->setFontSize(13.f);
            b->text->setTextColor(CZAdaptiveColor(fg));

            if (chevron)
            {
                b->chevron = std::make_unique<AKFontIcon>("expand_more", 16, &b->bg);
                b->chevron->setInputRegion(&empty);
                b->chevron->enableReplaceImageColor(true);
                b->chevron->setColor(fg);
            }

            return b;
        };

        const auto separator = [&]{
            auto s { std::make_unique<AKSolidColor>(CZAdaptiveColor(dark ? SkColor(0x33FFFFFF) : SkColor(0x26000000)), &bar) };
            s->setInputRegion(&empty);
            s->layout().setPositionType(YGPositionTypeAbsolute);
            separators.push_back(std::move(s));
        };

        // Close
        auto *close { makeButton("close", nullptr, "Close", [this]{ this->close(true); }) };
        close->icon->setIconFromName("close");
        separator();

        if (ScreenRecorder::Active())
        {
            auto *stop { makeButton("stop_circle", nullptr, "", [this]{
                ScreenRecorder::Stop();
                this->close(true);
            }) };
            stop->icon->setIconFromName("stop_circle");
            stop->icon->setColor(SkColor(0xFFFF453A));
            stop->text = std::make_unique<AKText>("Stop Recording", &stop->bg);
            stop->text->setInputRegion(&empty);
            stop->text->setFontSize(13.f);
            stop->text->setTextColor(CZAdaptiveColor(fg));
            stop->prominent = true;
        }
        else
        {
            makeButton("monitor", nullptr, "Capture Entire Screen", [this]{ setMode(CaptureUI::Mode::Screen); });
            makeButton("web_asset", nullptr, "Capture Selected Window", [this]{ setMode(CaptureUI::Mode::Window); });
            makeButton("highlight_alt", nullptr, "Capture Selected Portion", [this]{ setMode(CaptureUI::Mode::Selection); });
            separator();
            makeButton("monitor", "fiber_manual_record", "Record Entire Screen", [this]{ setMode(CaptureUI::Mode::RecordScreen); });
            makeButton("crop_free", "fiber_manual_record", "Record Selected Portion", [this]{ setMode(CaptureUI::Mode::RecordSelection); });
            separator();
            optionsButton = makeText("Options", true, [this]{ showOptions(); });
            actionButton = makeText("Capture", false, [this]{ runAction(); });
            actionButton->prominent = true;
        }

        barOutput = OutputAt(cursor()->pos());
        layoutToolbar();
        bar.setVisible(true);
    }

    void UI::layoutToolbar() noexcept
    {
        if (!barOutput)
            return;

        // Left to right: close | modes | modes | options, action
        Int32 x { BarPad };
        size_t sepIndex { 0 };
        std::vector<SkIRect> local;

        for (size_t i = 0; i < buttons.size(); i++)
        {
            auto &b { *buttons[i] };
            Int32 w { ModeSize }, h { ModeSize };

            if (i == 0)
                w = h = CloseSize;
            else if (b.text)
            {
                w = b.icon ? StopWidth : b.chevron ? OptionsWidth : ActionWidth;
                h = ButtonHeight;
            }

            local.push_back(SkIRect::MakeXYWH(x, (BarHeight - h) / 2, w, h));
            x += w;

            // A separator after the close button and between the groups
            const bool sepAfter { (i == 0) || (!ScreenRecorder::Active() && (i == 3 || i == 5)) };

            if (sepAfter && sepIndex < separators.size())
            {
                x += SepGap;
                Place(*separators[sepIndex++], SkIRect::MakeXYWH(x, (BarHeight - 28) / 2, 1, 28));
                x += 1 + SepGap;
            }
            else
                x += ModeGap;
        }

        const Int32 width { x - ModeGap + BarPad };
        const SkIRect area { AvailableRect(*barOutput) };
        SkIRect r { SkIRect::MakeXYWH(area.x() + (area.width() - width) / 2 + barOffset.x(),
                                      area.bottom() - BarBottom - BarHeight + barOffset.y(), width, BarHeight) };

        // Kept on its screen
        const SkIRect screen { barOutput->rect() };
        r.offsetTo(std::clamp(r.x(), screen.left(), std::max(screen.left(), screen.right() - r.width())),
                   std::clamp(r.y(), screen.top(), std::max(screen.top(), screen.bottom() - r.height())));
        barRect = r;

        Place(bar, barRect);
        barBlur.setColorScheme(dark ? CZColorScheme::Dark : CZColorScheme::Light);
        barBlur.setRoundRectClip(CZRRect(SkIRect::MakeWH(barRect.width(), barRect.height()), BarRadius, BarRadius, BarRadius, BarRadius));

        for (size_t i = 0; i < buttons.size(); i++)
        {
            Place(buttons[i]->bg, local[i]);
            buttons[i]->rect = local[i].makeOffset(barRect.x(), barRect.y());
        }

        updateButtons();
    }

    void UI::updateButtons() noexcept
    {
        if (buttons.empty())
            return;

        const SkColor hover { dark ? SkColor(0x1FFFFFFF) : SkColor(0x14000000) };
        const SkColor selected { dark ? SkColor(0x40FFFFFF) : SkColor(0x29000000) };
        const SkColor prominent { dark ? SkColor(0x4DFFFFFF) : SkColor(0xFFFFFFFF) };

        // The modes' buttons (in the order they're made)
        if (!ScreenRecorder::Active() && buttons.size() >= 6)
        {
            const CaptureUI::Mode modes[] { CaptureUI::Mode::Screen, CaptureUI::Mode::Window, CaptureUI::Mode::Selection,
                                            CaptureUI::Mode::RecordScreen, CaptureUI::Mode::RecordSelection };

            for (size_t i = 0; i < 5; i++)
                buttons[i + 1]->selected = modes[i] == mode;
        }

        if (actionButton)
        {
            actionButton->text->setText(screenshotMode() ? "Capture" : "Record");

            // Windows are captured by clicking them
            actionButton->enabled = mode != CaptureUI::Mode::Window;
            actionButton->bg.setOpacity(actionButton->enabled ? 1.f : 0.4f);
        }

        for (auto &b : buttons)
        {
            SkColor color { SK_ColorTRANSPARENT };

            if (b->prominent)
                color = b->hovered && b->enabled ? (dark ? SkColor(0x66FFFFFF) : SkColor(0xFFF2F2F2)) : prominent;
            else if (b->selected || (b.get() == optionsButton && menu.shown()))
                color = selected;
            else if (b->hovered)
                color = hover;

            b->bg.setBackgroundColor(color);
        }
    }

    // The selection's nodes
    void UI::updateSelection() noexcept
    {
        const bool editing { toolbar && selectionMode() };
        const bool shown { selectionMode() && !sel.isEmpty() && (editing || drag != Drag::None) };

        fill.setVisible(shown && !editing);

        for (auto &b : borders) b.setVisible(shown);
        for (auto &b : borderShadows) b.setVisible(shown);
        for (auto &h : handles) h.setVisible(shown && editing);

        // Dimmed around it (the toolbar's portion), on its screen
        const bool dim { editing && selOutput };
        dimAll.setVisible(false);

        for (auto &d : dims)
            d.setVisible(dim);

        if (dim)
        {
            const SkIRect o { selOutput->rect() };

            if (sel.isEmpty())
            {
                for (auto &d : dims) d.setVisible(false);
                Place(dimAll, o);
                dimAll.setVisible(true);
            }
            else
            {
                Place(dims[0], SkIRect::MakeLTRB(o.left(), o.top(), o.right(), sel.top()));
                Place(dims[1], SkIRect::MakeLTRB(o.left(), sel.bottom(), o.right(), o.bottom()));
                Place(dims[2], SkIRect::MakeLTRB(o.left(), sel.top(), sel.left(), sel.bottom()));
                Place(dims[3], SkIRect::MakeLTRB(sel.right(), sel.top(), o.right(), sel.bottom()));
            }
        }

        if (!shown)
            return;

        Place(fill, sel);

        // A white line with a dark one outside it (visible over anything)
        const SkIRect &s { sel };
        Place(borders[0], SkIRect::MakeLTRB(s.left(), s.top(), s.right(), s.top() + 1));
        Place(borders[1], SkIRect::MakeLTRB(s.left(), s.bottom() - 1, s.right(), s.bottom()));
        Place(borders[2], SkIRect::MakeLTRB(s.left(), s.top(), s.left() + 1, s.bottom()));
        Place(borders[3], SkIRect::MakeLTRB(s.right() - 1, s.top(), s.right(), s.bottom()));
        Place(borderShadows[0], SkIRect::MakeLTRB(s.left() - 1, s.top() - 1, s.right() + 1, s.top()));
        Place(borderShadows[1], SkIRect::MakeLTRB(s.left() - 1, s.bottom(), s.right() + 1, s.bottom() + 1));
        Place(borderShadows[2], SkIRect::MakeLTRB(s.left() - 1, s.top(), s.left(), s.bottom()));
        Place(borderShadows[3], SkIRect::MakeLTRB(s.right(), s.top(), s.right() + 1, s.bottom()));

        if (editing)
        {
            const Int32 xs[] { s.left(), CX(s), s.right() };
            const Int32 ys[] { s.top(), CY(s), s.bottom() };
            size_t i { 0 };

            for (Int32 yi = 0; yi < 3; yi++)
                for (Int32 xi = 0; xi < 3; xi++)
                {
                    if (xi == 1 && yi == 1)
                        continue;

                    const Int32 size { HandleSize + 2 };
                    Place(handles[i++], SkIRect::MakeXYWH(xs[xi] - size / 2, ys[yi] - size / 2, size, size));
                }
        }
    }

    void UI::updateHint() noexcept
    {
        // Entire screen modes: what a click does, on the screen under the pointer
        if (mode != CaptureUI::Mode::Screen && mode != CaptureUI::Mode::RecordScreen)
        {
            hint.hide();
            return;
        }

        Output *o { OutputAt(pointer) };

        if (!o)
        {
            hint.hide();
            return;
        }

        const SkIRect r { o->rect() };
        const SkIRect box { SkIRect::MakeXYWH(CX(r) - 130, CY(r) - 20, 260, 40) };
        hint.show(mode == CaptureUI::Mode::Screen ? "Click to capture this screen" : "Click to record this screen", box);
    }

    // The window under the pointer (window mode)
    void UI::updateHover() noexcept
    {
        if (mode != CaptureUI::Mode::Window || countdownAction)
        {
            highlight.setVisible(false);
            return;
        }

        // Not over the toolbar
        if (toolbar && (barRect.contains(SkScalarFloorToInt(pointer.x()), SkScalarFloorToInt(pointer.y())) || menu.shown()))
        {
            hoveredWindow.reset();
            highlight.setVisible(false);
            return;
        }

        ToplevelRole *window { WindowAt(pointer) };
        hoveredWindow.reset(window);

        if (!window)
        {
            highlight.setVisible(false);
            return;
        }

        Place(highlight, WindowRect(*window));
        highlight.setVisible(true);
    }

    void UI::updateCursor() noexcept
    {
        const SkIPoint p { SkScalarFloorToInt(pointer.x()), SkScalarFloorToInt(pointer.y()) };

        if (countdownAction)
        {
            SetShape(CZCursorShape::Default);
            return;
        }

        if (menu.shown() || (toolbar && barRect.contains(p.x(), p.y())))
        {
            SetShape(CZCursorShape::Default);
            return;
        }

        switch (mode)
        {
        case CaptureUI::Mode::Screen:
        case CaptureUI::Mode::RecordScreen:
        case CaptureUI::Mode::Window:
            SetCamera();
            return;
        default:
            break;
        }

        // Editing the portion: move inside it, resize on its edges
        if (toolbar && !sel.isEmpty())
        {
            if (drag == Drag::Move)
            {
                SetShape(CZCursorShape::Grabbing);
                return;
            }

            const auto edges { drag == Drag::Resize ? dragEdges : edgesAt(pointer) };

            if (!edges.isEmpty())
            {
                CZCursorShape shape { CZCursorShape::ResizeR };

                if (edges.hasAll(CZEdgeTop | CZEdgeLeft))          shape = CZCursorShape::ResizeTL;
                else if (edges.hasAll(CZEdgeTop | CZEdgeRight))    shape = CZCursorShape::ResizeTR;
                else if (edges.hasAll(CZEdgeBottom | CZEdgeLeft))  shape = CZCursorShape::ResizeBL;
                else if (edges.hasAll(CZEdgeBottom | CZEdgeRight)) shape = CZCursorShape::ResizeBR;
                else if (edges.has(CZEdgeTop))                     shape = CZCursorShape::ResizeT;
                else if (edges.has(CZEdgeBottom))                  shape = CZCursorShape::ResizeB;
                else if (edges.has(CZEdgeLeft))                    shape = CZCursorShape::ResizeL;

                SetShape(shape);
                return;
            }

            if (drag == Drag::None && sel.contains(p.x(), p.y()))
            {
                SetShape(CZCursorShape::Grab);
                return;
            }
        }

        SetShape(CZCursorShape::Crosshair);
    }

    CZBitset<CZEdge> UI::edgesAt(SkPoint pos) const noexcept
    {
        CZBitset<CZEdge> edges;

        if (sel.isEmpty())
            return edges;

        const SkIRect outer { sel.makeOutset(HandleHit, HandleHit) };
        const SkIPoint p { SkScalarFloorToInt(pos.x()), SkScalarFloorToInt(pos.y()) };

        if (!outer.contains(p.x(), p.y()))
            return edges;

        if (std::abs(p.x() - sel.left()) <= HandleHit)   edges.add(CZEdgeLeft);
        if (std::abs(p.x() - sel.right()) <= HandleHit)  edges.add(CZEdgeRight);
        if (std::abs(p.y() - sel.top()) <= HandleHit)    edges.add(CZEdgeTop);
        if (std::abs(p.y() - sel.bottom()) <= HandleHit) edges.add(CZEdgeBottom);

        // Tiny selections: the closest ones
        if (edges.hasAll(CZEdgeLeft | CZEdgeRight))
            edges.remove(std::abs(p.x() - sel.left()) < std::abs(p.x() - sel.right()) ? CZEdgeRight : CZEdgeLeft);

        if (edges.hasAll(CZEdgeTop | CZEdgeBottom))
            edges.remove(std::abs(p.y() - sel.top()) < std::abs(p.y() - sel.bottom()) ? CZEdgeBottom : CZEdgeTop);

        return edges;
    }

    SkIRect UI::clampToOutput(SkIRect r) const noexcept
    {
        if (!selOutput)
            return r;

        if (!r.intersect(selOutput->rect()))
            return {};

        return r;
    }

    Button *UI::buttonAt(SkPoint pos) noexcept
    {
        if (!toolbar)
            return nullptr;

        const SkIPoint p { SkScalarFloorToInt(pos.x()), SkScalarFloorToInt(pos.y()) };

        for (auto &b : buttons)
            if (b->rect.contains(p.x(), p.y()))
                return b.get();

        return nullptr;
    }

    void UI::dragSelection(SkPoint pos) noexcept
    {
        // Kept inside the screen it started on
        if (selOutput)
        {
            const SkRect o { SkRect::Make(selOutput->rect()) };
            pos.fX = std::clamp(pos.x(), o.left(), o.right());
            pos.fY = std::clamp(pos.y(), o.top(), o.bottom());
        }

        switch (drag)
        {
        case Drag::None:
            return;

        case Drag::Move:
        {
            SkIRect r { dragStartRect };
            r.offset(SkScalarRoundToInt(pos.x() - dragStart.x()), SkScalarRoundToInt(pos.y() - dragStart.y()));

            if (selOutput)
            {
                const SkIRect o { selOutput->rect() };
                r.offsetTo(std::clamp(r.x(), o.left(), std::max(o.left(), o.right() - r.width())),
                           std::clamp(r.y(), o.top(), std::max(o.top(), o.bottom() - r.height())));
            }

            sel = r;
            break;
        }

        case Drag::Resize:
        {
            SkIRect r { dragStartRect };
            const Int32 dx { SkScalarRoundToInt(pos.x() - dragStart.x()) }, dy { SkScalarRoundToInt(pos.y() - dragStart.y()) };

            if (dragEdges.has(CZEdgeLeft))   r.fLeft += dx;
            if (dragEdges.has(CZEdgeRight))  r.fRight += dx;
            if (dragEdges.has(CZEdgeTop))    r.fTop += dy;
            if (dragEdges.has(CZEdgeBottom)) r.fBottom += dy;

            r.sort();
            r.fRight = std::max(r.right(), r.left() + 1);
            r.fBottom = std::max(r.bottom(), r.top() + 1);
            sel = clampToOutput(r);
            break;
        }

        case Drag::New:
        {
            // Space held: the whole selection moves (its anchor too)
            if (spaceHeld)
            {
                SkIRect r { spaceRect };
                const SkPoint d { pos - spaceStart };
                r.offset(SkScalarRoundToInt(d.x()), SkScalarRoundToInt(d.y()));
                anchor = spaceAnchor + d;

                if (selOutput)
                {
                    const SkIRect o { selOutput->rect() };
                    const SkIRect moved { r };
                    r.offsetTo(std::clamp(r.x(), o.left(), std::max(o.left(), o.right() - r.width())),
                               std::clamp(r.y(), o.top(), std::max(o.top(), o.bottom() - r.height())));
                    anchor += SkPoint::Make(r.x() - moved.x(), r.y() - moved.y());
                }

                sel = r;
                break;
            }

            SkPoint p { pos };

            // Shift: one side locked (the one that moved the least since)
            if (shiftLock)
            {
                const SkPoint d { pos - shiftStart };

                if (std::abs(d.x()) >= std::abs(d.y()))
                    p.fY = shiftStart.y();
                else
                    p.fX = shiftStart.x();
            }

            SkRect r;

            // Option: from its center
            if (altCenter)
            {
                const SkScalar hw { std::abs(p.x() - center.x()) }, hh { std::abs(p.y() - center.y()) };
                r = SkRect::MakeLTRB(center.x() - hw, center.y() - hh, center.x() + hw, center.y() + hh);
            }
            else
            {
                r = SkRect::MakeLTRB(anchor.x(), anchor.y(), p.x(), p.y());
                r.sort();
            }

            sel = clampToOutput(r.round());
            break;
        }
        }

        updateSelection();
    }

    void UI::pointerMove(SkPoint pos) noexcept
    {
        pointer = pos;

        if (countdownAction)
        {
            updateCursor();
            return;
        }

        if (menu.shown())
        {
            menu.pointerMove(pos);
            updateCursor();
            return;
        }

        // The toolbar, dragged
        if (barDragging)
        {
            barOffset = barDragOffset + SkIPoint::Make(SkScalarRoundToInt(pos.x() - barDragStart.x()), SkScalarRoundToInt(pos.y() - barDragStart.y()));
            layoutToolbar();
            return;
        }

        // Its buttons: hover, tooltips
        if (toolbar)
        {
            Button *over { drag == Drag::None ? buttonAt(pos) : nullptr };
            bool changed { false };

            for (auto &b : buttons)
            {
                const bool h { b.get() == over };

                if (b->hovered != h)
                {
                    b->hovered = h;
                    changed = true;
                }
            }

            if (changed)
            {
                updateButtons();

                if (over && !over->tooltip.empty())
                {
                    const Int32 w { 200 };
                    tooltip.show(over->tooltip, SkIRect::MakeXYWH(CX(over->rect) - w / 2, barRect.top() - 34, w, 24));
                }
                else
                    tooltip.hide();
            }
        }

        if (drag != Drag::None)
            dragSelection(pos);

        // The crosshair's coordinates (in its screen), or the selection's size while dragging
        if (selectionMode() && !toolbar)
        {
            Output *o { OutputAt(pos) };

            if (o)
            {
                const SkIPoint p { SkScalarFloorToInt(pos.x()), SkScalarFloorToInt(pos.y()) };
                const std::string str { drag == Drag::New ? std::format("{}   {}", sel.width(), sel.height())
                                                          : std::format("{}   {}", p.x() - o->pos().x(), p.y() - o->pos().y()) };

                // Lower right of the crosshair, kept on its screen
                SkIRect box { SkIRect::MakeXYWH(p.x() + 14, p.y() + 14, 86, 20) };
                const SkIRect r { o->rect() };

                if (box.right() > r.right()) box.offset(-box.width() - 28, 0);
                if (box.bottom() > r.bottom()) box.offset(0, -box.height() - 28);

                coords.show(str, box);
            }
        }
        else if (toolbar && selectionMode() && drag != Drag::None && !sel.isEmpty())
        {
            const SkIRect box { SkIRect::MakeXYWH(CX(sel) - 50, std::min(sel.bottom() + 10, selOutput ? selOutput->rect().bottom() - 30 : sel.bottom() + 10), 100, 22) };
            coords.show(std::format("{} × {}", sel.width(), sel.height()), box);
        }
        else
            coords.hide();

        updateHover();
        updateHint();
        updateCursor();
    }

    void UI::pointerButton(const CZPointerButtonEvent &e) noexcept
    {
        const SkPoint pos { cursor()->pos() };
        pointer = pos;

        if (countdownAction)
            return;

        if (menu.shown())
        {
            menu.pointerButton(pos, e.pressed);
            return;
        }

        if (e.button != BTN_LEFT)
        {
            // Right click: like Escape (macOS closes on it too while selecting)
            if (e.pressed && e.button == BTN_RIGHT && drag == Drag::None)
                close(true);

            return;
        }

        if (e.pressed)
        {
            // The toolbar's buttons (on release), or dragging it from elsewhere
            if (toolbar && barRect.contains(SkScalarFloorToInt(pos.x()), SkScalarFloorToInt(pos.y())))
            {
                if (Button *b { buttonAt(pos) })
                    b->pressed = true;
                else
                {
                    barDragging = true;
                    barDragStart = pos;
                    barDragOffset = barOffset;
                }

                return;
            }

            switch (mode)
            {
            case CaptureUI::Mode::Screen:
                captureScreens(OutputAt(pos));
                return;

            case CaptureUI::Mode::RecordScreen:
                if (Output *o { OutputAt(pos) })
                    record(o, {});
                return;

            case CaptureUI::Mode::Window:
                return; // On release (Option or Control may be pressed meanwhile)

            default:
                break;
            }

            // Selection: moved, resized, or a new one
            dragStart = pos;
            dragStartRect = sel;
            const auto edges { toolbar ? edgesAt(pos) : CZBitset<CZEdge>() };

            if (!edges.isEmpty())
            {
                drag = Drag::Resize;
                dragEdges = edges;
            }
            else if (toolbar && !sel.isEmpty() && sel.contains(SkScalarFloorToInt(pos.x()), SkScalarFloorToInt(pos.y())))
                drag = Drag::Move;
            else
            {
                drag = Drag::New;
                selOutput = OutputAt(pos);
                anchor = pos;
                sel = SkIRect::MakeXYWH(SkScalarRoundToInt(pos.x()), SkScalarRoundToInt(pos.y()), 0, 0);
                spaceHeld = shiftLock = altCenter = false;

                // Modifiers already held
                if (ShiftHeld()) { shiftLock = true; shiftStart = pos; }
                if (AltHeld()) { altCenter = true; center = pos; }
            }

            updateSelection();
            updateCursor();
            return;
        }

        // Released
        if (barDragging)
        {
            barDragging = false;
            return;
        }

        if (toolbar)
        {
            Button *pressed { nullptr };

            for (auto &b : buttons)
                if (b->pressed)
                {
                    pressed = b.get();
                    b->pressed = false;
                }

            if (pressed)
            {
                if (pressed == buttonAt(pos) && pressed->enabled && pressed->action)
                {
                    auto action { pressed->action };
                    action();
                }

                return;
            }
        }

        if (mode == CaptureUI::Mode::Window)
        {
            if (toolbar && barRect.contains(SkScalarFloorToInt(pos.x()), SkScalarFloorToInt(pos.y())))
                return;

            updateHover();

            if (ToplevelRole *window { hoveredWindow.get() })
                captureWindow(*window);

            return;
        }

        if (drag == Drag::None)
            return;

        const Drag finished { drag };
        drag = Drag::None;

        // A click (no selection): another try
        if (finished == Drag::New && (sel.width() < MinSelection || sel.height() < MinSelection))
        {
            sel = toolbar ? dragStartRect : SkIRect();
            updateSelection();
            updateCursor();
            return;
        }

        if (toolbar)
        {
            // Remembered
            CaptureSettings s { CaptureSettings::Load() };

            if (s.rememberSelection)
            {
                s.lastSelection = std::array<int, 4> { sel.x(), sel.y(), sel.width(), sel.height() };
                s.save();
            }

            coords.hide();
            updateSelection();
            updateCursor();
            return;
        }

        // ⇧⌘4: captured on release
        captureSelection();
    }

    bool UI::keyEvent(const CZKeyboardKeyEvent &e) noexcept
    {
        // Releases of keys pressed before it was shown: the clients that got their press get them
        if (!e.isPressed)
        {
            const bool taken { takenKeys.erase(e.code) > 0 };

            if (e.code == KEY_SPACE && spaceHeld)
            {
                spaceHeld = false;

                // Back to resizing from where it is now
                if (drag == Drag::New)
                {
                    anchor = SkPoint::Make(sel.left() == SkScalarRoundToInt(pointer.x()) ? sel.right() : sel.left(),
                                           sel.top() == SkScalarRoundToInt(pointer.y()) ? sel.bottom() : sel.top());
                    center = SkPoint::Make(CX(sel), CY(sel));
                }
            }
            else if ((e.code == KEY_LEFTSHIFT || e.code == KEY_RIGHTSHIFT) && !ShiftHeld())
                shiftLock = false;
            else if ((e.code == KEY_LEFTALT || e.code == KEY_RIGHTALT) && !AltHeld())
            {
                if (altCenter && drag == Drag::New)
                {
                    // The corner opposite to the pointer stays
                    anchor = SkPoint::Make(pointer.x() >= center.x() ? sel.left() : sel.right(),
                                           pointer.y() >= center.y() ? sel.top() : sel.bottom());
                }

                altCenter = false;
            }

            if (drag == Drag::New)
                dragSelection(pointer);

            return taken;
        }

        takenKeys.insert(e.code);

        if (e.isRepeat)
            return true;

        // Escape: the menu, the countdown, then the whole interface
        if (e.code == KEY_ESC)
        {
            if (menu.shown())
                menu.hide();
            else
                close(true);

            return true;
        }

        if (countdownAction)
            return true;

        switch (e.code)
        {
        case KEY_SPACE:
            if (drag == Drag::New)
            {
                // Moves the selection while held
                spaceHeld = true;
                spaceStart = pointer;
                spaceRect = sel;
                spaceAnchor = anchor;
            }
            else if (!toolbar && !opts.selectionOnly && !opts.windowOnly && drag == Drag::None)
            {
                // Switches between a portion and windows
                setMode(mode == CaptureUI::Mode::Window ? CaptureUI::Mode::Selection : CaptureUI::Mode::Window);
            }
            break;

        case KEY_LEFTSHIFT:
        case KEY_RIGHTSHIFT:
            if (drag == Drag::New && !shiftLock)
            {
                shiftLock = true;
                shiftStart = pointer;
            }
            break;

        case KEY_LEFTALT:
        case KEY_RIGHTALT:
            if (drag == Drag::New && !altCenter)
            {
                altCenter = true;
                center = SkPoint::Make(CX(sel), CY(sel));
                dragSelection(pointer);
            }
            break;

        case KEY_ENTER:
        case KEY_KPENTER:
            if (toolbar)
                runAction();
            break;

        default:
            break;
        }

        return true;
    }

    void UI::showOptions() noexcept
    {
        using Item = CaptureMenu::Item;
        const CaptureSettings s { CaptureSettings::Load() };
        std::vector<Item> items;

        const auto update = [](std::function<void(CaptureSettings&)> change) {
            return [change]{
                CaptureSettings settings { CaptureSettings::Load() };
                change(settings);

                if (!settings.save())
                    Log(CZError, CZLN, "Couldn't save {}", CaptureSettings::FilePath().string());
            };
        };

        const fs::path desktop { CaptureSettings::DesktopDir() }, documents { CaptureSettings::DocumentsDir() };
        const fs::path location { s.locationDir() };
        const bool file { s.target != CaptureSettings::Target::Clipboard };
        const bool recording { !screenshotMode() };

        items.push_back(Item::MakeHeader("Save to"));
        items.push_back({ .title = "Desktop", .checked = (file || recording) && location == desktop,
                          .action = update([](CaptureSettings &c){ c.location.clear(); c.target = CaptureSettings::Target::File; }) });
        items.push_back({ .title = "Documents", .checked = (file || recording) && location == documents,
                          .action = update([documents](CaptureSettings &c){ c.location = documents.string(); c.target = CaptureSettings::Target::File; }) });

        if (screenshotMode())
            items.push_back({ .title = "Clipboard", .checked = s.target == CaptureSettings::Target::Clipboard,
                              .action = update([](CaptureSettings &c){ c.target = CaptureSettings::Target::Clipboard; }) });

        items.push_back({ .title = "Open With Default App", .checked = s.target == CaptureSettings::Target::Preview,
                          .action = update([](CaptureSettings &c){ c.target = CaptureSettings::Target::Preview; }) });

        // Somewhere else (set with cz-screencapture defaults write location ...)
        if (location != desktop && location != documents)
            items.push_back({ .title = location.filename().string(), .checked = true, .enabled = false });

        items.push_back(Item::MakeSeparator());
        items.push_back(Item::MakeHeader("Timer"));

        for (int t : { 0, 5, 10 })
            items.push_back({ .title = t == 0 ? "None" : std::format("{} Seconds", t), .checked = s.timer == t,
                              .action = update([t](CaptureSettings &c){ c.timer = t; }) });

        if (recording)
        {
            items.push_back(Item::MakeSeparator());
            items.push_back(Item::MakeHeader("Microphone"));
            items.push_back({ .title = "None", .checked = !s.audio, .action = update([](CaptureSettings &c){ c.audio = false; }) });
            items.push_back({ .title = "Default Microphone", .checked = s.audio, .action = update([](CaptureSettings &c){ c.audio = true; }) });

            items.push_back(Item::MakeSeparator());
            items.push_back(Item::MakeHeader("Frame Rate"));

            for (int fps : { 30, 60, 0 })
                items.push_back({ .title = fps == 0 ? "Screen Refresh Rate" : std::format("{} fps", fps), .checked = s.frameRate == fps,
                                  .action = update([fps](CaptureSettings &c){ c.frameRate = fps; }) });
        }

        items.push_back(Item::MakeSeparator());
        items.push_back(Item::MakeHeader("Options"));
        items.push_back({ .title = "Show Floating Thumbnail", .checked = s.showThumbnail,
                          .action = update([](CaptureSettings &c){ c.showThumbnail = !c.showThumbnail; }) });
        items.push_back({ .title = "Remember Last Selection", .checked = s.rememberSelection,
                          .action = update([](CaptureSettings &c){ c.rememberSelection = !c.rememberSelection; }) });

        if (recording)
            items.push_back({ .title = "Show Mouse Clicks", .checked = s.showClicks,
                              .action = update([](CaptureSettings &c){ c.showClicks = !c.showClicks; }) });
        else
            items.push_back({ .title = "Show Mouse Pointer", .checked = s.showCursor,
                              .action = update([](CaptureSettings &c){ c.showCursor = !c.showCursor; }) });

        const SkPoint anchorPos { SkScalar(optionsButton ? optionsButton->rect.left() : barRect.left()), SkScalar(barRect.top() - 6) };
        tooltip.hide();
        menu.show(std::move(items), anchorPos, true, barOutput ? barOutput->rect() : barRect);
        updateButtons();
        updateCursor();
    }

    void UI::runAction() noexcept
    {
        switch (mode)
        {
        case CaptureUI::Mode::Screen:
            captureScreens(nullptr);
            break;
        case CaptureUI::Mode::Selection:
            if (!sel.isEmpty())
                captureSelection();
            break;
        case CaptureUI::Mode::RecordScreen:
            record(barOutput ? barOutput : OutputAt(pointer), {});
            break;
        case CaptureUI::Mode::RecordSelection:
            if (!sel.isEmpty() && selOutput)
                record(selOutput, sel);
            break;
        case CaptureUI::Mode::Window:
            if (ToplevelRole *w { hoveredWindow.get() })
                captureWindow(*w);
            break;
        }
    }

    Screenshot::Request UI::screenshotRequest(Screenshot::Kind kind) const noexcept
    {
        // Control held: to the clipboard
        const bool clipboard { opts.clipboard || CtrlHeld() };
        Screenshot::Request req;

        if (opts.request)
        {
            req = *opts.request;

            if (clipboard)
            {
                req.dest = Screenshot::Dest::Clipboard;
                req.files.clear();
            }
        }
        else
            req = Screenshot::FromSettings(kind, clipboard);

        req.kind = kind;

        if (kind == Screenshot::Kind::Window)
            req.cursor = false;

        auto done { opts.done };
        req.done = [done](const Screenshot::Result &r) {
            if (done)
                done(r);
        };

        return req;
    }

    // From the toolbar: after its timer, if set
    void UI::withTimer(std::function<void()> action) noexcept
    {
        const int timer { toolbar ? CaptureSettings::Load().timer : 0 };

        if (timer <= 0)
        {
            action();
            return;
        }

        // Only the countdown is shown meanwhile
        menu.hide();
        bar.setVisible(false);
        tooltip.hide();
        hint.hide();
        coords.hide();
        highlight.setVisible(false);

        for (auto &h : handles) h.setVisible(false);

        countdown = timer;
        countdownAction = std::move(action);

        Output *o { barOutput ? barOutput : OutputAt(pointer) };

        if (o)
        {
            const SkIRect r { o->rect() };
            const Int32 size { 140 };
            Place(countdownBox, SkIRect::MakeXYWH(CX(r) - size / 2, CY(r) - size / 2, size, size));
            countdownBlur.setColorScheme(dark ? CZColorScheme::Dark : CZColorScheme::Light);
            countdownBlur.setRoundRectClip(CZRRect(SkIRect::MakeWH(size, size), 24, 24, 24, 24));
            countdownText.setTextColor(CZAdaptiveColor(dark ? SK_ColorWHITE : SkColor(0xE6000000)));
            countdownText.setText(std::to_string(countdown));
            countdownBox.setVisible(true);
        }

        countdownTimer.start(1000);
        updateCursor();
    }

    void UI::captureScreens(Output *only) noexcept
    {
        withTimer([this, name = only ? only->name() : std::string()]{
            auto req { screenshotRequest(Screenshot::Kind::Screens) };

            if (!name.empty())
                req.outputs = { name };

            close(false);
            Screenshot::Take(std::move(req));
        });
    }

    void UI::captureSelection() noexcept
    {
        withTimer([this, rect = sel]{
            auto req { screenshotRequest(Screenshot::Kind::Rect) };
            req.rect = rect;
            close(false);
            Screenshot::Take(std::move(req));
        });
    }

    void UI::captureWindow(ToplevelRole &toplevel) noexcept
    {
        // Option-click: without its shadow
        const bool noShadow { AltHeld() };

        withTimer([this, window = CZWeak<ToplevelRole>(&toplevel), noShadow]{
            if (!window)
            {
                close(true);
                return;
            }

            auto req { screenshotRequest(Screenshot::Kind::Window) };
            req.window.reset(window.get());

            if (noShadow)
                req.shadow = false;

            close(false);
            Screenshot::Take(std::move(req));
        });
    }

    void UI::record(Output *output, const SkIRect &rect) noexcept
    {
        if (!output)
            return;

        // Remembered
        if (!rect.isEmpty())
        {
            CaptureSettings s { CaptureSettings::Load() };

            if (s.rememberSelection)
            {
                s.lastSelection = std::array<int, 4> { rect.x(), rect.y(), rect.width(), rect.height() };
                s.save();
            }
        }

        withTimer([this, name = output->name(), rect]{
            auto req { ScreenRecorder::FromSettings() };
            req.output = name;
            req.rect = rect;

            if (!opts.recordingFile.empty())
            {
                req.file = opts.recordingFile;
                req.thumbnail = false;
            }

            auto done { opts.done };
            req.done = [done](const Screenshot::Result &r) {
                if (done)
                    done(r);
            };

            close(false);
            ScreenRecorder::Start(std::move(req));
        });
    }

    void UI::close(bool cancelled) noexcept
    {
        if (closing)
            return;

        closing = true;
        countdownTimer.stop();
        countdownAction = nullptr;
        menu.hide();
        root.setVisible(false);

        auto cb { cancelled ? std::move(opts.cancelled) : nullptr };

        // Destroyed once out of its own callbacks
        MainQueue::Post([]{ Destroy(); });

        // The pointer back to whatever is under it
        SetShape(CZCursorShape::Default);
        CZPointerMoveEvent e;
        seat()->pointer()->pointerMoveEvent(e);

        if (cb)
            cb();
    }
}

void CaptureUI::Begin(Options options) noexcept
{
    if (s_ui && !s_ui->closing)
        s_ui->close(true);

    s_ui.reset();
    s_ui = std::make_unique<UI>(std::move(options));
    s_ui->begin();
}

void CaptureUI::Cancel() noexcept
{
    if (s_ui)
        s_ui->close(true);
}

bool CaptureUI::Active() noexcept
{
    return s_ui && !s_ui->closing;
}

bool CaptureUI::KeyEvent(const CZKeyboardKeyEvent &e) noexcept
{
    if (!Active())
        return false;

    return s_ui->keyEvent(e);
}

bool CaptureUI::PointerMove(SkPoint pos) noexcept
{
    if (!Active())
        return false;

    s_ui->pointerMove(pos);
    return true;
}

bool CaptureUI::PointerButton(const CZPointerButtonEvent &e) noexcept
{
    if (!Active())
        return false;

    s_ui->pointerButton(e);
    return true;
}

void CaptureUI::RecordingChanged() noexcept
{
    // The toolbar shown while recording only stops it
    if (Active() && s_ui->toolbar)
        Cancel();
}

void CaptureUI::Clear() noexcept
{
    if (s_ui)
    {
        s_ui->opts.cancelled = nullptr;
        s_ui->opts.done = nullptr;
        s_ui->close(true);
    }

    s_ui.reset();
}

bool CaptureUI::ShortcutKey(const CZKeyboardKeyEvent &e) noexcept
{
    // The release of a key taken
    if (!e.isPressed)
        return s_shortcutKeys.erase(e.code) > 0;

    if (s_shortcutKeys.contains(e.code))
        return true; // Repeats

    const bool super { SuperHeld() }, shift { ShiftHeld() }, ctrl { CtrlHeld() };

    // ⌃⌘Esc: stops recording
    if (e.code == KEY_ESC && super && ctrl && ScreenRecorder::Active())
    {
        s_shortcutKeys.insert(e.code);
        ScreenRecorder::Stop();
        return true;
    }

    // Print Screen: like ⇧⌘3 (Control: to the clipboard)
    if (e.code == KEY_SYSRQ || e.code == KEY_PRINT)
    {
        s_shortcutKeys.insert(e.code);
        Screenshot::Take(Screenshot::FromSettings(Screenshot::Kind::Screens, ctrl));
        return true;
    }

    if (!super || !shift)
        return false;

    switch (e.code)
    {
    case KEY_3:
        s_shortcutKeys.insert(e.code);
        Screenshot::Take(Screenshot::FromSettings(Screenshot::Kind::Screens, ctrl));
        return true;

    case KEY_4:
        s_shortcutKeys.insert(e.code);
        Begin({ .start = Options::Start::Selection, .clipboard = ctrl });
        return true;

    case KEY_5:
        s_shortcutKeys.insert(e.code);

        // Shown again: closes it
        if (Active() && s_ui->toolbar)
            Cancel();
        else
            Begin({ .start = Options::Start::Toolbar, .clipboard = ctrl });

        return true;

    default:
        return false;
    }
}
