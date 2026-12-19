#include <Capture/FloatingThumbnail.h>
#include <Capture/CaptureMenu.h>
#include <Capture/CaptureSettings.h>
#include <Capture/CanvasNode.h>
#include <Capture/Screenshot.h>
#include <Capture/MainQueue.h>
#include <Core/Crystals.h>
#include <Core/Log.h>
#include <Core/CZTimer.h>
#include <Core/CZLinearAnimation.h>
#include <Core/CZEase.h>
#include <Scene/Scene.h>
#include <Seat/Output.h>
#include <Louvre/LCompositor.h>
#include <Louvre/LLauncher.h>
#include <Louvre/Cursor/LCursor.h>
#include <Louvre/Seat/LClipboard.h>
#include <Louvre/Seat/LSeat.h>
#include <CZ/skia/core/SkImage.h>
#include <CZ/skia/core/SkMaskFilter.h>
#include <CZ/skia/core/SkBlurTypes.h>
#include <CZ/skia/core/SkRRect.h>
#include <linux/input-event-codes.h>
#include <fstream>
#include <memory>
#include <thread>

namespace fs = std::filesystem;

namespace
{
    // Metrics (logical px), after macOS's
    constexpr SkScalar MaxWidth { 210.f };
    constexpr SkScalar MaxHeight { 150.f };
    constexpr Int32 Margin { 18 };       // From the screen's edges
    constexpr Int32 ShadowPad { 16 };    // Room around it for its shadow
    constexpr SkScalar Border { 3.f };
    constexpr SkScalar Radius { 7.f };

    // Timing
    constexpr UInt32 VisibleMs { 5000 };
    constexpr UInt32 SlideMs { 260 };
    constexpr SkScalar SwipeDistance { 40.f }; // Dragged this far right: dismissed
    constexpr SkScalar DragThreshold { 4.f };

    std::string MimeType(const fs::path &path) noexcept
    {
        std::string ext { path.extension().string() };

        for (auto &c : ext)
            c = char(std::tolower((unsigned char)c));

        if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
        if (ext == ".webp") return "image/webp";
        if (ext == ".tiff") return "image/tiff";
        if (ext == ".bmp") return "image/bmp";
        if (ext == ".gif") return "image/gif";
        if (ext == ".mov") return "video/quicktime";
        if (ext == ".mp4") return "video/mp4";
        return "image/png";
    }

    std::string FileUri(const fs::path &path) noexcept
    {
        static constexpr char hex[] { "0123456789ABCDEF" };
        std::string uri { "file://" };

        for (unsigned char c : path.string())
        {
            if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~')
                uri += char(c);
            else
            {
                uri += '%';
                uri += hex[c >> 4];
                uri += hex[c & 15];
            }
        }

        return uri;
    }

    class Thumbnail final : public CZObject
    {
    public:
        Thumbnail(FloatingThumbnail::Item &&item) noexcept;
        ~Thumbnail();

        FloatingThumbnail::Item item;
        bool finished { false };

        // How it goes away: saved where it is (or elsewhere), or not at all
        enum class End { Save, Discard, Clipboard };
        void finish(End end, const fs::path &saveTo = {}) noexcept;

        // Slides out to the right, then finishes
        void dismiss() noexcept;

        bool pointerMove(SkPoint pos) noexcept;
        bool pointerButton(const CZPointerButtonEvent &e, SkPoint pos) noexcept;
        void showMenu(SkPoint pos) noexcept;

        void place() noexcept;
        void applyOffset() noexcept;

        AKContainer root { YGFlexDirectionColumn, false };
        CanvasNode image { &root };
        CaptureMenu menu;

        SkIRect home {};        // Where it rests (global), shadow included
        SkIRect thumbRect {};   // The thumbnail itself (global), at rest
        SkScalar offsetX { 0 }, offsetY { 0 };

        CZTimer hideTimer;
        CZLinearAnimation slide;
        SkScalar slideFrom { 0 }, slideTo { 0 }, slideFromY { 0 };
        bool slidingOut { false };

        bool hovered { false };
        bool pressed { false }, dragging { false };
        SkPoint pressPos {};
        SkScalar pressOffsetX { 0 }, pressOffsetY { 0 };
    };

    std::unique_ptr<Thumbnail> s_thumb;

    // The screens showing @p rect (global). Kay repaints those its nodes were on, but a new one is on
    // none yet, and the slide's frames must be asked for: it'd only show with the next frame
    // something else asks for (e.g. moving the pointer)
    void Repaint(const SkIRect &rect) noexcept
    {
        for (auto *o : compositor()->outputs())
            if (SkIRect::Intersects(o->rect(), rect.makeOutset(Margin + 40, Margin + 40)))
                o->repaint();
    }

    // Finished ones are destroyed later (never from their own callbacks)
    void Collect() noexcept
    {
        if (s_thumb && s_thumb->finished)
            s_thumb.reset();
    }

    Thumbnail::Thumbnail(FloatingThumbnail::Item &&it) noexcept : item(std::move(it))
    {
        root.setPassive();
        root.layout().setPositionType(YGPositionTypeAbsolute);
        root.setParent(&GetScene()->captureContent);

        image.layout().setPositionType(YGPositionTypeAbsolute);
        image.layout().setPosition(YGEdgeLeft, 0);
        image.layout().setPosition(YGEdgeTop, 0);

        auto preview { item.preview.asImage() };
        const bool video { item.video };

        image.onDraw = [preview, video](SkCanvas &c, SkISize size) {
            const SkRect frame { SkRect::MakeXYWH(ShadowPad, ShadowPad, size.width() - 2 * ShadowPad, size.height() - 2 * ShadowPad) };
            const SkRRect outer { SkRRect::MakeRectXY(frame, Radius, Radius) };

            // Shadow
            SkPaint shadow;
            shadow.setAntiAlias(true);
            shadow.setColor(SkColorSetA(SK_ColorBLACK, 90));
            shadow.setMaskFilter(SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, 6.f));
            c.drawRRect(outer.makeOffset(0, 3), shadow);

            // White frame
            SkPaint white;
            white.setAntiAlias(true);
            white.setColor(SK_ColorWHITE);
            c.drawRRect(outer, white);

            // The image, inside it
            const SkRect inner { frame.makeInset(Border, Border) };
            c.save();
            c.clipRRect(SkRRect::MakeRectXY(inner, Radius - Border, Radius - Border), true);

            SkPaint checker; // Transparent parts (a window's shadow) over light gray
            checker.setColor(SkColorSetRGB(0xEE, 0xEE, 0xEE));
            c.drawRect(inner, checker);
            c.drawImageRect(preview, inner, SkSamplingOptions(SkCubicResampler::Mitchell()));

            // Recordings: a play badge
            if (video)
            {
                SkPaint badge;
                badge.setAntiAlias(true);
                badge.setColor(SkColorSetA(SK_ColorBLACK, 140));
                const SkPoint ctr { inner.centerX(), inner.centerY() };
                c.drawCircle(ctr, 18.f, badge);

                SkPath play;
                play.moveTo(ctr.x() - 6.f, ctr.y() - 9.f);
                play.lineTo(ctr.x() + 10.f, ctr.y());
                play.lineTo(ctr.x() - 6.f, ctr.y() + 9.f);
                play.close();
                badge.setColor(SK_ColorWHITE);
                c.drawPath(play, badge);
            }

            c.restore();
        };

        menu.onHidden = [this]{
            if (!hovered && !pressed && !slidingOut && !finished)
                hideTimer.start(VisibleMs);
        };

        hideTimer.setCallback([this](CZTimer*){
            if (menu.shown() || hovered || pressed)
                return;

            dismiss();
        });

        slide.setDuration(SlideMs);
        slide.onUpdate.subscribe(this, [this](CZAnimation *a){
            const SkScalar t { SkScalar(CZEase::OutCubic(a->value())) };
            offsetX = slideFrom + (slideTo - slideFrom) * t;

            if (!slidingOut)
                offsetY = slideFromY * (1.f - t);

            applyOffset();
        });
        slide.onFinish.subscribe(this, [this](CZAnimation*){
            if (slidingOut)
                finish(End::Save);
        });

        place();

        // Slides in from the right
        slideFrom = offsetX = SkScalar(home.width() + Margin);
        slideTo = 0;
        applyOffset();
        slide.start();
        hideTimer.start(VisibleMs);
    }

    Thumbnail::~Thumbnail()
    {
        hideTimer.stop();
        menu.hide();
        menu.setParent(nullptr);
        root.setParent(nullptr);
        Repaint(home);
    }

    void Thumbnail::place() noexcept
    {
        LOutput *output { cursor()->output() };

        if (!output && !compositor()->outputs().empty())
            output = compositor()->outputs().front();

        if (!output)
            return;

        // Fitted, keeping its proportions
        const SkScalar w { SkScalar(std::max(1, item.preview.width())) }, h { SkScalar(std::max(1, item.preview.height())) };
        const SkScalar k { std::min(MaxWidth / w, MaxHeight / h) };
        const Int32 tw { std::max(40, SkScalarRoundToInt(w * k + 2 * Border)) };
        const Int32 th { std::max(30, SkScalarRoundToInt(h * k + 2 * Border)) };

        // Bottom-right corner, inside the room left by the panels
        SkIRect area { output->availableGeometry() };
        area.offset(output->pos());

        if (area.isEmpty())
            area = output->rect();

        thumbRect = SkIRect::MakeXYWH(area.right() - Margin - tw, area.bottom() - Margin - th, tw, th);
        home = thumbRect.makeOutset(ShadowPad, ShadowPad);

        root.layout().setWidth(home.width());
        root.layout().setHeight(home.height());
        image.layout().setWidth(home.width());
        image.layout().setHeight(home.height());
        image.redraw();
    }

    void Thumbnail::applyOffset() noexcept
    {
        root.layout().setPosition(YGEdgeLeft, home.x() + SkScalarRoundToInt(offsetX));
        root.layout().setPosition(YGEdgeTop, home.y() + SkScalarRoundToInt(offsetY));
        Repaint(home);
    }

    void Thumbnail::dismiss() noexcept
    {
        if (slidingOut || finished)
            return;

        menu.hide();
        hideTimer.stop();
        slidingOut = true;
        slide.pause();
        slideFrom = offsetX;
        slideTo = SkScalar(home.width() + Margin + 40);
        slide.reset();
    }

    void Thumbnail::finish(End end, const fs::path &saveTo) noexcept
    {
        if (finished)
            return;

        finished = true;
        hideTimer.stop();
        menu.hide();
        root.setVisible(false);

        const bool unsaved { !item.data.empty() };
        bool saved { false };

        if (end == End::Clipboard)
        {
            // Copied (its data, or the file's), never saved
            std::string data { item.data };

            if (data.empty())
            {
                std::ifstream in { item.path, std::ios::binary };
                data.assign(std::istreambuf_iterator<char>(in), {});
            }

            if (!data.empty())
                seat()->clipboard()->setContent({ { MimeType(item.path), data } });

            // Recordings were saved already: moved out of the way? They stay (like macOS keeps them)
            saved = !unsaved;
        }
        else if (end == End::Discard)
        {
            std::error_code ec;

            if (!unsaved)
                fs::remove(item.path, ec);
        }
        else
        {
            fs::path path { item.path };

            if (!saveTo.empty())
            {
                std::error_code ec;
                fs::create_directories(saveTo, ec);
                path = Screenshot::FreePath(saveTo, item.path.stem().string(), item.path.extension().string().substr(1));

                // Already saved (a recording): moved there
                if (!unsaved)
                {
                    fs::rename(item.path, path, ec);

                    if (ec)
                    {
                        fs::copy_file(item.path, path, ec);

                        if (!ec)
                            fs::remove(item.path, ec);
                    }

                    if (ec)
                        path = item.path;
                }
            }

            saved = !unsaved || Screenshot::WriteFile(path, item.data);

            if (!saved)
                Log(CZError, CZLN, "Screenshot not saved to {}", path.string());

            item.path = path;

            if (saved && item.open)
                Screenshot::Open(path.string(), item.openWith);
        }

        item.data.clear();

        if (item.done)
            item.done(saved);

        // Destroyed once out of its callbacks
        MainQueue::Post([]{ Collect(); });
    }

    bool Thumbnail::pointerMove(SkPoint pos) noexcept
    {
        if (finished)
            return false;

        if (menu.shown())
        {
            menu.pointerMove(pos);
            return true;
        }

        if (pressed)
        {
            const SkPoint d { pos - pressPos };

            if (!dragging && d.length() > DragThreshold)
            {
                dragging = true;
                slide.pause();
            }

            if (dragging)
            {
                offsetX = pressOffsetX + d.x();
                offsetY = pressOffsetY + d.y();
                applyOffset();
            }

            return true;
        }

        SkIRect current { thumbRect };
        current.offset(SkScalarRoundToInt(offsetX), SkScalarRoundToInt(offsetY));
        const bool over { !slidingOut && current.contains(SkScalarFloorToInt(pos.x()), SkScalarFloorToInt(pos.y())) };

        if (over != hovered)
        {
            hovered = over;

            // Stays while the pointer is over it
            if (hovered)
                hideTimer.stop();
            else
                hideTimer.start(VisibleMs);
        }

        return over;
    }

    bool Thumbnail::pointerButton(const CZPointerButtonEvent &e, SkPoint pos) noexcept
    {
        if (finished)
            return false;

        if (menu.shown())
        {
            menu.pointerButton(pos, e.pressed);
            return true;
        }

        if (e.pressed)
        {
            if (!pointerMove(pos))
                return false;

            if (e.button == BTN_RIGHT)
            {
                showMenu(pos);
                return true;
            }

            if (e.button != BTN_LEFT)
                return true;

            pressed = true;
            dragging = false;
            pressPos = pos;
            pressOffsetX = offsetX;
            pressOffsetY = offsetY;
            hideTimer.stop();
            return true;
        }

        if (!pressed)
            return pointerMove(pos);

        pressed = false;

        if (dragging)
        {
            dragging = false;

            // Swiped right: saved now
            if (offsetX > SwipeDistance)
            {
                dismiss();
                return true;
            }

            // Back in place
            slidingOut = false;
            slideFrom = offsetX;
            slideFromY = offsetY;
            slideTo = 0;
            slide.reset();
            hideTimer.start(VisibleMs);
            return true;
        }

        // Clicked: saved and opened
        item.open = true;
        finish(End::Save);
        return true;
    }

    void Thumbnail::showMenu(SkPoint pos) noexcept
    {
        hideTimer.stop();

        using Item = CaptureMenu::Item;
        std::vector<Item> items;
        const fs::path dir { item.path.parent_path() };
        const fs::path desktop { CaptureSettings::DesktopDir() }, documents { CaptureSettings::DocumentsDir() };

        items.push_back({ .title = "Save to Desktop", .checked = dir == desktop, .action = [this, desktop]{ finish(End::Save, desktop); } });
        items.push_back({ .title = "Save to Documents", .checked = dir == documents, .action = [this, documents]{ finish(End::Save, documents); } });

        if (!item.video)
            items.push_back({ .title = "Save to Clipboard", .action = [this]{ finish(End::Clipboard); } });

        items.push_back(Item::MakeSeparator());
        items.push_back({ .title = "Open", .action = [this]{ item.open = true; finish(End::Save); } });
        items.push_back({ .title = "Show in Folder", .action = [this]{
            finish(End::Save);

            // Desk shows it selected (org.freedesktop.FileManager1)
            LLauncher::launch("gdbus call --session --dest org.freedesktop.FileManager1 --object-path /org/freedesktop/FileManager1 "
                              "--method org.freedesktop.FileManager1.ShowItems " +
                              Screenshot::ShellQuote("['" + FileUri(item.path) + "']") + " ''");
        }});
        items.push_back(Item::MakeSeparator());
        items.push_back({ .title = "Delete", .action = [this]{ finish(End::Discard); } });
        items.push_back({ .title = "Close", .action = [this]{ finish(End::Save); } });

        LOutput *output { cursor()->output() };
        menu.show(std::move(items), pos, true, output ? output->rect() : SkIRect::MakeWH(1 << 15, 1 << 15));
    }
}

void FloatingThumbnail::Show(Item item) noexcept
{
    Flush();
    s_thumb = std::make_unique<Thumbnail>(std::move(item));
}

void FloatingThumbnail::Flush() noexcept
{
    if (s_thumb)
        s_thumb->finish(Thumbnail::End::Save);

    s_thumb.reset();
}

bool FloatingThumbnail::Shown() noexcept
{
    return s_thumb && !s_thumb->finished;
}

bool FloatingThumbnail::PointerMove(SkPoint pos) noexcept
{
    if (!s_thumb)
        return false;

    const bool taken { s_thumb->pointerMove(pos) };
    Collect();
    return taken;
}

bool FloatingThumbnail::PointerButton(const CZPointerButtonEvent &e, SkPoint pos) noexcept
{
    if (!s_thumb)
        return false;

    const bool taken { s_thumb->pointerButton(e, pos) };

    // Destroyed later: this may be called from its own menu's action
    if (s_thumb && s_thumb->finished)
        MainQueue::Post([]{ Collect(); });

    return taken;
}

bool FloatingThumbnail::Escape() noexcept
{
    if (!s_thumb || !s_thumb->menu.shown())
        return false;

    s_thumb->menu.hide();
    return true;
}

void FloatingThumbnail::Clear() noexcept
{
    Flush();
}
