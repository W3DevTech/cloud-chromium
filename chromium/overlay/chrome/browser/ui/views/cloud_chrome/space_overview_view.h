// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_SPACE_OVERVIEW_VIEW_H_
#define CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_SPACE_OVERVIEW_VIEW_H_

#include <memory>
#include <optional>
#include <vector>

#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/views/view.h"

class BrowserWindowInterface;
class Profile;
class TabDragTarget;

namespace base {
class FilePath;
}

namespace content {
class WebContents;
}

namespace ui {
class SimpleMenuModel;
}

namespace views {
class Label;
class LabelButton;
class MdTextButton;
class MenuRunner;
class Textfield;
class Widget;
}  // namespace views

namespace cloud_chrome::agent_control {
class AgentNotices;
}

namespace cloud_chrome::local_agent {
struct SecretAsk;
}  // namespace cloud_chrome::local_agent

namespace cloud_chrome::spaces {
class SpaceWindowSwitcher;
}

namespace cloud_chrome::views {

// Captures the current contents of `widget` (browser chrome and web contents)
// as an image. Runs `callback` with an empty image on failure.
void CaptureWidgetFrame(::views::Widget* widget,
                        base::OnceCallback<void(gfx::ImageSkia)> callback);

// In-window, Safari-style overview of every Space window across all loaded
// profiles. It is drawn over the whole browser window that opened it and never
// opens a window of its own. Picking a tile zooms it to fill the window and
// swaps that Space's window in at the same frame.
class SpaceOverviewView : public ::views::View {
  METADATA_HEADER(SpaceOverviewView, ::views::View)

 public:
  using ClosedCallback = base::OnceClosure;

  class TileView;
  class ThumbnailView;
  class AddTileView;
  class SpaceTabDropTarget;

  SpaceOverviewView(BrowserWindowInterface* browser,
                    spaces::SpaceWindowSwitcher* switcher,
                    ClosedCallback closed_callback);
  SpaceOverviewView(const SpaceOverviewView&) = delete;
  SpaceOverviewView& operator=(const SpaceOverviewView&) = delete;
  ~SpaceOverviewView() override;

  // Opens the overview. With `animate`, the live window shrinks into its tile
  // while the other tiles fade and scale in.
  void Open(bool animate);

  // Alt+S quick switch: opens without the zoom and moves the highlight to the
  // next (or previous) Space. Releasing Alt switches; Esc cancels.
  void StartOrAdvanceQuickSwitch(bool reverse);
  bool in_quick_switch() const { return in_quick_switch_; }

  // Closes by zooming back into the current Space.
  void Cancel();

  // Zooms `window`'s tile to fill the window, then swaps it in.
  void Pick(BrowserWindowInterface* window);

  // Creates a Space in `profile` (the current Space's profile when null) and
  // zooms into it.
  void CreateSpaceInProfile(Profile* profile);
  void CreateSpaceForProfilePath(const base::FilePath& path);

  // Places the overview's Spaces (close) button over `bounds`, in this view's
  // coordinates: where the toolbar Spaces button that opened it sits, so it
  // never covers the window's caption buttons.
  void SetCloseButtonAnchor(const gfx::Rect& bounds);

  // SP-04: a tab dropped on another Space's tile. Runs the currently installed
  // handler (SpaceWindowSwitcher::TransferTabToSpace by default).
  using TabDropCallback =
      base::RepeatingCallback<void(BrowserWindowInterface* source,
                                   BrowserWindowInterface* target,
                                   content::WebContents* contents)>;
  void SetTabDropCallbackForTesting(TabDropCallback callback);

  // Drag target for a tab dragged over the open overview, and the Space window
  // whose tile is under `point_in_screen` (null outside the tiles, which also
  // excludes the "+" tile).
  TabDragTarget* GetTabDragTarget(const gfx::Point& point_in_screen);
  BrowserWindowInterface* GetTileWindowAtPointInScreen(
      const gfx::Point& point_in_screen) const;

  // Edit-mode reordering (spec unconfirmed defaults "drag to reorder"):
  // keyboard from a focused tile (Ctrl/Cmd+Shift+Left/Right) and a mouse drag
  // of the tile. Both update the switcher order, the overview grid and the
  // Alt+S cycle order; "+" stays last.
  void ReorderTileByWindow(BrowserWindowInterface* window, int offset);
  void ContinueTileDrag(TileView* tile, const ui::MouseEvent& event);
  void EndTileDrag();

  void SetEditMode(bool edit_mode);
  bool edit_mode() const { return edit_mode_; }

  // Testing accessors.
  size_t tile_count_for_testing() const { return tiles_.size(); }
  std::optional<size_t> highlighted_index_for_testing() const {
    return highlighted_index_;
  }
  BrowserWindowInterface* tile_window_for_testing(size_t index) const;
  ::views::View* tile_view_for_testing(size_t index) const;
  // A tile's password question and its button, when it has one.
  ::views::MdTextButton* tile_type_it_for_testing(size_t index) const;
  std::u16string tile_question_for_testing(size_t index) const;
  ::views::Textfield* tile_name_field_for_testing(size_t index) const;
  bool edit_mode_for_testing() const { return edit_mode_; }
  ::views::View* add_tile_for_testing() const;
  ::views::LabelButton* profile_pill_for_testing() const {
    return profile_pill_;
  }
  ::views::Label* header_for_testing() const { return header_; }
  bool is_animating_for_testing() const { return animating_; }
  void ShowCreateMenuForTesting();
  std::vector<std::u16string> GetCreateMenuProfileNamesForTesting() const;

  // views::View:
  void Layout(PassKey) override;
  bool OnKeyPressed(const ui::KeyEvent& event) override;
  bool OnKeyReleased(const ui::KeyEvent& event) override;
  void OnThemeChanged() override;
  bool OnMousePressed(const ui::MouseEvent& event) override;

 private:
  agent_control::AgentNotices* Notices() const;
  // Whether an agent in `window`'s Space needs the person.
  bool NeedsPerson(BrowserWindowInterface* window) const;
  // The sign-in question of the agent whose Space `window` is, or null.
  const local_agent::SecretAsk* AskFor(BrowserWindowInterface* window) const;
  // "Type it": leaves the overview with the card up.
  void TypeIt(const std::string& ask_id);
  void Rebuild();
  void UpdateHeader();
  void UpdateHighlight();
  int GetColumnCount() const;
  gfx::Rect GetTileThumbBoundsInOverview(size_t index) const;
  size_t CurrentIndex() const;
  void OnCurrentFrameCaptured(bool animate, gfx::ImageSkia frame);
  void AnimateOpen(const gfx::ImageSkia& frame);
  void ZoomIntoAndFinish(size_t index, base::OnceClosure finish);
  void FinishClose(BrowserWindowInterface* target);
  void ShowCreateMenu();
  // Shows the profile pill while the pointer is over the "+" tile or the pill,
  // or its menu is open; hides it otherwise.
  void ScheduleProfilePillUpdate();
  void UpdateProfilePill();
  void OnCreateMenuCommand(int command_id);
  std::vector<base::FilePath> GetProfilePaths() const;

  // Moves the tile at `from_index` to `to_index` (both < tiles_.size()) in the
  // switcher order and the grid, without recreating the tiles.
  void ReorderTile(size_t from_index, size_t to_index);
  size_t GetTileIndexAtPointInGrid(const gfx::Point& point_in_grid) const;
  void RunTabDropCallback(BrowserWindowInterface* source,
                          BrowserWindowInterface* target,
                          content::WebContents* contents);

  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<spaces::SpaceWindowSwitcher> switcher_;
  ClosedCallback closed_callback_;
  TabDropCallback tab_drop_callback_;
  std::unique_ptr<SpaceTabDropTarget> tab_drop_target_;

  raw_ptr<::views::Label> header_ = nullptr;
  raw_ptr<::views::View> edit_button_ = nullptr;
  raw_ptr<::views::View> close_button_ = nullptr;
  raw_ptr<::views::View> grid_ = nullptr;
  raw_ptr<::views::View> hint_ = nullptr;
  raw_ptr<ThumbnailView> zoom_view_ = nullptr;
  std::vector<raw_ptr<TileView>> tiles_;
  raw_ptr<AddTileView> add_tile_ = nullptr;
  raw_ptr<::views::LabelButton> profile_pill_ = nullptr;
  base::CallbackListSubscription profile_pill_state_subscription_;

  std::vector<base::FilePath> menu_profile_paths_;
  std::unique_ptr<ui::SimpleMenuModel> menu_model_holder_;
  std::unique_ptr<::views::MenuRunner> menu_runner_;

  std::optional<gfx::Rect> close_button_anchor_;
  gfx::ImageSkia current_frame_;
  std::optional<size_t> highlighted_index_;
  bool in_quick_switch_ = false;
  bool edit_mode_ = false;
  bool animating_ = false;
  bool closing_ = false;
  // Set while ReorderTile updates the switcher, so the change subscription does
  // not Rebuild the grid and destroy the tile being dragged.
  bool reordering_ = false;
  // Set while a tile commits its name, so the switcher change does not
  // Rebuild the grid and destroy the tile (or the tile list being iterated)
  // part-way through.
  bool committing_name_ = false;
  base::CallbackListSubscription switcher_subscription_;
  base::CallbackListSubscription notices_subscription_;
  base::CallbackListSubscription asks_subscription_;
  base::WeakPtrFactory<SpaceOverviewView> weak_ptr_factory_{this};
};

}  // namespace cloud_chrome::views

#endif  // CHROME_BROWSER_UI_VIEWS_CLOUD_CHROME_SPACE_OVERVIEW_VIEW_H_
