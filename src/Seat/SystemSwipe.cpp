#include <Seat/SystemSwipe.h>
#include <Core/Workspaces.h>
#include <Effects/Expose.h>
#include <Effects/ShowDesktop.h>
#include <cmath>

bool SystemSwipe::begin(const SkPoint &delta, const Enabled &enabled) noexcept
{
    m_kind = Kind::None;

    if (std::abs(delta.x()) > std::abs(delta.y()))
    {
        if (enabled.workspaces)
        {
            m_kind = Kind::Workspaces;
            ShowDesktop::Leave(); // The windows moved aside come back
            Workspaces::SwipeBegin(3);
        }
    }
    else if (enabled.showDesktop && (ShowDesktop::Active() || (!Expose::Active() && delta.y() > 0.f)))
    {
        m_kind = Kind::ShowDesktop;
        ShowDesktop::SwipeBegin();
    }
    else if (enabled.expose && !ShowDesktop::Active() && (Expose::Active() || delta.y() < 0.f))
    {
        m_kind = Kind::Expose;
        Expose::SwipeBegin();
    }

    return m_kind != Kind::None;
}

void SystemSwipe::update(const SkPoint &delta) noexcept
{
    switch (m_kind)
    {
    case Kind::Workspaces:
        Workspaces::SwipeUpdate(3, delta);
        break;
    case Kind::Expose:
        Expose::SwipeUpdate(delta);
        break;
    case Kind::ShowDesktop:
        ShowDesktop::SwipeUpdate(delta);
        break;
    default:
        break;
    }
}

void SystemSwipe::end(bool cancelled) noexcept
{
    const Kind kind { m_kind };
    m_kind = Kind::None;

    switch (kind)
    {
    case Kind::Workspaces:
        Workspaces::SwipeEnd(cancelled);
        break;
    case Kind::Expose:
        Expose::SwipeEnd(cancelled);
        break;
    case Kind::ShowDesktop:
        ShowDesktop::SwipeEnd(cancelled);
        break;
    default:
        break;
    }
}
