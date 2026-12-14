#include <Capture/CaptureMenu.h>
#include <Core/Crystals.h>
#include <Scene/Scene.h>
#include <Louvre/LCompositor.h>
#include <Louvre/Seat/LOutput.h>
#include <algorithm>

static constexpr SkScalar FontSize { 13.f };
static constexpr Int32 TextLeft { 24 };   // Room for the check mark
static constexpr Int32 CheckSize { 15 };

CaptureMenu::CaptureMenu() noexcept :
    AKContainer(YGFlexDirectionColumn, false),
    m_blur(this)
{
    const SkRegion empty;
    setInputRegion(&empty);
    layout().setPositionType(YGPositionTypeAbsolute);
    setVisible(false);
}

void CaptureMenu::show(std::vector<Item> items, SkPoint anchor, bool above, const SkIRect &bounds) noexcept
{
    m_rows.clear();
    m_hovered = -1;
    m_dark = GetCompositor()->colorScheme() == CZColorScheme::Dark;

    const SkRegion empty;
    const SkColor fg { m_dark ? SkColor(0xF2FFFFFF) : SkColor(0xF2000000) };
    const SkColor dim { m_dark ? SkColor(0x66FFFFFF) : SkColor(0x59000000) };
    const SkColor header { m_dark ? SkColor(0x99FFFFFF) : SkColor(0x80000000) };

    Int32 height { Padding };

    for (auto &item : items)
    {
        auto row { std::make_unique<Row>() };
        row->item = std::move(item);
        const Int32 h { row->item.type == Item::Separator ? SeparatorHeight : RowHeight };
        row->rect = SkIRect::MakeXYWH(Padding, height, Width - 2 * Padding, h); // Local for now

        if (row->item.type == Item::Separator)
        {
            row->line = std::make_unique<AKSolidColor>(CZAdaptiveColor(m_dark ? SkColor(0x26FFFFFF) : SkColor(0x1F000000)), this);
            row->line->setInputRegion(&empty);
            row->line->layout().setPositionType(YGPositionTypeAbsolute);
            row->line->layout().setPosition(YGEdgeLeft, Padding + 9);
            row->line->layout().setPosition(YGEdgeTop, height + h / 2);
            row->line->layout().setWidth(Width - 2 * Padding - 18);
            row->line->layout().setHeight(1);
        }
        else
        {
            row->highlight = std::make_unique<AKRoundSolidColor>(SkColor(0xFF0A82FF), CZBorderRadius::Make(5), this);
            row->highlight->setInputRegion(&empty);
            row->highlight->layout().setPositionType(YGPositionTypeAbsolute);
            row->highlight->layout().setPosition(YGEdgeLeft, row->rect.x());
            row->highlight->layout().setPosition(YGEdgeTop, row->rect.y());
            row->highlight->layout().setWidth(row->rect.width());
            row->highlight->layout().setHeight(row->rect.height());
            row->highlight->setVisible(false);

            row->text = std::make_unique<AKText>(row->item.title, this);
            row->text->setInputRegion(&empty);
            row->text->setFontSize(row->item.type == Item::Header ? 12.f : FontSize);

            if (row->item.type == Item::Header)
                row->text->setFontStyle(SkFontStyle(SkFontStyle::kSemiBold_Weight, SkFontStyle::kNormal_Width, SkFontStyle::kUpright_Slant));

            row->text->setTextColor(CZAdaptiveColor(row->item.type == Item::Header ? header : row->item.enabled ? fg : dim));
            row->text->layout().setPositionType(YGPositionTypeAbsolute);
            row->text->layout().setPosition(YGEdgeLeft, row->item.type == Item::Header ? Padding + 9 : Padding + TextLeft);
            row->text->layout().setPosition(YGEdgeTop, height + 4);

            if (row->item.checked)
            {
                row->check = std::make_unique<AKFontIcon>("check", CheckSize, this);
                row->check->setInputRegion(&empty);
                row->check->enableReplaceImageColor(true);
                row->check->setColor(fg);
                row->check->layout().setPositionType(YGPositionTypeAbsolute);
                row->check->layout().setPosition(YGEdgeLeft, Padding + 6);
                row->check->layout().setPosition(YGEdgeTop, height + (RowHeight - CheckSize) / 2);
                row->check->layout().setWidth(CheckSize);
                row->check->layout().setHeight(CheckSize);
            }
        }

        height += h;
        m_rows.push_back(std::move(row));
    }

    height += Padding;

    // Placed, inside the bounds
    SkIPoint pos { SkScalarRoundToInt(anchor.x()), SkScalarRoundToInt(above ? anchor.y() - height : anchor.y()) };
    pos.fX = std::clamp(pos.x(), bounds.left() + 4, std::max(bounds.left() + 4, bounds.right() - Width - 4));
    pos.fY = std::clamp(pos.y(), bounds.top() + 4, std::max(bounds.top() + 4, bounds.bottom() - height - 4));
    m_rect = SkIRect::MakeXYWH(pos.x(), pos.y(), Width, height);

    for (auto &row : m_rows)
        row->rect.offset(pos.x(), pos.y());

    layout().setPosition(YGEdgeLeft, pos.x());
    layout().setPosition(YGEdgeTop, pos.y());
    layout().setWidth(Width);
    layout().setHeight(height);

    m_blur.setColorScheme(m_dark ? CZColorScheme::Dark : CZColorScheme::Light);
    m_blur.setRoundRectClip(CZRRect(SkIRect::MakeWH(Width, height), Radius, Radius, Radius, Radius));

    setParent(&GetScene()->captureContent);
    setVisible(true);

    // Not on any screen yet: Kay can't tell which ones to repaint
    for (auto *o : compositor()->outputs())
        o->repaint();
}

void CaptureMenu::hide() noexcept
{
    if (!visible())
        return;

    setVisible(false);
    m_hovered = -1;

    // The rows go once it's hidden (an action may be running from one of them)
    if (onHidden)
        onHidden();
}

void CaptureMenu::setHovered(Int32 index) noexcept
{
    if (index == m_hovered)
        return;

    const SkColor fg { m_dark ? SkColor(0xF2FFFFFF) : SkColor(0xF2000000) };

    if (m_hovered >= 0 && m_hovered < Int32(m_rows.size()))
    {
        auto &row { *m_rows[m_hovered] };
        row.highlight->setVisible(false);
        row.text->setTextColor(CZAdaptiveColor(fg));

        if (row.check)
            row.check->setColor(fg);
    }

    m_hovered = index;

    if (m_hovered >= 0)
    {
        auto &row { *m_rows[m_hovered] };
        row.highlight->setVisible(true);
        row.text->setTextColor(CZAdaptiveColor(SK_ColorWHITE));

        if (row.check)
            row.check->setColor(SK_ColorWHITE);
    }
}

bool CaptureMenu::pointerMove(SkPoint pos) noexcept
{
    if (!visible())
        return false;

    const SkIPoint p { SkScalarFloorToInt(pos.x()), SkScalarFloorToInt(pos.y()) };
    Int32 hovered { -1 };

    for (size_t i = 0; i < m_rows.size(); i++)
    {
        const auto &row { *m_rows[i] };

        if (row.item.type == Item::Action && row.item.enabled && row.rect.contains(p.x(), p.y()))
            hovered = Int32(i);
    }

    setHovered(hovered);
    return m_rect.contains(p.x(), p.y());
}

bool CaptureMenu::pointerButton(SkPoint pos, bool pressed) noexcept
{
    if (!visible())
        return false;

    const bool over { pointerMove(pos) };

    if (pressed)
    {
        // Pressed elsewhere: just hides it
        if (!over)
            hide();

        return over;
    }

    if (!over)
        return false;

    if (m_hovered < 0)
        return true;

    auto action { m_rows[m_hovered]->item.action };
    hide();

    if (action)
        action();

    return true;
}
