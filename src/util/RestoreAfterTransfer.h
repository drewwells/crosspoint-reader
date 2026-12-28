#pragma once

#include <I18n.h>

#include "CrossPointSettings.h"
#include "SdCardFontSystem.h"
#include "components/UITheme.h"
#include "util/PluginEvents.h"
#include "util/Timezones.h"

// A file transfer unloads the card fonts and can change settings, fonts and plugins. Where no
// restart follows (PSRAM boards), this applies them. The caller holds RenderLock.
inline void restoreAfterTransfer(GfxRenderer& renderer) {
  I18N.setLanguage(static_cast<Language>(SETTINGS.language));
  timezones::applyToClock();
  UITheme::getInstance().reload();
  sdFontSystem.ensureLoaded(renderer);
  pluginevents::refreshSubscriptions();
}
