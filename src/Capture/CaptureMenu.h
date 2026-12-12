#ifndef CAPTUREMENU_H
#define CAPTUREMENU_H

#include <Core/Types.h>
#include <AK/Nodes/AKContainer.h>
#include <AK/Nodes/AKRoundSolidColor.h>
#include <AK/Nodes/AKSolidColor.h>
#include <AK/Nodes/AKText.h>
#include <AK/Nodes/AKFontIcon.h>
#include <AK/Effects/AKBackgroundBlurEffect.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

/**
 * @brief A menu drawn by the compositor, like macOS's: the screenshot toolbar's Options and the
 *        floating thumbnail's (see CaptureUI, FloatingThumbnail).
 *
 * It lives in the scene's capture container, laid out by itself (fixed metrics: its rects are known
 * before it's rendered, for hit testing). Its owner sends it the pointer while it's shown (see
 * pointerMove(), pointerButton()): a click on an item runs its action and hides it, elsewhere it
 * only hides it.
 */
class CaptureMenu final : public AKContainer
{
public:
    struct Item
    {
        enum Type { Action, Header, Separator };
        Type type { Action };
        std::string title {};
        bool checked { false };
        bool enabled { true };
        std::function<void()> action {};

        static Item MakeHeader(const std::string &title) noexcept { return { .type = Header, .title = title }; }
        static Item MakeSeparator() noexcept { return { .type = Separator }; }
    };

    static constexpr Int32 Width { 230 };
    static constexpr Int32 RowHeight { 24 };
    static constexpr Int32 SeparatorHeight { 11 };
    static constexpr Int32 Padding { 5 };
    static constexpr Int32 Radius { 10 };

    CaptureMenu() noexcept;

    /**
     * @brief Shows @p items next to @p anchor (global coordinates): its top-left corner there, or its
     *        bottom-left one if @p above. Kept inside @p bounds.
     */
    void show(std::vector<Item> items, SkPoint anchor, bool above, const SkIRect &bounds) noexcept;
    void hide() noexcept;
    bool shown() const noexcept { return visible(); }

    /// Where it is (global coordinates).
    const SkIRect &rect() const noexcept { return m_rect; }

    /// Highlights the item under @p pos. Returns whether it's over the menu.
    bool pointerMove(SkPoint pos) noexcept;

    /// A click (on release): runs the item's action. Always hides it (unless over a header or a
    /// separator). Returns whether it was over the menu.
    bool pointerButton(SkPoint pos, bool pressed) noexcept;

    /// Called once hidden (e.g. by a click elsewhere).
    std::function<void()> onHidden {};

private:
    struct Row
    {
        Item item;
        SkIRect rect {}; // Global
        std::unique_ptr<AKRoundSolidColor> highlight;
        std::unique_ptr<AKText> text;
        std::unique_ptr<AKFontIcon> check;
        std::unique_ptr<AKSolidColor> line;
    };

    void setHovered(Int32 index) noexcept;

    AKBackgroundBlurEffect m_blur;
    std::vector<std::unique_ptr<Row>> m_rows {};
    SkIRect m_rect {};
    Int32 m_hovered { -1 };
    bool m_dark { false };
};

#endif // CAPTUREMENU_H
