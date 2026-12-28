#pragma once

#include <string>

#include "activities/UiListActivity.h"
#include "components/OptionPopup.h"
#include "sync/AutoSync.h"

/**
 * Submenu for KOReader Sync settings.
 * Shows username, password, and authenticate options.
 */
class KOReaderSettingsActivity final : public UiListActivity {
 public:
  explicit KOReaderSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);

#ifdef BOARD_HAS_PSRAM
  static constexpr bool HAS_AUTO_SYNC = true;
#else
  static constexpr bool HAS_AUTO_SYNC = false;
#endif
  static constexpr int MENU_ITEMS = HAS_AUTO_SYNC ? 14 : 13;

  void render(RenderLock&&) override;

 private:
  OptionPopup optionPopup;
  autosync::Suspend autoSyncPause;  // the account is being edited

  int listCount() const override;
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  bool handleCustomInput() override;
  const char* headerTitle() const override;

  // Row storage: MENU_ITEMS is a compile-time constant, so fixed-capacity
  // storage avoids any heap allocation for the row list. Labels are set once
  // in the constructor; buildScreen() only refreshes the live value text
  // (rowValues_) by assigning into the existing strings (no array growth).
  std::string rowValues_[MENU_ITEMS];
  freeink::ui::ListItem rowItems_[MENU_ITEMS]{};
};
