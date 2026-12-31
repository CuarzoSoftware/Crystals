#ifndef SETTINGSWATCH_H
#define SETTINGSWATCH_H

#include <Core/Types.h>
#include <CZ/Core/CZFileMonitor.h>

/// How long the settings files have to stop changing before they're read again: they're applied while
/// a slider is dragged in System Settings, so it isn't noticeable.
static constexpr UInt32 SettingsDebounceMs { 30 };

#endif // SETTINGSWATCH_H
