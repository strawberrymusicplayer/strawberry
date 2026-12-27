# Strawberry Android Roadmap

Planned Android changes; the order of work is listed under Current priority order.
Each item lists the assessment of feasibility and fit with Android design, and the planned approach.

Status values: Planned, In progress, Done.

## Current priority order

Work through these items in this order.
Each item is completed one point at a time: fix, test, and commit each point separately.

1. The remaining open items: 24, 28, 29, 30, 31, 32, 33, 35, 36, and finally 9 (physical-device verification, which needs a device).
   Item 23 is investigated and blocked on licensing; items 16, 20, 21, 22 and 26 are done.

## 18. Review the Android changes for coding best practices

**Status:** Done (all 27 points in `ANDROID_CODE_REVIEW.md` resolved)

**Goal:** Review every Android-related change in this fork, compared with upstream Strawberry, against coding best practices and identify where it can be improved.

**Approach:**
- Review the complete diff against the upstream merge base: correctness, duplication, platform guards, ownership and thread affinity, Qt conventions, readability, test coverage, and consistency with the project code style.
- Record the improvement points in `ANDROID_CODE_REVIEW.md` and commit that list before changing any code.
- Resolve the points one at a time; build, test, and commit each point separately, and mark it as done in the list.

## 19. Audit all app functionality for Android compatibility

**Status:** Done (all 22 points in `ANDROID_FEATURE_AUDIT.md` resolved within their documented scope; physical-device verification remains item 9; point 14 disables browser login pending roadmap item 24; point 18 excludes settings from backups without implementing Keystore storage)

**Goal:** Check every feature of the app and determine whether it works on Android as currently implemented.

**Approach:**
- Inventory the features per subsystem (playback, collection, playlists, devices, streaming services, scrobbling, covers, lyrics, settings, desktop integration, and so on).
- For each feature, determine whether it works, is not applicable, or needs changes on Android, using the code and emulator testing.
- Record the points that need changes in `ANDROID_FEATURE_AUDIT.md` and commit that list.
- Resolve the points one at a time; test and commit each point separately, and mark it as done in the list.

## 1. Mute button shows the current state

**Status:** Done

**Problem:** The Android mute button in the player controls always shows the muted icon (`QStyle::SP_MediaVolumeMuted`, a speaker with a red cross), even when playback isn't muted.
This suggests the player is muted when it isn't.

**Goal:** Show a normal speaker icon when not muted and the muted icon when muted.

**Assessment:**
- Feasible, small change.
  `MainWindow::MuteChanged()` already receives every mute state change; on Android it only needs to swap the icon of `action_mute`.
- `QStyle::SP_MediaVolume` is the matching unmuted icon from the same style, so both states look consistent.
- Fits Android design: Material media controls show the current state (`volume_up` / `volume_off`).
- Also update the accessible name ("Mute" / "Unmute") so screen readers announce the action the button performs.
- Initialization order matters: the constructor calls `MuteChanged()` with the initial state before `SetupAndroidLayout()` creates the Android mute button.
  `SetupAndroidLayout()` must therefore initialize the new button from the player's current mute state.

**Approach:** In `MuteChanged()` (Android only), set `SP_MediaVolume` or `SP_MediaVolumeMuted` and the matching accessible name.
In `SetupAndroidLayout()`, initialize the icon and accessible name from the player's current mute state.

**Validation (2026-11-02):** Built, deployed and tested on the Android emulator.
The icon switches correctly in both directions.
Captured PCM from the emulator's own host audio stream while playing test tones: unmuted output measured about -25 dBFS RMS, while muted output measured below -102 dBFS RMS; unmuting restored the original level.
Android AudioFlinger's signal power history retains older non-silent entries during mute, so those entries alone must not be interpreted as current audio output.

## 2. Long press on a song to remove it or clear the playlist

**Status:** Done

**Problem:** On Android, there is no touch way to remove songs from a playlist; desktop uses the Delete key or the context menu.

**Goal:** Long-pressing a song opens an action page with "Remove song", "Clear playlist" and "Cancel".
Both actions can be undone and redone when removing at most 500 songs.

**Behavior:**
- If the pressed song is part of a selection of several songs, "Remove" removes all selected songs (shown as "Remove N songs"); otherwise it removes only the pressed song.
- Removing the song that is playing keeps it playing until it ends, as on desktop, after which playback continues with the next song in the playlist.
- One Undo restores everything that one dialog action removed.

**Assessment:**
- Feasible.
  Long press isn't delivered as a context-menu event to widgets on Android, so `PlaylistView` needs its own detection: start a timer on press, cancel it when the finger moves beyond the touch slop or is released, and open the dialog when it fires.
  Use the system long-press timeout (`ViewConfiguration.getLongPressTimeout()`, 400 ms by default on current Android and adjustable in the accessibility settings) instead of a hardcoded value.
- The press must not trigger the playlist's other touch behavior, set up in `playlistcontainer.ui` and `PlaylistView::ReloadSettings()`:
  - Dragging rows (`dragEnabled`, `DragDrop`): moving slightly during the press must not start a drag once the long press has fired.
  - Inline editing (`SelectedClicked` edit trigger, only enabled when the playlist setting "Edit metadata inline" is on; off by default): releasing on an already selected row must not open the editor.
  - Selection (`ExtendedSelection`): the long press must not change the existing selection, so "Remove N songs" applies to what the user selected.
  - Scrolling and select-and-play.
- Undo and redo are mostly supported already: removing rows (`Playlist::removeRows()`) and clearing (`Playlist::Clear()`) push `PlaylistUndoCommandRemoveItems` onto the playlist's undo stack.
  Two gaps need handling:
  - Existing removal commands merge, including across separate user actions.
    Wrap each action in `QUndoStack::beginMacro()` / `endMacro()` so one Undo restores exactly that action, including a selection with gaps.
  - Removing or clearing more than 500 songs (`kUndoItemLimit`) can't be undone and clears the undo history.
    Confirm before either action and enforce the limit against the total selection, not each contiguous range.
- Fit with Android design: good.
  Long press for item actions is a standard Android gesture.
  Show the song title (or the number of selected songs) and keep the pressed row highlighted, so it is clear what the action applies to.
- Taps on `QMenu` items don't trigger actions on Android (see item 3), so the dialog must use buttons, not a menu.
  Emulator testing also found offset touch coordinates in a small positioned native `QDialog`: tapping Remove could activate Cancel.
  Use a full-screen modal action page at the screen origin, with buttons at least 48 logical pixels high and oversized-removal confirmation on the same page.
- Long press is a hidden gesture; Material advises not making it the only way to reach an action.
  After item 3 removes the toolbar menu, it is the only touch path to Clear playlist; consider a later swipe-to-remove or a selection mode as a discoverable alternative.

**Approach:**
- Long-press handling in `PlaylistView`, which doesn't change any existing touch behavior because Qt's drag, selection collapse and edit trigger only act on move or release, not on press (see `QAbstractItemViewPrivate::extendedSelectionCommand()`):
  1. On press, start the long-press timer and pass the press on to `QTreeView` as before.
     A press on an unselected row selects it immediately; a press on an already selected row leaves the selection unchanged until release.
  2. If the finger moves beyond the touch slop or is released before the timeout, cancel the timer; the press then behaves exactly as it does now (tap, drag-select, drag and drop, double tap to play).
  3. When the timer fires, swallow the remaining move and release events of that press instead of passing them to `QTreeView`, reset the view with `setState(QAbstractItemView::NoState)`, and open the dialog.
     Because the release never reaches `QTreeView`, a multi-selection isn't collapsed to the pressed row, no drag starts and the `SelectedClicked` editor doesn't open.
- Verify on the emulator whether the release is still delivered to the view once the modal dialog is open; resetting the view state covers the case where it isn't.
- Skip long-press detection on the rating column, which rates on press; the column is hidden on Android by default.
- Put the long-press detection in a small helper class that is built on all platforms but only used by `PlaylistView` on Android, so its timing and cancellation can be tested by the desktop test suite (`tests/src/`).
- Cancel pending detection on scrolling, interrupted touches, app deactivation, hiding, or model changes.
  Dismiss the action page if the playlist or selection changes so its actions cannot apply to stale rows.
- Show a full-screen modal `QDialog` with buttons that removes the selection (one undo macro) or calls `Playlist::Clear()` (also one undo macro when undoable).
  Activate and focus the page after opening it so keyboard navigation reaches the modal window.
  Back or Escape dismisses the action page; from an oversized-removal confirmation it returns one level to the action choices without changing the playlist.

**Validation (2026-11-02):**
- Built and packaged the Android app, signed it, and deployed it to the emulator.
- All eight focused long-press helper tests pass, covering the configured timeout, short taps, movement within/beyond touch slop, cancellation, one-shot firing, and release suppression.
- Verified Remove, Clear, Cancel, Undo and Redo with real emulator touch/key input; removing several selected songs is restored by one Undo.
- Verified Back and Escape dismiss the action page, Back from an oversized-removal confirmation returns to the choices without modifying the playlist, and switching away from the app cancels the open page.
- Verified the exact undo boundary: removing 500 songs needs no warning and can be undone; Remove and Clear both warn for 501 songs, and Cancel preserves the playlist.
  Confirmed both Remove and Clear of 501 songs empty the playlist and clear undo history.
- With a fresh three-song playlist using local filesystem URLs, captured the emulator's own audio stream and analyzed power at the fixture tone frequencies.
  The 440 Hz song remained dominant before and immediately after removing its playing row, then the expected next song's 660 Hz tone became dominant after the track boundary.
  Stopped playback and restored the removed song afterward.
- Added playlist-view regression tests for separate undo steps and the total undo limit for scattered selections.
  Both changed test sources pass a syntax check with the Android build toolchain.
  The full native playlist suite could not be run because native CMake configuration is blocked by missing ICU development dependencies; the two playlist-view regression tests remain unexecuted.

**Native follow-up (2026-11-03):** Resolved the native dependency blockers and configured the separate Linux Debug build in `build/native/`.
Both test binaries built successfully; all eight long-press tests and 14 focused playlist removal regressions passed, including both previously unexecuted playlist-view tests.
See `CLAUDE.md` for the native build location, isolated KDSingleApplication dependency, configuration options, and test commands.
This was a focused run, not the full native test suite.
**Confirmation:** Item 2 is complete and confirmed by emulator interaction, captured playback audio, and the 22 focused native tests above.
It has not yet been verified on a physical Android device.

## 3. Remove the wrench button; undo and redo buttons take its place

**Status:** Done

**Problem:** The wrench ("More") button in the playlist toolbar opens a menu with Clear playlist, Undo and Redo.
Tapping an item in this menu closes it without running the action, so these actions are unreachable by touch.

**Goal:**
- Delete the wrench ("More") button and its menu from the playlist view on Android; no menu button remains in the playlist toolbar.
- Show Undo and Redo as icon buttons in the playlist toolbar instead.

**Assessment:**
- Feasible.
  `PlaylistContainer` already creates the `undo` and `redo` tool buttons and their actions from the playlist's `QUndoStack`; Android currently hides them and adds the actions to the menu instead.
  The undo/redo actions are recreated per playlist, which the existing buttons already handle through `setDefaultAction()`.
- Disabled buttons give immediate feedback when there is nothing to undo or redo, which the menu didn't.
- Depends on item 2: Clear playlist is only reachable by touch through this menu (it isn't on the Tools page), and moves to the long-press dialog.
- Fit with Android design: acceptable, with one point of attention.
  The toolbar then has six 48 dp buttons (New, Load, Save, Add, Undo, Redo); Material guidance recommends a few actions in a bar with the rest in an overflow menu.
  The playlist pane is about 336 dp wide on a typical phone, so six buttons fit, but leave little room on narrow screens.
  Verify on a small screen, with a large system font size, and with the largest playlist button icon size from the appearance settings; if they don't fit, wrap the row rather than reintroducing a menu.
- The underlying bug (touch taps on `QMenu` items don't trigger actions) remains and can affect other menus, such as the playlist context menu.
  Investigate it separately.

**Approach:** On Android, stop creating `toolbar_menu_` and the menu button, move `ui_->undo` and `ui_->redo` into the Android button row with a 48 dp minimum size, and remove the actions that were added to the menu in `SetActions()` and `SetViewModel()`.
Use an adaptive grid to wrap the six icon-only buttons when the available toolbar width cannot accommodate one row.
Recalculate the columns on toolbar resize, action replacement, and appearance settings reload.
Keep the existing per-playlist `QUndoStack` actions, tooltips, shortcuts, and enabled states; add stable accessible names for Undo and Redo.
Desktop toolbar behavior is unchanged.

**Validation (2026-11-03):**
- Android APK and native test binaries built successfully; all 22 focused native playlist removal and long-press regression tests passed.
- Deployed to the emulator and confirmed that the wrench/menu button is gone and Undo/Redo are visible.
  Both are disabled for a freshly loaded empty playlist.
- Real touch input verified Remove -> Undo -> Redo and Clear -> Undo -> Redo, restoring the three-track fixture afterward.
  Switching playlists and returning preserves the correct playlist's history and rebinds the buttons.
- At 320 dp screen width, with Android system font scale 2.0 and the maximum playlist icon size of 64 dp, the buttons wrap into two rows and remain visible.
  Touch Undo and Redo also work in this configuration, and the wrapped layout persists after app restart.
  Restored the original display and icon settings afterward.
- At an extreme 274 dp width, the whole application window clips horizontally, including the footer and playlist columns.
  This is a separate whole-window minimum-width limitation; the adaptive toolbar does not remove that limitation.
- Not yet verified on a physical Android device.

## 4. Fix the equalizer view and make the equalizer work

**Status:** Done

**Problem:** The equalizer view (Tools > Equalizer) doesn't display properly on Android, and it is unknown whether the equalizer has any effect on playback.

**Goal:** A usable equalizer page on a phone screen, and an equalizer that audibly changes playback.

**Implemented:**
- Added the missing Android GStreamer `equalizer`, `audiofx`, and `replaygain` plugins.
  The generated registration source now includes all three plugins.
- Replaced the clipped vertical-slider dialog on Android with a full-page, scrollable editor containing horizontal sliders, a breadcrumb, and a Back button.
  Use the main window's usable geometry rather than `WindowFullScreen`: the latter extends the editor beneath the native activity bars and makes the final controls unreachable.
  Slider endpoints are inset from Android's edge-Back gesture region; otherwise dragging from the left endpoint closes the editor.
  Gain labels wrap and use bold theme-colored text.
- Preset choices, saving, and deletion use full-page subscreens rather than popup dialogs.
  Choices retain checked state and the theme's selection colors; preset values use bold theme-colored text.
  Opening the choices scrolls the selected preset into view.
  Preset deletion uses a bin icon, and Custom cannot be deleted because it holds live edits.
- With the user's approval, slider edits are saved automatically in Custom without overwriting named presets.
  Equalizer edits remain live, and Android Settings likewise saves each change immediately without Apply or Cancel.
- Corrected the preamp gain label to match the engine's existing linear multiplier.
  Its endpoints are mute and approximately +6 dB, not the bands' -24/+12 dB range.
  The engine's actual gain mapping is unchanged.

**Verified:**
- Built, installed, and opened the APK on the ARM64 Android emulator.
- Scrolled to the 16 kHz and balance controls, and reached and selected the final Zero preset.
- Captured the emulator's own audio while playing a generated stereo 600 Hz tone.
  On the final APK after an application restart, changing from Classical to Full Treble reduced RMS from approximately 796 to 329, a 7.66 dB reduction.
  Returning to Classical restored approximately 796 RMS, within 0.01 dB of the baseline, without restarting playback.
- Verified actual stereo balancing with touch drags.
  Full left and full right produced approximately 1,500-1,600 RMS in the selected channel and less than 0.2 RMS in the other, exceeding 40 dB channel separation.
  Returning near the center restored approximately equal left/right output, and the editor stayed open across both endpoint drags.
- At 320 dp width with Android system font scale set to 2.0, the final band and balance controls remain reachable, and the complete preset-choice flow remains touch usable.
  Restored the original display size and font scale afterward.
- Verified visible empty-name validation, named-preset saving, Back cancellation of an unsaved name, and cancellation of preset deletion.
  Custom selection and values survived an application restart, and the saved named preset retained its original values after further edits.
  Confirmed deletion of the temporary named preset and verified that Custom's disabled delete button cannot open the deletion flow.
- Four native equalizer regression tests pass, covering live signals, a complete preset update, preamp labels, and enabled/balance setting persistence.
  The 22 focused playlist/long-press regression tests also pass.

- Emptied only the temporary test playlists and removed both generated device WAV files and the temporary named preset.
  Restored flat Custom gains with equalizer and stereo balancing disabled.
  Verified the restored settings after a fresh launch and installed the final APK without incremental-install dependencies.

**Validation notes and limits:**
- Some early coordinate-driven audio checks were near-silent, so they were not accepted as evidence.
  Restarted the emulator with the user's approval, checked the generated file against its device copy, and repeated the final tests with a fresh fixture and explicit F7/F6 Stop/Play controls.
  The controlled final-APK tests above confirm repeatable playback and the live equalizer effect after application restart.
- ReplayGain linkage and generated registration were checked; tagged-track loudness behavior was not part of this equalizer test.
- Not yet verified on a physical Android device.

## Future items

The following items are initial assessments that need further investigation.

## 5. Explore playing a song outside a playlist

**Status:** Done (Android emulator verified; physical-device testing remains item 9)

**Question:** Can a song be played directly, for example from the Collection or Files tab, without it being added to a playlist?

**First findings:**
- Strawberry's `Player` always plays from the current playlist: the current track, Next, Previous, repeat and shuffle all come from the playlist.
  Playing a song without any playlist would need a change to that core design and is probably not worth it.
- Existing behavior settings (Settings > Behavior) already cover similar needs: double-clicking a song in the collection can append it, add it to the queue, replace the current playlist (`AddBehaviour::Load`) or open it in a new playlist, and optionally start playing it (`PlayBehaviour`).
- A feasible approach that fits Android is a temporary "Now playing" playlist that songs are played from when tapped outside a playlist, kept separate from the user's own playlists, similar to how Android music apps play a tapped song in the context of its album or list.

**Chosen behavior and implementation:**
- Android double-tapping a Collection song or album, or a file in Files, replaces one reusable "Now playing" playlist and starts playback.
  Only the activated song(s) are included; activating a single song does not add its surrounding album or folder.
  Next/Previous, repeat, and shuffle stay within this selection using the existing player.
- A dedicated internal playlist type identifies the session, not its display name.
  An ordinary saved playlist named "Now playing" is not reused or modified.
  The session is created on demand, reused across activations, and recreated if deleted.
- The playlist identity can persist, but its tracks, last-played position, and undo history are not restored after an application restart.
  Session contents are not saved to the playlist database.
  Late file-loader results from a replaced session are ignored.
- Explicit menu actions for adding music to saved playlists retain their existing behavior.
  Desktop playback behavior and stored preferences are unchanged.
- Android Settings > General > Behavior explains this flow instead of offering the now-inapplicable song double-click destination/playback choices.

**Verification of the final Now playing implementation:**
- Built and deployed the Android APK.
  Files activation produced automatic audible output (approximately 374 RMS); repeated activation retained a single Now playing entry and one track.
- Activated an owned, tagged two-track Collection album: the same Now playing entry contained both tracks and automatically produced approximately 345 RMS.
  Activating one song replaced those tracks with just that song and automatically produced approximately 467 RMS.
- Confirmed the Now playing editor is empty after a force-stop/relaunch, while the entry remains available for reuse.
  Removed the generated device files and test Collection directory and restored the initially empty Collection.
- All 85 native playlist tests pass, including four new tests for session persistence, identity reuse and ordinary-playlist preservation, selected-only navigation, name retention, and stale loader results.
  The manager tests cover reopening a closed favorite session and recreation after deletion.
  A navigation tap closed a disposable emulator test playlist during verification; the user confirmed it could be discarded.

**Initial code investigation (before implementation):**
- Collection double-clicks and Files file double-clicks both emit playlist MIME data with `from_doubleclick_` set.
  `MainWindow::AddToPlaylist()` applies the same Behavior settings to both.
- Existing "Open in new playlist" plus "Always start playing" can protect the contents of existing playlists without modifying the playback engine.
  Each activation creates another ordinary database-backed playlist; this is not a temporary playback session.
  Append and Enqueue modify the current playlist; Replace clears it before inserting songs.
- `Player::NextItem()` obtains the next row and repeat state from the active playlist, confirming that direct engine playback alone would bypass required navigation behavior.
- Android Behavior already exposes the playlist action and playback choices as full-page editors using the existing settings controls.
  This was traced in code, not newly verified with collection/files playback on the emulator.
- Recommendation: verify Open in new playlist + Always first.
  If repeated playlist creation is undesirable, use one separately identified, reusable Now playing playlist rather than a playlist-free engine path.
  Decide whether Next/Previous traverse only the selected songs or the surrounding album/folder, and whether the session survives restarting.
  No playback behavior or user settings were changed during this investigation.

**Earlier Android settings verification (before implementation):**
- Opened Settings > General > Behavior > Double clicking songs.
  Selected Open in new playlist and Always start playing, applied the settings, and reopened the page to confirm they persisted.
- Double-tapped an owned generated WAV in the Files tab.
  It created a separate, one-track playlist named after the file path and started playback without a separate Play action.
  Captured the emulator's own audio immediately after a controlled Files activation: approximately 467 RMS, confirming actual tone output.
  An explicit Stop/Play baseline was approximately 461 RMS.
- Repeated activation produced two separate playlists with the same file-path name, confirming that this setting does not reuse a Now playing session.
  Existing playlists remained listed; the initially empty playlist stayed empty.
- Early coordinate-driven captures were silent or near-silent and were not accepted as audio verification.
  The accepted run included before/after screenshots of the Files activation and immediate emulator-stream capture.
- Restored the original Append and Never start playing settings and confirmed them in the Behavior page.
  Stopped playback, emptied both owned test playlists, and removed the generated device WAV.
  The two empty test playlists remain; they were not deleted.
- Subsequently verified Collection playback using an owned two-track WAV album with ID3 artist/album/title tags.
  Double-tapping the album created a two-track playlist named "Strawberry Verification - Android Test Album" and automatically produced approximately 395 RMS audible output.
  Double-tapping Probe 1 created a separate one-track playlist with the same artist/album-derived name and automatically produced approximately 338 RMS.
  No separate Play action was used for either accepted capture.
- Deleted both owned Collection test playlists using the new bin, removed only the test collection directory and generated audio, and restored Append/Never settings.
  Physical-device testing remains item 9.

## 6. Create a playlist from a folder or album in one go

**Status:** Done (Android emulator verified; physical-device testing remains item 9)

**Goal:** Turn an album from the Collection tab or a folder from the Files tab into a new playlist (named after the album or folder) with one action, and optionally start playing it.

**Implemented:**
- Long-press a folder in either Files view mode, or an album in Collection, to open a touch-friendly action page.
  Choose Create saved playlist without starting playback, Create and play, or Back.
- Folder playlists use the folder name; Collection playlists retain the existing artist/album-derived naming.
  Only the held folder or album is used, not other selected rows.
- Reused the existing long-press detector, MIME data, folder loader, and playlist creation logic.
  Explicit playback choices override menu preferences, and these playlists retain their tracks after restarting.
  Temporary Now playing and other playlists are not replaced.
- The page shows its Files/Collection breadcrumb, hides the underlying controls, and supports Android Back without creating anything.
  Scrolling, dragging, hiding the view, and invalidating the source cancel pending actions.
  Android's touch-cancellation event when opening a native window stops the gesture without dismissing the open action page.
  Desktop controls and behavior remain unchanged.

**Verified:**
- Built, installed, and tested the Android APK using owned two-track tagged WAV fixtures.
  Files list creation produced a named two-track playlist without playback (captured audio RMS 0).
- Files tree Create and play produced a separate named two-track playlist and audible output (approximately 467 RMS).
  Collection album Create and play produced the artist/album-named playlist with both tracks and approximately 467 RMS.
- All three saved playlists restored both tracks after force-stop/relaunch; Now playing remained empty.
  Android Back and touch Back cancel without creating a playlist, and album actions reopen after returning.
- Eleven native action-handler tests cover explicit playback flags, held-item identity, normal taps, movement/scroll cancellation, Back, invalidated items, hiding, and Android touch cancellation.
  Existing playlist, long-press, and Files navigation tests also pass.
- Removed the three owned verification playlists and audio fixtures, restored Files list mode and the initially empty Collection, and verified the original eleven playlist entries remain.
  Source WAV hashes were unchanged before cleanup.

## 7. Rename a playlist by tapping its name in the playlist view

**Status:** Done (Android emulator verified; physical-device verification remains item 9)

**Goal:** Tapping the playlist name above the playlist view lets the user edit it in place; confirming saves the new name.

**Assessment:**
- Feasible, small to medium change.
  The name is a `QLabel` created in `MainWindow::SetupAndroidLayout()`, and renaming already exists: `PlaylistManager::Rename()` stores the name in the database and emits `PlaylistRenamed`, which already updates this label and the Playlists overview.
- Fits Android design: editing a title in place is a common pattern.
  Prefer inline editing over a dialog: replace the label with a `QLineEdit` (same font, text selected) while editing, which opens the on-screen keyboard and keeps the user in context.
  This also avoids depending on dialog taps, which still need verification (see item 2).
- Keep the title free of a rename icon; the title itself is the touch target, with an accessible name and tooltip for assistive technology.
- Editing behavior:
  - The keyboard's Done/Enter key saves; Back first hides the keyboard, as usual on Android, and leaving the field without confirming cancels the edit.
  - An empty or whitespace-only name is rejected and restores the previous name.
  - The previous name is shown again if the playlist changes while editing (for example when another playlist is opened).
- Renaming isn't part of the playlist's undo stack (the undo stack covers the songs in a playlist, not its name), so it can't be undone with the undo button of item 3; typing the old name back is the way to revert.

**Approach:** Replace the title label with a compact Android header containing a left-aligned, tappable playlist name and a Settings-style Back button on the right. Tapping the name switches to a `QLineEdit`; confirming calls `PlaylistManager::Rename()` and the title continues to update from `CurrentChanged` and `PlaylistRenamed`.

**Implemented and verified:**
- The playlist name is left-aligned, bold 18 pt, and opens an inline editor without a rename icon. Enter saves a trimmed non-empty name; an empty name or leaving without confirming cancels.
- A Settings-style Back button sits on the right with a 32 px arrow and 48 px minimum height. It returns to the Playlists overview and retains the selected playlist.
- Android hides the per-playlist tab strip; playlists are opened and switched from the Playlists overview. Desktop tabs are unchanged.
- Removed the Save playlist diskette from the Android overview toolbar. The export action remains available from the existing context menu; desktop controls are unchanged.
- The Android overview uses 14.4 pt playlist names without playlist icons, with compact rows and gray separators across the full list width; folder icons remain.
- The Android app target and APK build successfully. Emulator verification confirmed inline rename updates the title and overview, the tab strip and diskette button are absent, and Back returns to the selected playlist in the overview.
- The New folder action uses a full-page text editor on Android instead of an unresponsive popup.
  The shared text-entry page's accept and Back behavior passes native tests; the user confirmed it works on the FP5.
  Android touch scrolling disables desktop drag-and-drop, so moving playlists into folders needs a separate touch-friendly action.
- The Android Playlists overview has a green plus button beside New folder that opens the existing empty-playlist editor.
  The user confirmed creation and renaming on the FP5.

## 8. Fix playlist deletion and use bin icons for delete buttons

**Status:** Done (Android emulator verified; physical-device verification remains item 9)

**Problem:** The playlist delete button (currently a red cross) is reported not to work on Android.
Delete buttons should consistently use a bin icon rather than a cross.

**Goal:**
- Make the playlist delete button work reliably with touch input.
- Replace its red cross with a bin icon and audit all delete buttons across the app for the same icon convention.
- Keep close, cancel, and clear-search controls distinct: a cross that only closes a view or dismisses input is not a delete button.

**Next steps:**
- Reproduce the playlist deletion failure on the emulator and trace the selected playlist, action connection, and persistence.
  Establish whether the existing action deletes the playlist or only removes it from favorites, and ensure the label and behavior agree.
- Reuse the app's existing themed bin icon where available, keeping tooltips and accessible names explicit about what is deleted.
- Verify deletion, cancellation of any confirmation, selection changes, and persistence after restarting the app.
  Confirm that deleting a playlist does not delete its music files.
- Inventory the remaining delete buttons and replace cross icons with bins while preserving their existing behavior.

**Implemented and verified:**
- The Android list shows all open playlists, but the old Delete action only unfavorited an open playlist.
  Its favorite-state callback added it back to the list, making the action appear to do nothing.
- With the user's approval, the Android bin now deletes the playlist itself, with confirmation, and removes its list entry through `PlaylistDeleted`.
  Desktop favorite-list behavior is unchanged.
- Added a compact asynchronous confirmation popup with a red cancel cross and green confirmation checkmark side by side, each with a 64 dp touch target.
  Its transparent modal host spans the usable window so Android delivers touch input correctly and blocks underlying controls and shortcuts.
  Nested event loops and compact top-level Android dialogs did not respond reliably to emulator taps and were not accepted as working solutions.
  The question names the selected playlist and explicitly states that music files will not be deleted.
- Deleting the last open playlist creates an empty replacement first.
  The manager now handles closed playlists and avoids emitting deletion twice for non-favorite playlists already removed by Close.
- Verified the bin icon, cancellation, confirmed deletion of an owned empty test playlist, selection moving to another playlist, and absence after application restart.
  Focused native playlist regressions pass.
- Rechecked the final compact popup: red-cross and Android Back cancellation preserve the temporary playlist; green-check confirmation removes it.
  Background navigation taps and the New playlist shortcut are blocked while confirmation is open.
  At 320 dp width the question wraps, both icons remain visible, and touch cancellation works.
  Removed both temporary empty playlists, confirmed their absence after restart, and restored the original emulator display size.
- Verified deleting the generated one-track Collection playlist left both source WAVs present with identical SHA-256 hashes before and after deletion.
**Completion (2026-11-05):**
- Moved last-playlist replacement into `PlaylistManager::Delete()`, so every caller keeps one open playlist without Android-specific setup.
- Added `DeleteHandlesOpenClosedAndLastPlaylists`, covering deletion of open and closed favorites, database removal, one deletion signal per playlist, and replacement of the final open playlist.
- Audited delete icons across the app. Actual delete actions use the bin icon; `list-remove` remains on close, unset, clear, and remove-from-list actions.
- The complete native playlist test binary passes. Physical-device verification remains tracked in item 9.

## 9. Verify Android changes on a physical device

**Status:** Planned

**Goal:** Confirm the emulator-verified changes on a physical Android phone before considering hardware validation complete.

**Next steps:**
- Verify mute, playlist long-press actions, cancellation, Undo/Redo, and toolbar usability.
- Verify folder/album saved-playlist creation with and without playback, both Files view modes, Back cancellation, and track persistence after restart.
- Verify equalizer scrolling, preset selection, saving, deletion, Custom persistence, and one-level Back navigation.
  Check slider endpoint drags with system gesture navigation enabled.
- Confirm the equalizer changes actual audio output, restores the baseline when reverted, and balances left/right channels correctly.
  Record the device, Android version, and audio output route used.
- Check narrow-screen and large-font usability, and persistence after an application restart.
- Record results and any device-specific issues here; emulator results alone do not close this item.

## 10. Make the Android equalizer clearer and more attractive

**Status:** Done (emulator flow verified; user reports playback continues on the FP5 and is unaware of a list-visibility issue; further physical-device verification remains item 9)

**Goal:** Provide a compact equalizer screen with clear sections and editable dB values in a wrapping band grid.
Keep this visual update Android-only.

**Implemented:**
- Grouped sound presets, preamp, bass, midrange, treble, and stereo controls into rounded, theme-colored sections.
- Replaced the Android gain sliders with editable bold blue dB boxes between up/down arrow buttons, with black frequency labels underneath.
  Arrows use the app's navigation icons with auto-raised, icon-only buttons like the playback Love control.
  Larger blue numbers and smaller regular-weight black dB units are separate; compact controls allow up to four bands per row, wrapping for narrower widths.
  The focused number has a light-blue rounded box, and selected digits retain their blue text instead of changing to black.
  Positive gains show a plus sign in green, negative gains a minus sign in red, and zero remains blue; selection retains the gain color.
  Band controls wrap into additional rows when needed instead of requiring horizontal scrolling.
  Arrow buttons have 48-pixel touch targets and change gain by approximately 1 dB, rounded to the existing engine steps.
  The boxes display the actual quantized gain; preamp retains its linear multiplier and Muted endpoint.
  Enter commits an edited value without closing the equalizer.
- Reduced section spacing and box padding.
  Section headings and frequency labels remain black even when equalizer controls are disabled, as requested.
- Stereo balance retains its horizontal slider with a block-shaped handle and a distinct disabled appearance.
- Replaced the desktop-style scrollbars with slim, theme-highlight-colored indicators without arrow buttons on the main screen and preset choices, retaining swipe scrolling.
- Replaced the large preset area with a compact selector, disk Save icon, and bin Delete icon.
  The selector opens the existing full-page list with a New option.
  New copies the current curve and asks for a unique name; saving creates it.
  With the user's approval, edits now retain the selected named preset and show an asterisk until the disk button saves over it.
  Edits remain live and are retained as a draft across restarts, with a Custom backup; selecting another preset does not overwrite the previous saved curve.
  Custom remains protected from deletion.
- Pre-amp, Bass, Midrange, Treble, and Stereo balance are foldouts.
  The top Sections selector offers All expanded, All collapsed, and One section at a time.
  The first-time default is All collapsed; the mode and each section's open state are remembered.
- Moved Enable equalizer above the presets, with a larger bold label, a 28-pixel checkbox, and a 56-pixel minimum touch-row height.
- Disabled gain controls provide an "Enable equalizer first" tooltip.
  Android also shows an inline explanation while disabled because touch-only tooltip presentation is unreliable.
- Preset and Collapse behaviour of sections labels sit above their selector buttons; buttons show only the selected value, without trailing navigation markers.
- Matched the Settings header's bold 18-point title and Back button, including its 32-pixel arrow icon and 48-pixel minimum height.
- Preserved edge-Back-safe slider insets, wrapping labels, full-page preset navigation, and existing audio processing/live-save behavior.
  Desktop controls are unchanged.

**Verified:**
- Built and installed the updated Android APK and inspected the active and disabled controls on the emulator.
- At 320 dp width with system font scale configured to 2.0, reached the final 16 kHz and stereo controls, opened preset choices and the Save editor, and returned with the header Back button.
- Dragged stereo balance to both endpoints without closing the editor.
- Rechecked wrapping gain controls at 320 dp width and reached the final controls by dragging the slim scrollbar.
  Confirmed the preset screen uses the same arrow-free scrollbar.
- Verified arrow adjustment, typed negative dB entry, Enter keeping the editor open, and persistence of the edited Custom gain after restarting.
- Verified foldout toggles and exclusive-section mode, New preset creation from the current curve, disk saving to the selected preset, persistence after restarting, and bin deletion of the temporary test preset.
- All six native equalizer regression tests pass, including numeric gain rounding, preamp conversion, and the mute endpoint.
  Formatting/whitespace checks pass.
- Physical-device validation remains tracked in item 9.

## 11. Remove the Collection setting for context-menu file deletion

**Status:** Done

**Goal:** Remove "Enable delete files in the right click context menu" from Settings > General > Collection.

**Implemented and verified:**
- Removed the Collection checkbox and its settings load/save path and constants.
- Removed the CollectionView "Delete from disk" context-menu action and its execution path. A legacy `delete_files` value is no longer read, so it cannot enable the action.
- Kept the separate Playlist delete-files setting and action unchanged.
- Android app target builds successfully; the full native suite passes (54/54).

## 12. Import and export equalizer settings as JSON

**Status:** Done on Android (emulator verified; physical-device verification remains item 9; a desktop variant is to be done on a separate branch)

**Goal:** Provide a location in Tools > Equalizer to store and retrieve equalizer settings as JSON files, with Import and Export actions.

**Decisions (agreed with the user, 2026-11-14):**
- Importing merges: presets from the file are added to the existing ones.
- Existing presets with the same name but a different curve are listed and replaced only after one explicit confirmation; identical presets need no confirmation.
- Importing also applies the file's selected preset, current curve, equalizer on/off state and stereo balance.
- This branch is Android-only; the desktop equalizer gets import/export on a separate branch.

**Implementation:**
- `EqualizerJson` (`src/equalizer/equalizerjson.h`) defines the versioned format: `format` `strawberry-equalizer`, `version` 1, `enabled`, `selected_preset`, `current` (preamp and ten gains), `stereo_balancer` (enabled and balance) and the named `presets`.
  Values are the stored slider steps (-100 to 100), so round trips are exact.
  The whole document is validated before anything changes: wrong format, newer versions, files over 1 MiB, missing or mistyped fields, out-of-range or fractional values, wrong band counts, empty or duplicate names and an unknown selected preset are rejected with a translated message.
- `Equalizer::ExportState()` and `ImportState()` are platform-neutral; the import merges presets, selects the imported preset without loading its saved curve, applies the current curve and settings with one engine update, and saves.
- Android: an "Import and export" navigation button below the preset row opens Tools > Equalizer > Import and export with Export to file, Import from file and a status line.
  Export uses the system save picker, prefilled with `strawberry-equalizer.json`; import uses the open picker without a type filter, because providers may report JSON files with a generic type, and relies on validation instead.
  Document-provider `content://` URLs are opened with `QFile`.
  Conflicts open a fourth-level Replace presets page (breadcrumb continued on a new line, as in Settings) listing the presets; Cancel reports that nothing changed, and Back returns one level.
  Equalizer Back navigation now returns exactly one level for nested pages.

**Verification:**
- Native tests: `equalizerjson_test` (round trip, 14 rejection cases leaving the state unchanged, conflict detection) and `EqualizerTest.ImportMergesPresetsAndAppliesStateWhichPersists` pass, together with the existing equalizer tests.
- Emulator: export wrote valid JSON with all 19 presets and the settings; a cancelled picker changed nothing; a non-JSON file and a version 2 file were rejected with their messages; importing a conflicting file showed Replace presets listing Rock, Cancel and Back left everything unchanged, and Replace and import applied the preset, curve, enabled state and balance.
  After a force-stop and an emulator restart, a new export contained exactly the imported presets, curve and settings.
  Back navigation returned one level at a time, and no app crash occurred.
- After rebuilding with fully encoded content URLs, export and a conflict-free import were rechecked on the emulator; the save picker opened in Documents.

## 13. Explore using Android's file picker for Files

**Status:** Done (local-files scope; non-local provider checks deferred and physical-device verification remains item 9)

**Goal:** Investigate replacing the app's desktop-style Files browser with Android's native file picker on Android.

**Scope decision:** Keep this item limited to local files and folders.
Arbitrary cloud/document-provider support is not part of this implementation.

**Implemented:**
- On Android, the Files tab already replaces desktop browsing controls with Choose files and Choose folder buttons that open the native system document picker.
  Windows and Linux retain their existing filesystem browsers.
- File selection supports multiple URLs; folder selection passes the chosen directory to the existing recursive song loader.
  Successful Files-tab selections replace the temporary Now playing playlist and start playback, without modifying a saved playlist or adding a Collection directory.
  Cancelling either picker returns without submitting a playlist change.
  The separate Add file and Add folder actions keep their existing playlist behavior.
- `AndroidStorage::LocalPathForUrl()` now retains read grants for local external-storage documents, including folder descendants, and individual local Downloads documents, and reloads them before Collection startup.
  The read-only path bridge supplies metadata, file enumeration and playback without copying music into app-private storage.
  See [Android storage access](ANDROID_STORAGE.md) for provider scope and permission lifecycle.
- Opaque individual Downloads IDs resolve through the authorized descriptor's regular local backing file; raw Downloads IDs retain their explicit path mapping.
  Downloads access uses retained read grants rather than assuming a converted filesystem path carries permission.
  MediaStore URL conversions still depend on provider and Android permissions.
  Generic cloud/provider-backed documents without a usable local path are not supported; unresolved selections report an error.
  When only some selected items resolve, the error is shown and the resolvable items are submitted.

**Validation:**
- Earlier emulator checks confirmed that Add file opens Android DocumentsUI and cancellation leaves the playlist unchanged.
- Feature audit point 20 verified local folder-granted WavPack discovery, metadata, playback, seeking and access after an app restart on the emulator.
  That check used an existing folder grant, not a fresh individual-file grant.
- On 2026-11-13, the native document-bridge, GStreamer file-source and song-loader test binaries passed.
  These tests do not establish Android picker UI behavior or fresh permission acquisition.
- Fresh UI checks initially encountered a blank window and repeated host-GPU emulator exits with graphics-context errors.
  A software-rendered emulator reached the main window after slow startup; temporary startup markers showed construction completing, and were removed afterward.
- Through Files > Choose files, Android DocumentsUI accepted two selected local files and returned to Strawberry with playback active.
  Android reported persisted read grants for both individual documents.
- Selecting one MP3 produced exactly one track in Now playing with its metadata and active playback.
  Cancelling either the file or folder picker preserved that one-track in-memory selection.
- Files > Choose folder opened the native folder picker and Android's access confirmation.
  Choosing SessionTest produced a five-track Now playing selection, matching its five supported audio files.
  The 16 saved playlists and their contents remained unchanged; all 1603 Collection entries were retained.
  Collection fields other than playback's skip count remained unchanged, and the database integrity check passed.
  Back navigates up within DocumentsUI before cancelling at its root.
  No physical-device or generic-provider result is claimed from these emulator checks.
- Removed all temporary startup instrumentation, rebuilt and signature-verified the non-debuggable release APK, and installed it without clearing app data.
  The clean release rendered successfully under software emulation, opened the native file picker and played a selected MP3 with metadata.
  Android still reported persisted read grants for the newly selected individual files and folder after the app restart and APK update.
  This does not independently prove uncommon-file access without reselecting a document after restart.
- Follow-up emulator checks selected a fresh local folder containing an MP3 at its root, a second MP3 in a nested folder, and a text file.
  Now playing contained exactly two tracks with four minutes total duration; the text file was not imported.
  A local MP3 selected from a dedicated Download subfolder also produced one track and active playback.
  This Downloads check used the external-storage provider, not the separate Downloads provider.
- A fresh folder grant also survived an app restart with functional read access.
  A WavPack fixture under that folder was classified by MediaStore as `application/octet-stream`.
  After restarting, choosing an M3U in Download that referenced the WavPack path loaded its metadata and started playback, without reselecting the music folder or the WavPack document.
  Android reported only the persisted read grant for that folder (`owned=0x0`, `persisted=0x1`), with no separate WavPack document grant.
  Test fixtures were removed afterward.
- Selecting the dedicated Downloads entry in DocumentsUI initially exposed a local-provider limitation.
  A real local MP3 returned `content://com.android.providers.downloads.documents/document/msf%3A1000000065`.
  Android retained its read permission, but Strawberry reported that it could not resolve a usable local path and did not import the track.
  The same file selected through the device-storage entry loaded metadata and played successfully.
  MediaStore listed its local path, identifying a Downloads URI-resolution gap rather than a missing file or decoder.
- Fixed and retested the Downloads gap using the provider-opened descriptor's actual backing path, without guessing opaque IDs.
  A fresh `msf:` MP3 selection through the dedicated Downloads entry loaded one track with metadata and active playback.
  A fresh individual Downloads WavPack grant also survived the clean release APK update and restart.
  The file was classified as `application/octet-stream`; selecting an M3U referencing its unchanged local path loaded metadata and started playback without reselecting the WavPack document.
  Android reported only persisted access (`owned=0x0`, `persisted=0x1`), and there was no covering folder grant.
  The M3U used a Downloads `raw:` URI, exercising that retained mapping too.
  The native document-bridge, GStreamer file-source and song-loader suites passed again; the final non-debuggable release was built, signature-verified and installed without clearing app data.
  The clean release also played the Downloads MP3; after deleting the owned fixtures, restarting with stale grants still reached the main window.
- Verified exporting the temporary Now playing playlist through its editor's Save button and Android's native create-document picker.
  Saving one MP3 as XSPF in Downloads produced valid XML with exactly one track, its metadata and the unchanged absolute local path.
  Reopening that exported document through Files > Choose files restarted playback with matching metadata, including after stopping and explicitly relaunching the app process.
  Cancelling a second save left the exported file unchanged.
  The native XSPF parser suite, including explicit-format export without a filename extension, passed.
  No application changes were needed for this flow.
  The emulator's picker offered only local providers, so it could not establish generic-provider rejection or mixed supported/unsupported-provider behavior.
- Repeated the local picker and export checks at a 320 x 640 dp portrait display (840 x 1680 pixels at 420 dpi).
  The Files description wrapped, both picker buttons remained visible, and the sidebar could scroll to the required tabs.
  Selecting an MP3 loaded metadata and started playback; the folder picker opened and could be cancelled.
  The playlist editor's toolbar wrapped while keeping Save reachable.
  Saving a one-track XSPF through the native picker and reopening it through Files both worked at this width.
  Cancelling the file picker preserved playback.
  The original emulator display configuration was restored and owned export fixtures were removed afterward.

**Deferred follow-up checks:**
- Verify explicit rejection of unsupported providers rather than assuming generic document-provider support.
- Verify mixed supported/unsupported individual-file selections using a suitable non-local document provider.
- Verify the picker flows on a physical device; normal-width and 320 dp portrait emulator checks have passed.
- Supporting arbitrary document providers would be a separate feature requiring more than the current local-path bridge.

## 14. Keep the side menu visible when opening Settings

**Status:** Done (Android emulator verified; narrow-screen and physical-device testing remain)

**Goal:** Keep the Android app's side menu visible and usable when opening Settings.

**Verified:**
- Settings opens inside the existing sidebar tab, leaving the sidebar visible.
- Breadcrumbs and Back navigate one level at a time; root Back returns to the previous sidebar tab.
- Switching tabs keeps pending edits. Apply commits without leaving Settings, and Cancel discards edits and returns to the previous tab.
- The 115% Settings and Tools button text and existing larger icons fit on the tested emulator screen.

**Remaining validation:**
- Verify narrow-screen and physical-device behavior; leave desktop Settings unchanged.

## 15. Clarify the Collection empty-state action

**Status:** Done (Android emulator verified; physical-device verification remains item 9)

**Problem:** The Android Collection empty state says "Click here to add some music", but tapping it opens Settings rather than an add-music flow.

**Goal:** Make the Collection empty-state action and its text agree, so users know how to add music and the tap leads to the expected place.

**Implemented:**
- Keep the existing action, as agreed: `CollectionView::EmptyClicked()` emits `ShowSettingsDialog`, which MainWindow connects to `OpenCollectionSettingsDialog()`, opening the Collection settings page rather than an unrelated settings overview.
- Android now says "Tap here to open Collection settings and add music".
  Empty-state title and action text wrap within the Android viewport so the explanation remains readable on narrow screens.
  Desktop wording and rendering remain unchanged.

**Validation:**
- The native Collection model suite passed, including a new regression verifying that a tap on an empty Collection emits the settings signal and a tap on a populated Collection does not.
  The native run also checks the unchanged desktop wording; the test has a separate Android wording expectation.
- The Android application and signed release APK built successfully.
- Used an isolated temporary Android user with a genuinely empty Collection, preserving the owner's existing Collection, playlists and settings.
  The new action text rendered and tapping the empty Collection opened Settings > General > Collection.
  Back followed the existing Settings hierarchy and returned to Collection.
- From that page, opened Music folders > Add new folder, granted access to an owned one-MP3 folder through the native picker, returned and applied the settings.
  Returning to Collection showed the fixture's artist instead of the empty state.
- At 320 dp portrait width, verified that both the full empty-state title and the explanatory action wrap visibly.
  Android text measurements use the active painter's font metrics, avoiding a clipped title when device font metrics differ from the default metrics.
  Removed the temporary user and owned fixtures, and restored the original emulator display configuration.

## 16. Verify Smart Playlists on Android

**Status:** Done (generators and preview/play behavior verified on the FP5; broader device verification remains item 9)

**Goal:** Confirm that Smart Playlists are discoverable and their common workflows are usable on Android.

**Implementation:**
- Keep the browser and editor embedded under the Smart Playlists sidebar tab, with breadcrumbs, one-level Back navigation and the original browser selection and scroll context.
  Only the active browser, wizard page or choice subscreen is interactive.
- Reuse the existing wizard pages, controls, rule validation, previews and generator serialization.
  Android uses wrapping, vertically arranged controls, scrolling pages, 48 dp minimum buttons and rows, and full-page choices instead of combo popups.
  Text fields use the Android keyboard without desktop tag-completion popups.
- Keep keyboard focus while validation updates the embedded wizard, and dismiss the keyboard before handling Back.
  Remove application-wide event filters and control callbacks before destroying the editor.
- Tap a smart playlist to open a reusable preview without starting playback; keep an active or favorited preview intact when opening another.
  Edit and Delete are available through long press, alongside the existing playlist actions.
  Desktop wizard layout and behavior remain unchanged.

**Verification:**
- Created a custom definition, edited its name and Artist rule, selected descending Album Artist sorting and a three-song limit, and saved it.
  Reopened it after process replacement and verified its controls retained the definition.
- Activated the saved definition and confirmed three generated tracks were added; started playback through the normal player control and confirmed Android's media session reported playing.
- Verified full-name text entry, keyboard dismissal, Back to the browser without exiting the app, full-page field/search choices, and cancellation without modifying the saved definition.
- At 320 dp portrait width, navigated through search, sorting and Finish, checked wrapping and reachable navigation, and verified a cancelled name edit did not replace the saved name.
  Restored the emulator display configuration afterward.
- Added a native model regression covering create, edit, reload and delete, including multiple rules, sorting, limits, name and dynamic mode.
  The model, search and query-generator test suites pass.
- Built, signed, signature-verified and installed the Android release APK as an upgrade preserving application data.

**FP5 feedback (2026-11-14):** Opening a smart playlist starts playback, but the user cannot view its generated track list and does not see the tracks in Queue; no error is shown.
Investigate the generated playlist destination, navigation and queue semantics on the FP5.
Clarify the desired list/queue behavior before changing playback or replacing an existing playlist, then add regression coverage and verify the complete flow on the emulator and FP5.
The user also reported that a restore-defaults confirmation appeared while trying to edit a smart playlist and the FP5 interface stopped responding while playback continued.
The Android restore confirmation now uses the app's nonblocking, touch-compatible confirmation overlay instead of a desktop-style message box; the actual FP5 issue still needs verification, and the restore action must only run on explicit confirmation.
Android toolbar actions are flat and aligned in one row when at least 240 dp is available, with text labels in landscape and icon-only controls in portrait.
On narrower surfaces they wrap to preserve the minimum 48 dp touch targets.
Accessible names distinguish Edit from Restore defaults in both orientations.
On the emulator, Back dismissed the restore warning without restoring defaults, and the selected smart playlist's Edit button opened its editor.
After installing the updated APK on the FP5, the user confirmed that Edit opens the editor and Back dismisses the restore warning without a freeze.
The flat, orientation-aware toolbar has been checked on the emulator, but not yet on the FP5.
The user also reported that only Newest tracks works; other smart playlists need further investigation.

**Earlier Open behavior (2026-11-14; superseded by the preview below):**
- Cause: on Android, Open used the desktop double-click preferences, which Android hides and which default to Append and never play.
  Every smart playlist silently appended its tracks to the end of whichever playlist was current, without playing or changing the view, so only an already visible playlist appeared to change.
  The selected row was used correctly, and the generated SQL was not at fault: a native regression shows that all defaults except Ever played produce tracks for an unplayed library.
- As agreed at the time, Open behaved like double-tapping in Collection or Files: it replaced the Now playing playlist and started playing it.
  Afterwards it switches to the Playlists tab showing Now playing; Back returns to the playlist list.
  Long-press actions keep their explicit add, queue and create-playlist behavior; desktop behavior is unchanged.
- Emulator verification: 50 random tracks, Never played and Dynamic random mix each replaced Now playing (50, 20 and 20 tracks) and started playback, Back returned one level, another saved playlist kept its 60 tracks, and no crash occurred.
- FP5 verification (2026-11-15): 50 random tracks, Never played and Dynamic random mix opened Now playing with 50, 20 and 20 tracks respectively and started playback.
  Back returned to the playlist list after opening Dynamic random mix.
  The toolbar was icon-only in portrait and showed five labelled actions in one row in landscape.
  The collection scan was still in progress during this check; other generators and saved-playlist preservation were not rechecked on the FP5.
- Additional FP5 verification (2026-11-15, while the collection scan was at 49%): All tracks opened 2,455 tracks; Never played, Last played and Most played each opened 20 tracks; Ever played opened one track.
  Each generated list appeared under Now playing and Open started playback; playback was paused after each check.
  Playlist 1 remained present but contained zero tracks, so preservation of a populated saved playlist could not be verified on this device.
  Repeat the generator checks and verify a populated saved playlist after the collection scan completes.
- Final FP5 verification (2026-11-15, after the full collection scan): Open started playback for All tracks (3,152), Newest tracks (20), 50 random tracks (50), Ever played (1), Never played (20), Last played (20), Most played (20), Favourite tracks (20), Least favourite tracks (20), and Dynamic random mix (20).
  A temporary saved 50-track playlist retained all 50 tracks after opening the generators; it was removed after the check.
  Now playing was restored to its original single 3:20 track and left stopped.

**Preview update:** Tapping a smart playlist now opens its generated tracks without starting playback.
Opening another reuses an inactive, non-favorite preview, while preserving the active playlist and favorited previews.
On an opened playlist, the main Play button starts that playlist even if a different one is playing; normal pause/resume remains available on the active playlist.
The user confirmed the preview, long-press actions, playback switching, pause/resume and Back on the FP5.
Native regressions cover preview reuse, preservation and cancellation of superseded generation.

## 17. Make Android checkboxes touch-friendly

**Status:** Done (native widget tests and emulator verified)

**Goal:** Review Android checkbox sizes and touch targets throughout the app, using the controls in Tools > Equalizer as the reference: a 28 x 28 px indicator in a 56 px row.

**Implementation:**
- Inventoried 173 checkbox declarations across 35 UI forms, including Settings, Equalizer, Smart Playlists, collection/song/cover dialogs and optional desktop-only tools.
  Existing feature and platform guards remain unchanged.
- Apply one shared Android presentation to ordinary checkboxes when they are polished or shown, covering dynamically created controls without separate per-page copies.
  Indicators are 28 x 28 dp and rows are at least 56 dp high; labels wrap and the complete row is tappable.
  Existing larger minimum heights are retained.
- Preserve the original checkbox, text, checked/partial/disabled states, keyboard behavior, accessibility and signals.
  Layout responds to font and right-to-left changes.
  Settings and Equalizer reuse the same helper.
- Give checkable section headings, such as proxy authentication, the same indicator size and a minimum 56 dp header target, while retaining native child enable/disable behavior.
- Enable the adapter only on Android.
  The portable helper is additionally compiled into its dedicated native test binary; desktop application controls are unchanged.

**Verification:**
- Seven native widget regressions check exact indicator/row dimensions, blank-row clicks, wrapped text at 150% Qt font size, right-to-left margins, disabled and tri-state behavior, keyboard/accessibility state, mnemonic display, cancelled/outside presses, idempotence, checkable headings and automatic adaptation of dynamic widgets.
  The widget suite and the three adjacent Smart Playlist suites pass.
- On the emulator at 320 dp portrait width with system font scale set to 130%, tapped the blank portion of the Equalizer enable row and verified its dependent controls became available.
  Toggled it back to its original state.
- On Settings > General > Behavior, tapped blank checkbox-row padding and verified the indicator changed.
  Cancelled, reopened the page and confirmed the original indicator state was restored without applying changes.
- Built and installed the Android release upgrade and restored the emulator's display and system font defaults.

**Next item:** 20, sidebar arrangement from Settings.

## 20. Arrange sidebar tabs from Settings

**Status:** Done (native widget tests and emulator verified)

**Problem:** On Android, dragging the sidebar scrolls it, so tabs can no longer be reordered by dragging as on desktop.

**Goal:** Add a Settings page where users can change the order of the sidebar tabs and hide optional tabs.

**Implementation:**
- Settings > User interface > Sidebar opens a full-page arrangement editor, retaining the sidebar, breadcrumb and one-level Back navigation.
  Select a tab, move it up/down and toggle its visibility.
  Labels and navigation buttons wrap on narrow screens.
- Settings itself can move but cannot be hidden, so hidden tabs can always be restored.
  Disabled streaming services remain listed in the editor with an explanation; arranging or showing one does not enable its service.
  Unsupported Android Devices is not offered.
- Keep order and visibility edits pending until Apply or OK.
  Cancel discards unapplied changes, including changes made after Apply.
  Back preserves the editor's selection and scroll position.
- Store order in the existing `tab_<name>` keys and Android visibility in `tab_hidden_<name>`.
  Retain positions and hidden preferences for disabled services, including when settings are saved during shutdown.
  Desktop continues to use its original controls and ignores Android visibility preferences.
- Apply without restarting or resetting the active Settings subpage.
  Track the previous page by widget rather than index, and resolve the Settings index dynamically after reordering.
  Closing Settings returns to a visible page; if only Settings remains, its overview stays available.
- Hidden tabs do not contribute to custom sidebar sizing or painting.
  This also avoids drawing their icons at empty tab rectangles.

**Verification:**
- Seven native sidebar-editor regressions cover pending edits, Apply/OK/Cancel, active-page preservation while Settings moves, protected Settings visibility, disabled-service re-enabling, restart reconstruction, desktop visibility isolation, hiding all optional tabs and narrow layout with a 150% Qt font.
- An additional FancyTabWidget regression verifies hidden tabs reserve no sidebar height and paint no icons.
  The sidebar editor, FancyTabWidget and Android checkbox suites pass together.
- Built, signed, verified and installed the Android release upgrade.
  On the emulator at 320 dp portrait width with system font scale set to 130%, moved and hid Queue, then cancelled and reopened to verify its original order and visibility.
- Moved Context below Settings, hid it and applied: the current Sidebar settings page remained open and reported eight visible tabs.
  Restarted the app and reopened the editor to verify Collection/Queue/Playlists remained first, with Context's reordered hidden preference retained.
  Restored Context to its original first position and visibility through the editor, confirmed nine visible tabs, and restored emulator display/font defaults.

**Next item:** 21, remove sidebar scroll arrows without losing touch scrolling.

## 21. Remove the navigation/menu bar scroll arrows

**Status:** Done (native tests, emulator and FP5 verified)

**Problem:** The Android sidebar still shows the tab bar's scroll arrow buttons when the tabs overflow, a leftover from before the sidebar could be scrolled by dragging.
The user also requested removing these arrows from the navigation/menu bar when testing on the FP5; this is the same planned change, not a separate duplicate item.

**Goal:** Remove the scroll arrows on Android, so dragging is the only way to scroll the sidebar.

**Implementation:**
- Touch scrolling disables Qt's arrow buttons; desktop initialization retains them.
  Keep the touch sidebar's minimum height small so disabling arrows does not force the entire tab list onto the screen.
- Give the hidden arrow controls zero size while touch mode is active.
  Qt's pixel-wheel range otherwise includes their stale geometry, preventing the last tab from being fully reached.
  Leaving touch mode restores ordinary arrow sizing and behavior.
- Keep tap-to-select and drag-without-selecting behavior.
  Compensate Qt's wheel-direction inversion so vertical dragging works the same way in right-to-left layouts.

**Verification:**
- All ten FancyTabWidget/touch-scrolling tests and the seven sidebar-editor tests pass.
  New regressions cover a small arrowless viewport, restoring desktop arrows, dragging to and tapping the last tab, and right-to-left drag direction.
- Built, signed, verified and installed the Android release upgrade.
  On the landscape emulator, checked actual widget geometry: both arrows were hidden and zero-sized, and the final tab occupied rows 150 through 215 in a 216-row viewport.
  Dragging kept Radios selected; tapping the last row selected Settings.
  Reverse dragging returned to the first tab without selecting it until tapped.
- Restored portrait and confirmed the nine-tab sidebar fit without arrows.
  Rotation, display and font settings were restored.
  Temporary native geometry diagnostics were removed from the final build.
- Verified on the FP5 (Android 15, 2026-11-15) with the installed final build, using adb-injected gestures.
  In portrait the ten-tab sidebar showed no arrows.
  In landscape no arrows were shown; dragging the sidebar reached Settings, fully visible, while Playlists stayed selected.
  Tapping Settings selected it, and dragging back to Context left the Settings page shown.
  Rotation was restored afterwards.

## 22. Build and bundle a Spotify GStreamer plugin for Android

**Status:** Done (Android Spotify removed following investigation; desktop unchanged)

**Problem:** Spotify playback requires a GStreamer plugin that is not included in the Android SDK, so Spotify is currently disabled on Android.

**Goal:** Investigate building and bundling an Android-compatible Spotify GStreamer plugin to restore Spotify playback.

**Decision (2026-11-29):** Remove Spotify from Android builds at the user's request. Playback with the user's developer app ID failed even with the desktop-shaped client-token payload. Spotify's [Developer Policy](https://developer.spotify.com/policy) limits an application to one client ID and restricts alarm functionality without written approval and integration with other services' streams or content. The user does not want the alternative that requires the Spotify app. These policy concerns and the unsuccessful playback tests led to removing the Android service and plugin build options; desktop Spotify support remains unchanged. The investigation below is historical.

**Policy risk:** Spotify's policy prohibits alarm functionality in an application using its platform without written approval; whether an alarm restricted to non-Spotify sources would satisfy this policy is unclear. Using Spotify's app for playback would not by itself resolve that question. Under Spotify's [Developer Terms](https://developer.spotify.com/terms), noncompliance automatically terminates the developer licence, and Spotify may revoke app credentials, restrict platform access or require data deletion, potentially without notice. These are possible consequences, not predictions; written clarification or approval from Spotify would be needed to resolve the policy question. Spotify remains excluded from Android builds.

**Removal validation:** The Android native library built without Spotify service objects or plugin registration. Reconfiguration with the former Android Spotify options enabled still excluded Spotify and removed the obsolete cache entries and staged plugin licences. The desktop Spotify request tests passed. Android 34 packaging succeeded with JDK 17, including a full Java recompilation; the resulting debug-key-signed APK launched on the emulator. Qt's default APK target still selects the problematic Android 37 installation on this machine.

**Initial findings:**
- The installed Android GStreamer 1.28.8 SDK contains no Spotify plugin files; CMake currently forces `HAVE_SPOTIFY` off on Android.
- The upstream plugin is [`gst-plugin-spotify`](https://gstreamer.freedesktop.org/documentation/spotify/index.html), providing `spotifyaudiosrc` from `gstspotify`.
  [Release 0.14.4's manifest](https://github.com/GStreamer/gst-plugins-rs/blob/0.14.4/audio/spotify/Cargo.toml) declares MPL-2.0, Rust 1.85 or newer, librespot 0.8 and static/cargo-c build features.
  This matches the app's minimum plugin version, but does not itself establish that Android cross-compilation or static registration works.
- [Upstream authentication requirements](https://github.com/GStreamer/gst-plugins-rs/blob/0.14.4/audio/spotify/README.md) include Spotify Premium and an access token with the `streaming` scope.
- Bundling the plugin alone did not restore Android login: the shared `OAuthenticator` rejected Android browser authentication.
  Spotify's opt-in PKCE login was subsequently implemented independently of the provider flows in item 24.

**Cross-build investigation:**
- Cross-built the upstream 0.14.4 source at commit `95a7172f82d0ec816e4e89111a762c24d5c47b22` with its lockfile, Rust 1.85.0, cargo-c 0.10.13, the Android arm64 target, NDK 27.2 and the GStreamer 1.28.8 Android SDK.
  The debug static archive exports `gst_plugin_spotify_register` and `gst_plugin_spotify_get_desc`.
- An isolated Android link probe linked that archive against the existing `libgstreamer_android.so` without bundling another GStreamer API.
  An arm64 probe running through the x86-64 emulator's native translation registered the plugin and found `spotifyaudiosrc`, reporting version `0.14.4-95a7172`.
  The standalone probe suppressed the app's built-in static plugin initialization, which requires an Android Java VM, so this is not a test of registration inside the app or of playback.
- The locked Spotify dependency tree uses `rustls-native-certs` 0.8.2, whose Unix backend probes filesystem certificate locations or honors `SSL_CERT_FILE` and `SSL_CERT_DIR`.
  The app's GStreamer TLS setup instead uses `CA_CERTIFICATES` for GLib; these are separate mechanisms.
  Do not assume the bundled GLib CA configuration makes Spotify's Rust TLS trust work on Android.
- The archive and probes are experimental session files, not a reproducible project build integration or a release-size measurement.
  No APK was modified or installed for this test.
- A default-off Android registration probe now accepts a separately cross-built static archive and links it into Strawberry against the existing GStreamer shared library.
  The experimental app registered `spotifyaudiosrc` on the emulator, and remained running; the Spotify service and login stayed disabled.
  This debug-archive probe APK was approximately 46 MB, versus approximately 34 MB for the earlier normal APK; this is not a release-size benchmark.
  Spotify playback, reproducible dependency builds and distribution licensing remain unverified.
- An isolated arm64 emulator probe using `rustls-native-certs` 0.8.2 and rustls 0.23.35 found zero certificates with neither `SSL_CERT_FILE` nor `SSL_CERT_DIR` set.
  Pointing `SSL_CERT_FILE` at a copy of the GStreamer SDK's packaged CA bundle loaded 141 certificates, and a public HTTPS handshake succeeded.
  A local test with a separate test CA verified that an unknown issuer and an incorrect hostname were rejected.
  This tests the Rust TLS dependencies separately, not the plugin's app process.
- The default-off registration probe now configures Rust's `SSL_CERT_FILE` from GStreamer's `CA_CERTIFICATES` after checking that the bundle contains readable PEM certificates.
  It preserves nonempty explicit Rust certificate overrides without validating them, and reports a missing or invalid bundled path or an empty override rather than registering the probe.
  Portable tests cover path selection and failure cases, and the changed Android sources pass a toolchain syntax check.
  The new setup has not yet been tested in an Android app process; verify Rust root loading and actual Spotify connections before claiming Spotify TLS works.
- An uncommitted test patch in the probe APK then played a `spotifyaudiosrc` pipeline with a deliberately invalid access token inside the app process on the arm64-translating emulator.
  With the bundled path in `SSL_CERT_FILE`, the app connected to a Spotify access point on port 4070 and Spotify rejected the login with "Bad credentials".
  Port 4070 only comes from a successful HTTPS `apresolve.spotify.com` answer, because librespot's fallback is `ap.spotify.com:443`; the Rust TLS handshake therefore verified against the bundled roots.
  As a negative control, pointing `SSL_CERT_FILE` at a file without certificates made librespot's HTTP client setup fail before connecting; the element reported a caught panic and the app stayed running.
  The patch was removed afterwards and the build reconfigured with the probe off.
  This verifies TLS trust in the app process, not a valid login or playback.
- [dist/scripts/build-android-gst-plugin-spotify.sh](dist/scripts/build-android-gst-plugin-spotify.sh) originally reproduced the 0.14.4 archive build with SHA-256-pinned source, Rust 1.85.0, cargo-c 0.10.13 and `--locked` crates, without debug information or local build paths.
  The historical script now pins 0.15.4+fixup and requires Rust 1.92.0; Android builds no longer accept its archive.
  It also outputs the plugin's MPL-2.0 licence, the linked crates with their declared licences (231 for arm64), and a build manifest with the archive checksum.
  A release arm64 archive from the script (28 MB, versus 204 MB with debug information) registered `spotifyaudiosrc` in the app on the emulator, which stayed running; the probe APK was about 39 MB.
  The build was then restored with the probe off.
- The script collects the licence and notice files of the plugin and all 230 linked crates, including nested third-party notices while preserving their paths; for governor, librespot and Symphonia, whose published crates omit root licence files, it downloads the files from the recorded upstream commits pinned by SHA-256.
  With the probe enabled, CMake requires these licences next to the archive and bundles them under `assets/licenses/gst-plugin-spotify/`.
  The earlier emulator APK contained the then-collected licence files and still registered `spotifyaudiosrc`; the expanded nested-notice bundle has not yet been packaged into an APK.
- The build script now also emits `gst-plugin-spotify-source.tar.gz`, containing the pinned upstream source archive, package source directories for every target-specific crate in the linked dependency tree, and the generated licence inventory and texts.
  The arm64 source bundle built successfully (21 MB compressed) and includes all 230 dependency source directories; keep it with its build manifest and publish it alongside any corresponding APK so recipients can obtain the source.
- A technical review of the pinned manifests and MPL-2.0 terms confirms that `gst-plugin-spotify` and the linked Symphonia crates are MPL-2.0; librespot 0.8.0 is MIT, not MPL-2.0.
  An APK containing licence texts alone is not enough for distributing the MPL-covered executable: recipients must also be told how to obtain the corresponding source in a reasonable and timely way, and source-form notices and MPL terms must be preserved.
  The arm64 inventory (231 entries, 25 distinct expressions) was reviewed: it contains nine MPL-2.0 entries including the plugin, a dual-licensed LGPL-3.0-or-later/MPL-2.0 crate, Unicode-3.0 and CDLA-Permissive-2.0 dependencies, and otherwise permissive terms; it has no GPL-only expression.
  The `webpki` crate lacks a Cargo license field but its ISC-style license and nested Chromium/BetterTLS notices are now included in the bundle.
  This technical review is not legal clearance; the release source-delivery location and process remain unset.

**FP5 playback test (2026-11-18):**
- The opt-in Spotify build authenticated successfully and returned to Strawberry.
  Playback failed with "track is not available", including after updating the plugin from 0.14.4 to 0.15.4; both use librespot 0.8.0.
- The failure resembles reported Spotify audio-key restrictions affecting some accounts ([librespot issue 1649](https://github.com/librespot-org/librespot/issues/1649) and [discussion 1685](https://github.com/librespot-org/librespot/discussions/1685)).
  The app's error is generic, so the cause is not confirmed and another track-loading failure is possible.

**Investigation update (2026-11-27):**
- Strawberry requests Spotify's `streaming` scope in [`spotifyservice.cpp`](src/spotify/spotifyservice.cpp) and passes the OAuth access token to `spotifyaudiosrc` in [`gstenginepipeline.cpp`](src/engine/gstenginepipeline.cpp).
  The account is Premium, and Strawberry's own Spotify login and metadata access worked on the FP5.
- The tested Android plugin is `gst-plugin-spotify` 0.15.4+fixup, which uses librespot 0.8.0. Upgrading from 0.14.4 to 0.15.4 did not change the failure, so the previously known pre-0.8.0 incompatibility is not a good fit.
- In the pinned plugin source, `PlayerEvent::Unavailable` is converted to the GStreamer `ResourceError::NotFound` message "track is not available". Librespot emits that event when track loading fails, so this generic message does not identify whether the underlying cause was an audio-key refusal, account eligibility, a missing Premium entitlement, or another load/decode/network error.
- A fresh FP5 reproduction with a temporary warning/error log bridge exposed the underlying librespot error: `Unable to load audio item ... FailedPrecondition ... FaultyRequest(INVALID_CREDENTIALS)`. This occurs during track metadata loading, before an audio-key request; the same attempt did not log `audio key error 0 1`. The audio-key restriction hypothesis therefore does not explain the reproduced failure.
- Source tracing reveals a likely client-ID mismatch: Strawberry obtains its OAuth token using the Android Spotify client ID configured in Spotify settings, then passes only the token to `spotifyaudiosrc`. The plugin creates `SessionConfig::default()` instead of receiving Strawberry's client ID; on Android, that selects librespot's own Android client ID. Librespot's Login5 code documents that stored credentials must match the client ID used to obtain them, making this a strong candidate cause of `INVALID_CREDENTIALS`.
- The pinned plugin does not enable GStreamer's `log` feature or register a logger for librespot's `log` facade, so the underlying reason was hidden in ordinary device logs. The diagnostic logger and APK were built locally only; no source code change was committed for that instrumentation.
- Librespot [issue 1649](https://github.com/librespot-org/librespot/issues/1649) reports `audio key error 0 1` on librespot 0.8.0. [Issue 1735](https://github.com/librespot-org/librespot/issues/1735) reproduced that error for one Premium account while another Premium account played the same tracks on the same machine and binary; it was closed as a duplicate of 1649.
- The librespot maintainer describes 1649 in [discussion 1685](https://github.com/librespot-org/librespot/discussions/1685) as account-specific restrictions recently enforced by Spotify and says no client-side fix is known. [PR 1869](https://github.com/librespot-org/librespot/pull/1869) likewise identifies a Spotify access-point audio-key refusal and explicitly says its proposed change only fails faster and more clearly; it does not restore playback.
- A [reported Spotify support response](https://community.volumio.com/t/2026-spotify-plugin/77605/30) says legacy eSDK v1 playback is being phased out and only accounts that used such a device within the previous year remain eligible. This is a third-party report of a support response, not a published Spotify technical specification.
- **Assessment:** The reproduced failure is a Spotify Login5 rejection, not an audio-key refusal. A Strawberry/plugin client-ID mismatch was identified as a candidate cause; the subsequent client-ID test and its limitations are recorded below. The upstream account-restriction evidence is background only unless a future test reaches the audio-key request.
- Normal APK packaging is currently blocked by the local Android SDK/build toolchain (missing API 37; the API 34 fallback hits a D8 failure in `ClockActivity$1`). The diagnostic APK was repacked from the prior APK and installed in-place on the FP5; its app data was preserved.

**FP5 client-ID test (2026-11-28):**
- A local test build adds an Android-only client-ID handoff and a temporary `client-id` property to the generated plugin source. The user confirmed the ID saved in Strawberry matches their Spotify Developer Dashboard, and reauthorized Spotify.
- Playback still failed. The credential-safe log reported `FaultyRequest(BAD_REQUEST)` from Login5, followed by the generic "track is not available"; it did not report an audio-key refusal. A change in the Login5 error alone does not prove that the configured ID reached librespot or establish why the request was rejected.
- A second diagnostic APK read the plugin property back without logging its value: the ID was configured, the property existed, and its value matched Strawberry's configured ID. The next playback attempt still returned Login5 `FaultyRequest(BAD_REQUEST)`. The patched plugin's source copies that property into `SessionConfig`, and librespot uses the session ID for Login5 stored-credential requests; the ID inside the actual request was not separately logged. The mismatch alone is therefore not a sufficient explanation for the failure.
- Librespot's `spclient.rs` obtains the Login5 client-token header using its default Android client ID even when `SessionConfig` has a custom ID. Its source warns that requesting a client token with the session ID only works on macOS and Windows, so substituting the custom ID is not a proven fix. Whether Spotify rejects this combination or the custom app's credentials for another reason remains unverified. `BAD_REQUEST` is a Login5 protobuf error here, not evidence of an HTTP 400 response.
- A separate FP5 diagnostic changed only the Android client-token request to use the configured session ID. Boolean-only diagnostics confirmed the ID was nonempty and differed from librespot's Android default. Spotify rejected the initial client-token request with HTTP 400 (`InvalidArgument`), before Login5 could be attempted; playback again failed. A custom-ID client token is therefore not a usable fix in this tested configuration, and this result does not establish why the earlier default-token Login5 request returned `BAD_REQUEST`.
- The test build's plugin changes exist only in the ignored generated build tree, and the Strawberry changes are uncommitted. The FP5 settings screen also became unresponsive during testing; a force-stop and restart restored responsiveness, but its cause was not established.
- After failed playback the user reported that the affected saved album could not be closed, even after repeated taps. Android reported no ANR. A temporary touch trace showed the taps were received by the old `ErrorDialog` over the album list, not the album tree. Android's error page had been parented to that hidden dialog because the main window constructed it without a parent. A test build parented the dialog to the main window; the user confirmed the error was visible and dismissible and the album worked afterward. A separate tree trace also found that a double-click can discard the next tap, but clearing that flag alone did not resolve the reported overlay.

**Alternative OAuth test (2026-11-28):**
- The pinned librespot 0.8.0 OAuth example uses PKCE with its built-in Keymaster client ID and `http://127.0.0.1:8898/login` redirect. A temporary Android diagnostic build configured that identity and redirect for authorization and the session client-ID handoff, while retaining Strawberry's additional library and follow scopes; librespot's client-token request still uses its default Android ID. The user approved this test on a separate emulator and reported that Strawberry showed logged in. The session ID was not independently read back in this test.
- Opening an album produced an "API rate limit exceeded" message, as reported by the user; no HTTP status or `Retry-After` was captured. A one-track playlist using a direct Spotify URI then reached playback without an album lookup. Playback failed with "track is not available", and credential-safe librespot logs reported `Unable to load audio item ... FailedPrecondition ... FaultyRequest(BAD_REQUEST)`. Librespot raises this error from Login5 and obtains the audio item before requesting the audio key; this attempt does not establish an audio-key refusal. The alternative authorization therefore did not restore playback in this diagnostic configuration.
- The diagnostic build is not a release fix: the local redirect and identity changes were removed from the tracked source after building, and the plugin's client-ID property remains only in the ignored generated build tree. No account data was copied from the FP5.
- The original emulator rejected an in-place APK update for insufficient storage and afterwards no longer listed the Strawberry package; whether its app data remains could not be verified. The alternative OAuth test instead uses a newly created, separate emulator with more storage.

**Desktop comparison (2026-11-28):**
- A separate Linux diagnostic using librespot 0.8.0, the same example OAuth client and scopes, and the same test track received a fresh authorization from the user's account. Its connected session reported that its client ID matched the example identity. Playback succeeded: a measurement-only sink received non-silent decoded audio; no audio or tokens were saved. This confirms that this account and track worked in the tested desktop configuration, but does not by itself identify why Android's Login5 request failed.
- A follow-up Android diagnostic logged only boolean comparisons of the request IDs before serialization, not the IDs or credentials. The direct-track attempt again returned Login5 `BAD_REQUEST`: the Login5 request used stored credentials and the Keymaster ID, while the client-token request used the Android-default ID and did not match the session ID. This confirms the mismatch in request construction, but does not prove that it caused the rejection.
- In a separate emulator build, only the Android client-token request ID was changed to match the Keymaster session ID. Boolean-only diagnostics confirmed the match. Spotify rejected the client-token request with HTTP 400 (`InvalidArgument`), before the Login5 request was sent, and playback failed. Matching the IDs alone is therefore not a fix in the Android client-token configuration; this is a different test from the earlier custom developer ID.
- With the user's approval, another temporary emulator build kept the Keymaster session ID but changed the client-token request to the desktop client version and a synthetic Linux platform payload. The remaining session and HTTP user agent stayed Android. Boolean-only logs confirmed that the client-token ID matched the session and that Login5 used stored credentials and the Keymaster ID; the user confirmed hearing the same Spotify test track. This demonstrates playback in that diagnostic configuration, not a production-ready fix or proof that Spotify supports this combination. The album Web API rate-limit report remains unresolved, and only one track was verified.
- On a later retry in the same diagnostic emulator build, choosing "Click here to retrieve music" in the empty Spotify collection displayed `API rate limit exceeded (429)`. The HTTP response and `Retry-After` header were not independently observed, so the cause and duration are unknown; album browsing and playback were not retested in this retry.
- A further emulator-only build used the user's configured developer app ID for OAuth and playback, while retaining the desktop-shaped client-token payload. The user reported that browsing worked but playback failed. Credential-free diagnostics confirmed that the client-token ID matched the session ID, was neither the Keymaster nor Android-default ID, and used the desktop Linux payload; the playback error included `InvalidArgument` and HTTP 400. The Login5 diagnostic is logged before the client-token request completes, so it does not establish that Login5 was sent.
- Spotify's [Developer Policy](https://developer.spotify.com/policy) says an application may not use more than one client ID/security code, and also restricts applications integrated with other services' streams or content and alarm functionality. Whether and how those terms apply to this app and the diagnostic approach needs review; the successful experiment does not establish permission to ship it.
- Spotify's [Android SDK](https://developer.spotify.com/documentation/android) offers a documented App Remote alternative that controls playback in the installed Spotify app rather than playing audio through Strawberry's GStreamer pipeline. It requires the Spotify app and user authorization; its suitability, integration effort, and policy compatibility have not been tested or established.

The experimental Android service and plugin probe are no longer available. The observations above are retained to avoid repeating the same investigation.

## 23. Investigate Discord Rich Presence support on Android

**Status:** Investigated; blocked on licensing (feature stays disabled on Android)

**Problem:** Strawberry's Discord integration uses the desktop client's local IPC socket, which is not available on Android, so Rich Presence is currently disabled there.

**Goal:** Investigate whether a supported Android integration can publish the current playback activity to Discord.

**Findings (2026-11-15):**
- The only supported Android route is Discord's [Social SDK](https://docs.discord.com/developers/discord-social-sdk/core-concepts/mobile), generally available on Android 7.0+ with a standalone C++ API usable from Strawberry's NDK build.
- Since Social SDK 1.10 (August 2026), [Rich Presence without authentication](https://docs.discord.com/developers/discord-social-sdk/development-guides/setting-rich-presence.md#rich-presence-without-authentication) works on Android when the Discord app is installed and signed in, as on desktop.
  It needs only a registered application ID; no account linking, OAuth tokens or credentials would be stored by Strawberry.
  The activity types include Listening, which suits music playback.
- The transport between the SDK and the Discord Android app is not publicly documented, so it cannot be implemented independently like the desktop IPC backend.
- The SDK is a proprietary per-application download from the Developer Portal, licensed under the [Social SDK Terms](https://support-dev.discord.com/hc/en-us/articles/30225844245271-Discord-Social-SDK-Terms) as non-sublicensable and not published to a public package repository.
  Linking it into Strawberry, which is GPL-3.0 without a linking exception, would produce an APK that cannot be distributed in compliance with the GPL; this is an engineering assessment, not legal advice.
  Other GPL Android apps that use it, such as a [GameNative fork](https://github.com/johnuberbacher/GameNative-Discord-RPC/blob/master/app/libs/README-discord-social-sdk.md), keep the SDK out of the repository and make it an optional build-time drop-in.
- Testing would also require a Discord developer application, the downloaded SDK, and the Discord app installed and signed in on the test device.

**Decision:** Keep Discord Rich Presence disabled on Android and do not add the proprietary SDK to the repository or distributed APKs.

**Possible follow-up (only if requested):**
- An off-by-default, local-build-only option that links a separately downloaded SDK, for personal builds that are not distributed.
  It would need the user's own Discord application ID, a per-device opt-in (presence is visible to Discord friends), Listening activity updates driven by the existing playback signals, and clearing the activity on pause/stop.
- Revisit if Discord documents the Android RPC transport or releases the SDK under a GPL-compatible licence.

## 24. Restore and verify browser authentication on Android

**Status:** In progress (Qobuz browser login verified on the FP5; other provider flows remain unverified; browser login remains disabled by default)

The user reports that item 24 worked for the provider(s) available to test, but they do not have accounts for other streaming services to verify those flows. The remaining work is provider-specific validation, not a known failure of the tested login flow.

Android Settings > Streaming shows a small playback-testing status beside each available service: Subsonic, Tidal, Qobuz, Plex and Jellyfin are "Not tested". Spotify is no longer available on Android.
Radios are tested and working, so their button has no status label.
Successful sign-in alone does not establish working playback.

**Problem:** Browser login for Tidal, Qobuz, Last.fm, ListenBrainz and Genius is disabled on Android until its return flow and background lifecycle are verified.
This is the deferred follow-up to feature audit point 14, not a claim that provider logins have passed.

**Goal:** Restore supported browser-login flows without losing the callback while Android backgrounds or freezes an idle app.

**Qobuz implementation under validation:**
- `ENABLE_ANDROID_QOBUZ_BROWSER_AUTH` is an explicit, default-off Android build option for testing this provider without enabling the other deferred logins.
- A separate, non-sticky `shortService` foreground service keeps the stopped player's process alive for a bounded two-minute login attempt.
  Success, failure, cancellation and timeout release it; cancellation/timeout close the listener and abort the outstanding login request.
  It does not pretend that music is playing or reuse the media-playback notification.
- An unguessable callback path binds the response to its login attempt.
  Denials and responses without a fresh token report failure rather than reusing an existing session as a successful new login.
  Qobuz may omit the user ID, which the integration does not require; such a response is accepted without retaining an earlier ID.
- The Qobuz page offers Cancel login while waiting.
  Android Streaming settings save automatically, including fetched Qobuz API credentials, without Apply, OK or Cancel.
  Switches and choices save immediately; text saves when editing finishes.
  Each account-based service has a confirmed Reset service action that signs out and clears its saved credentials and preferences; other settings pages retain their pending-edit behavior.
  After process death, its pending-status marker explains that login was interrupted and must be retried; an old loopback listener cannot survive process recreation.
  This marker contains no credentials, authorization codes or tokens.
- Native authentication regressions and emulator lifecycle checks pass.
  The remaining real-provider checks must pass before enabling Qobuz browser login by default.
- On the FP5, the user confirmed Qobuz login persists after restarting when the fetched API credentials are first saved with Apply.
  The user also confirmed the automatic-save page works and its Apply/OK/Cancel buttons are gone.
  The user subsequently confirmed logout, fetching credentials without Apply, and a fresh login persisting after restart.
  The user also confirmed cancellation, a two-minute timeout, and successful retry after each on the FP5.
  Qobuz did not offer the user a provider-denial option; real-provider denial remains unverified, although native tests cover a synthetic denial.
  Keep the flow opt-in until that outstanding check is resolved.
- Auto-save signal regressions pass with the Qobuz and OAuth suites.
  On the emulator, enabling Qobuz without Apply persisted across an app restart; its page and preferences editor hide Apply/OK/Cancel and Back returns one level.
  This save-button behavior now applies to all Android Streaming pages, including Radio.

**Tidal deferred (2026-11-15):**
- The Android settings page labels Tidal as not implemented yet and offers a button to request support at https://github.com/dewitweb/strawberryflavor/issues.
  The button opens a new-issue draft, without submitting an issue.
  Login, API credentials and playback preferences are hidden; the Enable toggle remains available to control sidebar visibility.
  Desktop settings are unchanged.
- Real-provider testing is blocked by the lack of compatible application credentials; a personal Tidal account is not an application client ID.
  The placeholder APK compiled and packaged successfully; installation and on-device verification of this page remain outstanding.
- An experimental Tidal browser-auth implementation is available behind the default-off `ENABLE_ANDROID_TIDAL_BROWSER_AUTH` option.
  The Android app target compiles with the option enabled, and native OAuth tests cover callback state validation, denial, token exchange and cancellation.
  The settings page remains a placeholder, so this does not expose a usable Tidal login flow; real authentication, callback delivery and token exchange remain unverified.

**Last.fm implementation under validation:**
- `ENABLE_ANDROID_LASTFM_BROWSER_AUTH` is a default-off build option. It uses the bounded browser-auth foreground service and a fresh random loopback callback path for each attempt.
  Cancellation, timeout, failure and logout stop the listener and abort the pending session exchange.
- The Android scrobbler settings provide login and cancellation when the option is enabled. Apply Last.fm API credential changes before starting login; other settings likewise retain their Apply/OK/Cancel behavior.
- FP5 validation (2026-11-17): the opt-in APK installed and launched successfully. Applying the API credentials on the parent Scrobbler page opened Last.fm's authorization page. The browser initially appeared to stall after Allow access, but the user subsequently reported being signed in to Strawberry.
- The user confirmed that Strawberry remained signed in after fully closing and reopening it on the FP5.
- Denial, delayed return, and process recreation during an active login attempt remain unverified. Keep Last.fm browser login opt-in.
- Native `lastfmscrobbler_test` and `localredirectserver_test` both pass.

**Next steps:**
- FP5 feedback: Back dismissed Tidal's missing-client-ID message, but tapping its OK button did not.
  Tidal's configuration and authentication errors now use the same Android-safe, full-page message with a Close button as Qobuz; desktop message boxes are unchanged.
  Native action-page tests cover tapping Close on a notification without action buttons.
- Tidal's Android intent filter and Qt URL handler have been restored from commit `510bb5eb4`.
  The Android source compiled and the APK packaged; `aapt` confirmed the `tidal://login/auth` VIEW/BROWSABLE filter is present.
  Packaging used the installed Android API 34 compile SDK because the configured `android-37` platform path is missing (the installed API 37 directory is named `android-37.0`).
  Actual intent delivery on Android, OAuth state validation through this callback, and return to the active Settings page remain unverified.
  The Android OAuth start and callback guards remain in place, so this does not enable Tidal browser login.
- Test loopback redirects for Last.fm, ListenBrainz and Genius with playback stopped, including a delayed browser return and process recreation; implement a supported lifecycle or redirect solution where needed.
- Verify real provider login and token exchange, denial/cancellation, retry, persistence after restart, refresh and logout using accounts entered directly by the tester.
- Remove the Android browser-login guards and restore the buttons only after the corresponding flows pass; preserve desktop behavior, existing sessions, ListenBrainz's manual user-token option and browserless client-credentials authentication.

## 25. Add NAS network locations directly to the Android collection

**Status:** Done (real-device NAS use confirmed by the user)

**Problem:** Before this implementation, collection directories required local filesystem paths.
Users could not add an SMB NAS share directly with its server, share, and credentials; a network document provider in Android's file picker was not sufficient for the existing collection scanner.

**Goal:** Add a NAS music folder from within the app, scan it into the collection, and play its tracks without first copying them to local storage.
The first implementation uses manually entered SMB server/share/folder details and read-only access.
Automatic NAS discovery, built-in VPN connectivity, QuickConnect and other remote-access backends are out of scope.

Real-device NAS use has been confirmed by the user.
VPN connectivity is not required for this local-network implementation and remains outside this item's scope.
Show a short VPN tip behind an information button; do not build external-access setup into the app.

**Implemented:**
- Settings > General > Collection > Music folders > NAS locations provides full-page server/share/folder/account editors with an asynchronous connection check and explicit errors.
  The information button opens a short VPN tip, including the warning not to expose SMB directly to the Internet.
  Apply/OK saves pending locations; Cancel discards unapplied changes.
- A SHA-256-pinned, statically linked libsmb2 6.3 client provides read-only SMB2/SMB3 access with signing required.
  SMB1 and anonymous configuration are not offered.
  The license texts ship in the APK; build/dependency details are in [ANDROID_BUILD_GUIDE.md](ANDROID_BUILD_GUIDE.md#nas-client-dependency).
- Stable, credential-free virtual paths integrate with the existing collection scanner, QFile cover reads, a seekable TagLib stream, and the Android GStreamer QFile source.
  Desktop mounted-folder behavior and controls remain unchanged; the dependency defaults off on desktop.
- Location details and credentials are atomically encrypted using an Android Keystore AES-GCM key in the no-backup directory, not ordinary settings or playlist URLs.
- After counting files, NAS scans publish newly discovered tracks per completed folder, making progress visible in the collection without waiting for the entire NAS tree.
  Existing-track updates, deletions/unavailability, folder changes and expiry remain deferred until the full scan succeeds.
  Cancellation or a failed NAS operation keeps already published additions but discards those pending changes.
  SMB folders use startup/manual collection scans, not native filesystem notifications.
  After editing an existing server/share/folder, run Full collection scan.
- Android's app-owned title bar shows the app name on the left and centered scan details/progress without a Stop button.
  It replaces the native action bar; idle shows only the app name, and the footer retains non-scan background task reporting without duplicating scans.
  Scan details show the counting phase and found-entry count, followed by processed/total entries and an approximate remaining time after sufficient scanning samples.
  Counting itself has no reliable ETA because the total is not yet known, and NAS metadata requests can make it slow.
  Stop scan is available under Tools > Collection, alongside the scan-start actions, rather than in the title bar to reduce accidental cancellation.
  It works during counting and metadata scanning; cancellation waits for the current operation and leaves already published new tracks intact.
  The stopping state is explicit, and the next manual scan is still allowed.
- NAS directory iterators reuse the file type, size and timestamps already returned by SMB listings, avoiding fresh authentication/stat requests for each listed entry.
  The snapshot lasts only for the active iterator on its thread, is invalidated by NAS location changes, and is not retained between scans.
  Counting also reuses Qt's iterator-provided file information.

**Local validation:**
- Native protocol tests cover authenticated listing/filtering, a complete 2 MiB read, seeking, read-only enforcement, missing files, TagLib metadata, GStreamer WAV discovery, actual collection scanning, wrong passwords, and interrupted/offline connections.
  Folder-model tests cover labelled NAS removal and unchanged local-folder paths.
  These suites and the existing QFile source tests passed three consecutive runs.
- Per-folder publication regressions verify that a folder's new track is in the backend while the scan task is still active and other folders remain.
  Existing-track updates and missing-track removal are deferred until the final commit, without publishing additions twice.
  Disconnect and cancellation cases keep completed-folder additions and leave existing songs, folder state and expiry unchanged.
  All nine NAS tests pass three consecutive runs, and the complete collection-watcher suite still passes.
- The full existing collection-watcher suite passes, including the new offline-NAS regression that retains existing songs without deleting, marking unavailable, or advancing expiry.
- The Android application and APK build successfully with the Java credential vault and static client.
  Emulator checks confirm the VPN information page, hierarchical navigation, masked account entry, explicit connection errors, a successful signed loopback connection, pending/Cancel semantics, and encrypted Apply persistence.
  The loopback WAV appears in the Android collection database; after restarting the app, the saved location authenticates again without re-entering credentials.
  Removing the test folder removes only its collection entries and leaves an encrypted empty location list.
  Hardware Back from the information-only page exposed a Qt scroll-area focus crash; moving focus before detaching its content fixes that return path.
  Repeated hardware Back checks also cover the NAS editor and location list.
  The final signed, non-debuggable release APK is installed on the emulator without clearing existing app data.
  The subsequent per-folder publication update builds and packages successfully but has deliberately not been installed while the user's real-NAS scan is running.
- Native scan-controls tests cover unknown/estimated/finishing states, idempotent and task-scoped cancellation, a 240-pixel-wide layout and a minimum 48-pixel stop button.
  Loopback scan tests also cover cancellation before counting from another thread, cancellation during counting and after a published folder, preservation of existing songs and a successful subsequent scan.
  All three scan-controls tests and eleven NAS tests pass three consecutive runs; the complete collection-watcher suite passes.
  The updated Android APK builds, packages and passes signature verification, without installation.
  The new controls are Android-only; runtime checks on the user's device remain pending until the current scan can be left undisturbed.
- Metadata-request regression: inspecting 128 files without a listing snapshot makes 128 connection negotiations and 128 QUERY_INFO requests; inspecting them through a directory iterator makes two of each (98.4% fewer).
  Tests also verify that a file-size change is seen after the iterator ends, an offline NAS reports a failure rather than cached success, changed location settings bypass old snapshots, and another thread performs its own fresh query.
  All thirteen NAS tests pass three consecutive runs.
  The full collection-watcher suite passes, and the optimized Android release APK builds, packages and passes signature verification without installation.
  This is a local protocol measurement, not a measured total-scan speedup on the user's NAS.
- The signed, non-debuggable release APK containing per-folder publication, cancellation/ETA and metadata reuse is now installed on the emulator, preserving app data.
  Scan status has moved to the app-owned title bar, replacing the native action bar and removing duplicate footer controls.
  Four native title-bar tests pass three consecutive runs, covering counting, percentages/ETA, finishing/stopping, multiple scans, idle/non-scan states, actual 240-pixel width, landscape layout and a 48-pixel minimum Stop touch height.
  The explicit width assertion caught a progress-bar minimum-width constraint; allowing it to shrink fixes the narrow layout.
  Emulator checks confirm title-bar scan/counting feedback in portrait and landscape, a working right-side Stop tap, and return to the idle app-name-only title bar without clearing the saved NAS location.
  A subsequent restart exposed that the window could retain the desktop layout's initial width (575 logical pixels on a 411-pixel screen), placing Stop outside the visible screen; the earlier checks did not establish its visibility.
  Android now resizes to the available screen after the initial show/layout event, when the desktop minimum-size constraints have been removed.
  On-emulator geometry confirms a 411-pixel-wide window with Stop fully inside it, OCR confirms the visible Stop label, and tapping it cancels counting and hides the scan controls.
  A reported shutdown while repeatedly tapping Foo Fighters / One By One / All My Life remains unresolved: the captured crash stack ends in emulator EGL cleanup during process exit, without establishing the original reason for exiting.
  Subsequent emulator attempts play that same NAS track, including repeated taps with and without a collection scan, without reproducing the shutdown; Discord by After Forever also reaches Android's playing state.
  These checks do not confirm audible output, seeking or a complete track transition.
- Android Collection artist, album and song labels now use a minimum 16-point font, retaining larger existing fonts and leaving desktop fonts unchanged.
  The signed release is deployed; emulator OCR measures representative label glyphs at 33 pixels high instead of 24, with rows growing to fit in portrait and landscape.
  A subsequent readability update raises the minimum to 20 points and the row height to 48 device-independent pixels.
  Emulator checks measure representative glyphs at 41 pixels high and approximately 128 physical pixels between artist rows; tapping the row text expands/collapses the artist without requiring the branch arrow.
  This update and the larger Context lyrics are installed on the FP5 with approval, preserving app data.
- Android letter dividers can hide/reveal their whole group while preserving artist/album expansion.
  Settings > General > Collection > Display options > Allow collapsing letter groups enables this by default and is available when Show dividers is on.
  Disabling the option reveals every group; collection resets and app restarts start with letter groups collapsed.
  Newly discovered letter groups also start collapsed; manually opened groups remain open while browsing and reapplying settings.
  Seven native folding regressions and five finger-scrolling tests pass three consecutive runs, with five focused real-model regressions also passing.
  The signed Android build is verified on the emulator for whole-row folding, Apply and Cancel, and installed on the FP5 with approval without clearing app data.
- Scan cancellation is now offered only through Tools > Collection > Stop scan on Android; the title bar is status-only.
  The Tools action uses task-scoped cancellation, retaining the stopping message and idempotent requests.
  The updated header tests pass, and the signed emulator release verifies stopping/restarting via Tools and that tapping the former title-bar Stop location no longer cancels counting.
  This update has not been installed on the FP5, leaving its active scan undisturbed.

**Separate remote-access considerations (outside this item's scope):**
- Use an external Android VPN client rather than building a VPN into Strawberry.
  Document that OpenVPN requires a reachable, configured VPN server on the NAS or router, a client profile, and routing/firewall access to the NAS.
  An alternative such as Tailscale requires a reachable NAS peer or subnet router.
  Verify VPN disconnect/reconnect behavior and explain that a VPN supplies connectivity, not the SMB collection support implemented by this item.
- Assess remote-access options separately from local SMB support.
  Synology QuickConnect is not a generic SMB/WebDAV tunnel: Synology lists third-party applications and direct SMB, NFS, FTP, and WebDAV file access as unsupported.
  Do not promise that entering a QuickConnect ID will work in Strawberry.
  Prefer a VPN for reaching the NAS's private address; do not recommend exposing SMB directly to the Internet.
  Any dedicated Synology API integration would require a separate supported-API and authentication feasibility assessment, not an assumed QuickConnect workaround.

**Reference:** [Synology: Which packages and services support QuickConnect?](https://kb.synology.com/en-global/DSM/tutorial/Which_services_support_QuickConnect)

## 26. Replace the Collection wrench menu with Android-friendly actions

**Status:** Done (emulator verified; streaming-view and physical-device checks remain)

**Problem:** Collection still has a wrench button that opens a desktop-style menu.
This interaction needs an Android touch-friendly alternative, separate from the playlist wrench removal in item 3.

**Goal:** Keep the Collection actions discoverable and usable on Android without a desktop-style popup.

**Approach:**
- Inventory the existing wrench-menu actions and preserve their behavior and availability.
- Replace the Android popup with a clearly labelled, touch-sized entry opening a full-page action list within the existing navigation hierarchy.
- Keep the current location clear, make Back return one level, and restore the Collection selection and scroll position when returning.
- Keep desktop controls unchanged.
- Test each action, Back navigation, narrow screens and portrait/landscape layouts before marking this item done.

**Inventory:** The menu holds Group by (predefined, saved and Advanced grouping choices), Save current grouping, Manage saved groupings, Filter by age, Filter by rating, the Collection's Show all songs/only duplicates/only untagged choices, and Configure collection.
The streaming views share the filter widget and add their own Configure action.

**Implemented (2026-11-15):**
- On Android the wrench button is labelled Options and opens `MenuPage` (`src/widgets/menupage_android.cpp`), which shows the existing menu as a page in the sidebar tab with a `Collection > Display options` breadcrumb.
  Group by, Filter by age, Filter by rating and Show are titled value buttons with the current choice; they open full-page choice rows, and choosing returns to the parent with the new value.
  Save current grouping, Manage saved groupings and Configure collection are navigation buttons; they close the page before triggering the unchanged action.
- Back returns one level and closes the page from its root, without choosing; leaving or tapping the Collection tab closes it.
  The Collection list is hidden, not recreated, so its selection and scroll position are kept; the options page restores its own scroll position on return.
  Disabled menus, such as grouping while showing duplicates, are shown disabled.
- Native `menupage_test` covers values, choosing, Back key/Escape, closing before actions, disabled menus, tab changes and scroll restoration.
- On the emulator, Options opened the page; choosing a grouping returned with the new value, Back from a choice page kept the value, Back from the root and tapping the tab returned to the list, Configure collection opened Settings > General > Collection, and the page fit and scrolled in landscape.
  The original grouping and rotation settings were restored afterwards.

- The options and choice pages scroll by dragging their contents or buttons; a drag does not activate a button.
  The options page refreshes its values when shown again after a page opened from it.
- Save current grouping, Manage saved groupings and Advanced grouping open as pages in the Collection tab (`src/collection/collectiondialogpages_android.cpp`) instead of desktop dialogs, with a breadcrumb and Back.
  The name prompt keeps its OK button above the on-screen keyboard.
  Advanced grouping shows its three levels as labelled value buttons whose choices open as a page; Back there keeps the level unchanged.
  Cancelling Advanced grouping shows the unchanged grouping again instead of leaving Advanced grouping as the value.
- Native `collectiondialogpages_test` covers the grouping levels, choosing and Back on choice pages, reopening, and the name prompt's OK/Back.
- On the emulator, a grouping was saved through the prompt, appeared in the saved grouping manager page and was removed again; the Group by choices scrolled by finger to Advanced grouping, whose third level was changed through its choice page and then cancelled, leaving the original grouping.

**Remaining checks:**
- Check the streaming views' options page once a streaming service is configured.
- Verify finger scrolling and the pages on the FP5 (item 9).

## 27. Make Android screens scroll naturally with a finger

**Status:** Done (Android scroll areas and item views use touch scrolling; native regressions pass; the user confirmed the remaining FP5 finger checks)

**Problem:** On the FP5, screens show scrollbars but cannot consistently be scrolled by dragging with a finger.
Requiring users to drag a narrow desktop-style scrollbar is confusing on a phone.

**Goal:** Make overflowing Android pages and lists scroll directly with touch, without requiring scrollbar manipulation.

**Approach:**
- Audit scrollable pages, settings, dialogs, album/song lists and nested scroll areas; identify surfaces missing touch scrolling and reuse existing touch-scrolling helpers where appropriate.
- Support natural finger dragging and kinetic scrolling; retain a scroll-position indicator where useful rather than treating scrollbar removal as the fix.
- Distinguish scrolling from taps, long presses, selection, reordering and slider gestures so a drag cannot accidentally activate an action.
- Preserve navigation context and scroll positions, and avoid competing gestures in nested scroll areas.
- Keep desktop mouse, wheel, keyboard and scrollbar behavior unchanged.
- Verify on the FP5 and emulator in portrait and landscape, including long lists, nested pages, gesture cancellation and controls embedded in scrollable content.

**Implemented for lists:**
- An Android-only application adapter enables Qt kinetic scrolling when item views are shown, including Collection, playlist/song lists and tables created later.
  Lists scroll per pixel in both directions; scrollbars remain available as position indicators.
  Desktop drag-and-drop/reordering gestures are disabled in these Android lists so dragging scrolls instead.
- Headers and combo-box popups are excluded; desktop input behavior is unchanged.
  The existing equalizer page scrolling remains unchanged.
- Five native regression tests cover automatic setup/exclusions, swipes without clicks, tapping to stop momentum, subsequent normal taps, album long presses, auto-expanding tree rows and horizontal table scrolling.
  The existing long-press and playlist-action suites also pass.
- The signed release is installed on the emulator; swiping inside the Collection changes the visible artist rows without starting playback.
  Saved-playlist and landscape list gestures were also exercised without a crash.

**Tools, Settings and Context pages (FP5, Android 15, 2026-11-15):**
- Landscape clipping: the sidebar tab stack required the minimum height of its tallest page (the streaming favorites, 321 dp).
  With the header and player controls the window needed 489 dp, while the landscape FP5 offers 380 dp, so the window stayed taller than the screen.
  Its bottom, including the player controls, was clipped, and the Tools and Settings pages had no scroll range.
  `MainWindow` now ignores that vertical minimum on Android; the window fits the screen in both orientations, also when rotated while running, and the player controls stay visible.
- Half-speed scrolling: `AndroidScrollArea` grabbed the gesture on the scrolled contents and their buttons as well as on the viewport.
  Qt maps the finger to the target's coordinates, and those targets move while scrolling, so a 167 dp swipe scrolled about 80 dp and jittered.
  The gesture is now grabbed on the viewport only; drags from contents, buttons and text views still reach it, a drag does not click a button, and Qt does not start scrolling on a slider.
  A native test with fixed screen positions reproduced the problem (83 of 200 px) and now passes.
- The Settings overview was a plain page; it is now a scroll page, and every Settings page and subpage scrolls by finger.
- Verified on the FP5 in landscape with the final build: Tools and General > Behavior followed a slow 300 px drag almost exactly (295 to 300 px), also when it started on the Equalizer tool or on value buttons, which did not open.
  A tap still opened the value's editor, and Back returned one level with the page's scroll position.
  The Context page scrolled 1:1 when dragged from the cover with no song playing.
- Checked with an intermediate build, which already scrolled by finger at reduced speed: the Settings overview, the Streaming category, Help and the On startup choice subpage.
  Drags starting on category and choice buttons did not open or select them, taps opened them, and Back kept the overview's scroll position.
- Final-build follow-up on the FP5: simulated portrait swipes scrolled actual lyrics while a song was playing, and a simulated cover long press opened the Album cover page.
  The portrait Streaming category and Behavior page fit on screen, so those swipes did not establish scrolling on them.
  In landscape, the Settings overview and Streaming category scrolled, Help opened, and Back returned to the overview with its position preserved.
- ADB-injected landscape swipes on the FP5 (2026-11-27) confirmed that the Tools menu and Collection > Display options page scroll, including a drag across the options controls without activating one. The user then confirmed that both pages scroll with a finger on the FP5.
- The user confirmed that short and cancelled Collection drags in portrait and landscape, and scrolling a message/dialog page, all work as expected without unintended activation (2026-11-27).
- Source audit (2026-11-27): Android-created scroll areas use `AndroidScrollArea` or `QScroller`, and item views use the shared Android list-scrolling adapter. No missing touch-scrolling setup was found.
- Observed once: after scrolling the sidebar to its end, a tap on Tools selected Queue and scrolled the sidebar back.
  On the final-build follow-up, alternating taps between Tools and Settings selected the intended page five times, but did not reproduce the original exact gesture sequence.
  The cause of the earlier observation remains unknown.

**Explicit Collection selection mode (2026-11-15):**
- Android Collection no longer delivers speculative mouse presses to the tree view, so a press cannot select a row before Qt resolves a scrolling gesture.
  Ordinary taps still expand artists, albums and letter groups; double taps do not invoke desktop playback actions.
- Long press on an artist, album or song enters selection mode and selects that item.
  Checkboxes appear only in this mode, alongside a selected-item count, Actions and Done.
  Tap a checkbox to toggle an item; tap an artist/album name to expand it, or a song row to toggle it.
  Dragging and momentum-stop taps do not change the selection.
  Back or Done clears the selection and exits the mode; Back from the action page returns to the selection.
- Actions retain add-to-playlist, queue, queue-next, create-saved-playlist and create-and-play, and offer rescan when every selected item is editable.
  Selected artists/albums include their filtered descendant songs; checkmarks indicate explicitly selected items, not inherited selections.
  Redundant selected descendants are removed before requesting songs, and the existing collection MIME-data path deduplicates song IDs.
  Model resets exit selection mode, removed rows close an open action page, and hiding/backgrounding cancels a pending long press.
  Desktop selection and the other lists' long-press actions are unchanged.
- Eleven native selection regressions pass, covering presses/taps, slow/short/diagonal drags, momentum stopping, cancellation, Back/Done/reset, letter groups, every playlist-action flag, invalid MIME data, and rescan availability.
  A real Collection model regression verifies descendant expansion, deduplication and filtering.
  Related list-scrolling, letter-group, long-press and playlist-action suites pass.
  The Android APK builds, packages and is installed on the emulator, preserving its data.
- Emulator checks with adb-injected gestures exercised long-press entry, a second checked row, scrolling while retaining the selected-item count, the batch-action page and rotation.
  Verification found that returning from Actions or leaving selection could restore focus to the search box and open the keyboard.
  Focus now returns explicitly to the tree.
  On the final APK, Back from Actions retained the selection in portrait; after rotation, Back exited selection in landscape and left the player controls visible.
  Android reported the keyboard hidden after both Back steps, and no app crash was recorded.
- FP5 physical-finger check (2026-11-25): the user confirmed Collection scrolling, including slow and diagonal drags and momentum-stop taps, and long-press selection with Back or Done work.

**Cover editor and physical-finger follow-up (2026-11-25):**
- The Android cover editor's scroll area now uses `AndroidScrollArea::EnableForContents()`.
  A native regression verifies dragging scrolls its contents without activating a button; the cover dialog test suite and Android build pass.
- The user confirmed that Context lyrics scrolling, cover long press and the Context cover editor work with a finger on the FP5.
- The user also reported Tools > Cover Manager is unusable on Android; that separate layout and interaction issue remains item 33.
- The Android Smart Playlist wizard's pages and choice lists now use the shared touch-scrolling helper.
  The Android build passed and the user confirmed wizard scrolling on the FP5.
- Audit follow-up: Android `MessageDialog` now enables the shared touch-scrolling helper for its message text.
  A native regression verifies that selectable linked text scrolls on drag and links remain clickable; the Android build passes.
  The user's physical-finger confirmation for message/dialog scrolling is recorded under item 27 below.

**Earlier feedback and residual observation:**
- FP5 feedback (2026-11-12) reported that dragging in Collection selected rows instead of scrolling; subsequent physical-finger checks on 2026-11-25 and 2026-11-27 confirmed scrolling and selection work.
  A native probe confirmed the previous zero-delay list gesture sent a press to the view before the gesture was resolved, which could select a row immediately.
  A trial 150 ms press delay prevented that early selection but delayed the existing album long-press action beyond its tested timing, so it was not adopted as a standalone fix.
- One tap on Tools after scrolling the sidebar selected Queue and reset the sidebar; repeated alternating taps on Tools and Settings did not reproduce it. The cause remains unknown, but there is no repeatable failure.
- `AndroidScrollArea::EnableForContents()` makes a scroll area scroll when its contents or buttons are dragged, without activating a button; it is used by Tools, Settings, Context, the menu pages and the Collection options pages.

## 28. Design and add an alarm clock under Tools

**Status:** In progress (implemented and verified on the emulator; physical FP5 check outstanding)

**Goal:** Let users create alarms from Tools on Android and show a large clock.
The scope was agreed in a design interview with the user before implementation.

**Implemented scope (2026-11-22):**
- Tools > Alarm clock lists the alarms with Edit and Delete buttons and an active checkbox, plus an Add alarm button with a green plus, the next alarm and an Alarm settings button with an alarm clock and gear icon.
  Edit uses a pencil icon.
  Alarm settings (Tools > Alarm clock > Alarm settings) holds the settings for all alarms: Stop automatically after (off, 10, 30 or 60 minutes; default 30), Copy tracks for offline alarms, Tracks per alarm, Maximum total size and Delete copied tracks now; its choice pages are one level deeper, and Back returns one level.
  Each alarm row shows the time in bold and how often it goes off ("7:00 AM | Daily"; Once, Daily, Weekdays, Weekends, "Weekly (Wed)" or the day names), then the music ("Random song", "Last played", "Default sound", "Playlist: ...", "Song: ...", "Radio: ..."), then the alarm's name on its own line if it has one; switched-off alarms are dimmed.
  A snoozed alarm counts as the next alarm when it goes off first: its row, the overview's next alarm and Tools > Clock show "Snoozed until 10:52 PM, goes off in 7 min", updated at each minute while visible (`alarmtext_test`, `alarmcountdown_java_test`).
  `AlarmText` builds these texts and `alarmtext_test` tests them.
- Edit opens Tools > Alarm clock > Edit alarm with the time, name, repeat days (once or selected weekdays), music, volume, fade-in, snooze duration and Delete alarm with confirmation.
  Delete on the list also opens a confirmation page, with Back returning to the list.
  The time, days, music source and delete confirmation open as full-page subscreens; Back returns one level.
- The time page is a round dial like Android's time picker (`TimePicker` and `TimeDial` in `src/widgets/timedial_android.cpp`): tap or drag the hour, then the page switches to the minutes (5-minute labels, any minute by dragging); the hour and minute of the large digital time switch back.
  It follows the device's 24-hour setting, with an inner ring for 00 and 13 to 23, or shows AM and PM buttons; landscape places the dial to the right.
- Music sources: a playlist, recently played songs, random songs from the collection, a fixed song, a radio station or stream URL, or the default alarm sound.
- Every change is saved immediately; there are no Apply, OK or Cancel buttons.
- When an alarm goes off, it opens a full-screen activity, also over the lock screen, with a big clock, the alarm name and big Snooze and Stop buttons.
- Tools > Clock is a menu with Show clock and Clock settings (Tools > Clock > Clock settings, gear icon): Clock type Digital (default, follows the 12/24 hour setting) or Analog (a painted face with tick marks, hour, minute and thin second hands), which also applies to the alarm screen, and Screen brightness while the clock is shown (System brightness by default, or 5, 10, 25, 50 or 100%), saved immediately (`clockface_java_test`).
- Show clock shows the chosen clock fullscreen with the next alarm and keeps the screen on while open; the brightness applies only then, and `dumpsys power` showed it reset after Back, the X and going to the home screen.
  It hides the status and navigation bars (a swipe shows them briefly, then they hide again, also after rotation) and has no breadcrumb; a red X ("Close clock") at the top right and Back both return to Tools > Clock with the bars restored, which `dumpsys window` confirmed on the emulator.
  A light bulb beside the X opens a full-width brightness slider; changes are saved as the clock brightness, and Back hides the slider first.
  Clock settings still offers System brightness and shows the slider's saved percentage alongside the preset values.
  A red alarm bell opens the alarm list; Back from that list returns to the fullscreen clock.
- The C++ side stores alarms through `AlarmBridge` in the Java `AlarmStore` (SharedPreferences JSON), so the receivers can read the schedule while the app process is dead.
  `AlarmSchedule.java` is the only next trigger calculation; the C++ `AlarmSchedule` only converts alarms to and from the shared JSON.
- `AlarmReceiver` starts the foreground `AlarmService`, which plays with alarm audio attributes on the alarm stream, fades in, snoozes, stops automatically and posts a full-screen-intent notification.
  `AlarmReceiver` holds a short wake lock until the service takes over.
  `AlarmBootReceiver` reschedules after a reboot, an app update and time or time zone changes.
- Collection, playlist, recently played and song sources play from local copies in the app data directory, refreshed when the source changes and when older than twelve hours.
  The overview's Copy tracks for offline alarms switch (default on), Tracks per alarm (1, 3, 5 or 10; default 5) and Maximum total size (50, 100, 200 or 500 MB or 1 GB; default 200 MB) control them and save immediately; changed limits apply to the next copy job.
  Delete copied tracks now asks for confirmation, stating the space to be freed.
  Switching copying off deletes the copies and lets the alarms play the original songs: local files and http(s) URLs.
  When the source cannot be played, for example a radio station without network or a missing song, the default alarm sound plays, falling back to a beep.
  The alarm screen and the notification then say why, for example "Playing the default sound: no song available" or "Playing the default sound: the music could not be played".
- Copying can take minutes, for example from the NAS, so an alarm that goes off soon after it is created or its source changed does not wait for it.
  The copy job first stores the playable local originals (not NAS songs, not online songs) as interim tracks; without those, it stores each copy as soon as it is made.
  The final copies replace the interim tracks, and an interim result never overwrites tracks the user or an earlier job set.
  A random alarm that still has no playable song when it goes off plays a copy of another alarm's songs before falling back to the default sound.
- The alarm screen keeps Snooze and Stop as a large, high-contrast row at the bottom, measured before the clock so they stay visible in landscape and at large font sizes; the clock shrinks instead.
  `AlarmService` also opens the alarm screen directly when the alarm starts sounding, which Android allows while the app is visible, so the buttons appear even if the notification is blocked.
- The notification keeps its Snooze and Stop actions.
- Playback chain (2026-11-23): the alarm's music preferably plays through the Qt app's player, so NAS songs, streams and live playlist, last played and random sources work without copies.
  `AlarmReceiver` and `AlarmService` stay the entry point, keep the alarm screen and own snooze, stop and the automatic stop, so the user is always woken.
  1. App running: `AlarmService` asks the app's player through JNI (`AlarmBridge`); the app checks that the source can be reached (the first 3 songs, or the stream URL) and plays on the alarm stream (`USAGE_ALARM`). If it has not answered within 3 seconds, Java plays meanwhile.
  2. App not running: the alarm screen starts the app, which stays in front until its player is ready; then the alarm screen returns and the app takes over. Java plays meanwhile. Behind a PIN, pattern or password the app is not started.
  3. If the app does not take over within 20 seconds (restarted once its player is ready) or reports a failure, Java keeps playing the local copy or the default sound.
  The protocol uses a token per attempt: the app answers with a claim or a failure, Java stops its own sound only after the claim and starts it again after a later failure, and snooze, stop and the automatic stop stop the app's player.
  `AlarmHandover.java` is the state machine with one owner of the sound at a time (`alarmhandover_java_test`); `AlarmPlaybackSession` and the reachability checks are tested by `alarmplayback_test`.
  Default sound alarms stay with Java.
  The app, the alarm screen and `AlarmService` share one process: Back at the app's root while an alarm sounds shows the alarm screen instead of closing the app, and if the process ends anyway (a crash, or the app swiped away in recents), `START_REDELIVER_INTENT` makes Android start `AlarmService` again, which sounds the alarm through Java without the app; the alarm volume from before the alarm is stored, so Stop restores it after the restart too.

**Android limitations:**
- Alarms use `AlarmManager.setAlarmClock()`, which is exempt from Doze and battery saver and shows the alarm icon in the status bar.
  `USE_EXACT_ALARM` covers Android 13 and later; on Android 12 and 12L, `SCHEDULE_EXACT_ALARM` must be allowed in the system settings, which the overview's Allow button opens.
  Without it the alarm is inexact and may go off late, and Android does not allow starting the alarm service from it.
  `AlarmReceiver` then sounds the alarm through an insistent full-screen notification with the default alarm sound and Snooze and Stop actions; opening it shows the alarm screen, which starts the alarm's music.
- Android 13 and later need the notification permission, and Android 14 and later the full-screen-intent permission, to show the alarm screen.
  Opening the overview, adding an alarm and switching one on show Android's notification permission dialog while Android still allows it (at most twice, once per session).
  The overview shows a framed warning with a button for each missing permission or setting: notifications off for the app, the Alarm clock notification category switched off, exact alarms and full-screen alarms.
  The notification warnings say that an alarm may then go off without any way to stop it; their buttons open the permission dialog, the app's notification settings or the category's settings.
- Without notifications, Android blocks the alarm screen from the background.
  The overview then also offers "Display over other apps" (`SYSTEM_ALERT_WINDOW`), which Android accepts as a reason to open it anyway, and opening Strawberry while an alarm sounds shows the alarm screen.
  Otherwise only Stop automatically after ends the alarm, unless it is off; the volume and power keys do not stop it.
- The volume keys are intended to change the alarm volume while the alarm screen is in front (`setVolumeControlStream(STREAM_ALARM)`); this worked on the emulator, but an FP5 report says they changed the normal volume instead.
  With a heads-up notification instead, they change the media volume.
  They never snooze or stop the alarm.
- While the phone is unlocked and in use, Android shows a heads-up notification instead of the full-screen activity.
  The app is then started only if the user opens the alarm screen; otherwise Java plays.
- Android blocks `AlarmService` from starting the app in the background, and Qt finishes starting only while the app is in front, so the app comes to the front for a moment while it starts.
  `QtActivity` needs `android.app.background_running` so Qt keeps answering while the alarm screen covers it or the screen is off.
- On a phone locked with a PIN, pattern or password, the app cannot show over the lock screen, so it would cover the alarm screen without finishing its startup, and the 20-second time-out cannot bring the alarm screen back from the background.
  The alarm screen therefore does not start the app while `KeyguardManager.isDeviceLocked()` is true; it stays visible and Java plays the local copy or the default sound.
- An alarm played by the app replaces the Now playing playlist; volume and mute are restored afterwards.
- When the process ends while an alarm sounds, the alarm is silent until Android restarts `AlarmService`, and Android removes its notification meanwhile.
  Unless something else, such as the visible alarm screen, brings the process back first, Android delays the restart by at least twice the time the alarm had already sounded, on the uptime clock, which stops while the phone sleeps, so it can come many minutes later.
  The time the alarm went off is stored, so a restart sounds only for the rest of the automatic stop (or within 2 hours with it off) and never after Stop or Snooze (`AlarmRestart.java`, `alarmrestart_java_test`); with the phone in use Android shows the heads-up notification instead of the alarm screen.
- Force stopping the app cancels its alarms until the app is opened again.
- After a reboot, alarms are rescheduled once the user has unlocked the phone for the first time.
- Radio stations need network access; Qobuz, Tidal and Spotify are not offered as alarm sources.
- Without copies, NAS songs play only when the app takes over: they are read through the in-process libsmb2 file engine of the Qt app, and the Java side has no SMB client.
  The Java side leaves them out of the alarm's tracks, and plays the default alarm sound if no other song remains.
  When an online original fails, the remaining online originals are skipped, so a local song or the default sound plays without waiting for each network timeout.
- `AlarmService` plays radio with the Java `MediaPlayer`, which follows Android's network security policy, so `network_security_config.xml` permits plain http in the base config for user-entered stream URLs, trusting only the system certificate authorities.

**Verification (2026-11-22):**
- FP5 (2026-11-24): an alarm went off with the app open, and the clock showed the snoozed alarm.
  On the alarm screen, the hardware volume buttons adjusted the normal volume rather than the alarm volume; this remains to be investigated.
  Further clock and physical-device verification remains open.
- Emulator (2026-11-24): the clock brightness slider reached 39%, applied `sbrt=0.39` to the clock window without changing the system brightness, and retained 39% after closing and reopening the clock.
  Back hid the slider first; the controls and slider fit in portrait and landscape, and Clock settings displayed 39%.
  The alarm bell opened the alarm list with the clock breadcrumb; Back from alarm settings returned to the list, and Back from the list returned to the fullscreen clock.
- `alarmschedule_java_test` runs `AlarmSchedule.java` on a desktop JVM through ctest when a JDK is found and covers repeating days, one-off alarms in the past, disabled alarms, clamping and daylight saving time gaps and overlaps, including the America/Santiago midnight gap.
  The native `alarmschedule_test` covers the JSON format.
- On the API 34 emulator, `dumpsys alarm` showed the alarms as alarm clocks.
  A default-sound alarm went off with the screen off, turned the screen on, played with `USAGE_ALARM`, snoozed for one minute, went off again and stopped.
  A daily random-collection alarm went off over the keyguard with the app process killed, playing one of its five local copies, and was rescheduled for the next day.
- An alarm created in the Qt UI was scheduled and went off; Tools > Clock kept the screen on and showed the next alarm.
- After a reboot, `AlarmBootReceiver` rescheduled the daily alarm without opening the app.
- `timedialmath_test` covers the dial's angle to hour and minute conversion, snapping, the 24-hour rings and the 12-hour conversion.
  On the emulator, the 12-hour dial (9 PM, minute 37 by dragging) and the 24-hour dial (18:15, and 21:45 in landscape) were set by tapping and saved; `dumpsys alarm` showed the chosen times.
- Verification found that Back after Done on the time page quit the app; focus now stays in the page and `MainWindow::AndroidBack()` forwards Back to an open tool.
- After the review fixes, a one-off alarm again went off with the screen off and the process killed, snoozed from the alarm screen, went off again and stopped from the notification.
- `alarmtracks_test` covers the copy limits and which sources can be copied or played as originals.
  On the emulator, a song alarm was copied to `files/alarms/<id>/`; switching copying off deleted the copy and stored the original path, and the alarm played the original file.
  Switching copying on copied the song again, and Delete copied tracks now showed the size to be freed, deleted the copies and emptied the alarm's tracks.

- FP5 report (2026-11-22, alarm at 21:00): a random-collection alarm created about 90 seconds earlier went off with the default sound, and there was no way to stop it.
  Its log showed "Ringing alarm with source random and 0 playable item(s)": the copy job had not stored any tracks yet.
  The notification permission was denied (`dumpsys notification` showed importance NONE and no posted notifications), so neither the notification with Snooze and Stop nor its full-screen intent appeared, and the alarm screen never opened; the overview shows the Allow warning for it.
- After the fixes, on the API 34 emulator, a random alarm stored one interim song six seconds after Add alarm and all five copies within 20 seconds; set to go off a minute later with the app open, it played five songs and the alarm screen opened directly.
  `uiautomator` showed Snooze and Stop at the bottom within the screen in portrait and landscape, also at font scale 2.0; Stop stopped the music (no started player in `dumpsys audio`) and closed the screen.
  A radio alarm with an unreachable URL, going off while the app was in the background, showed "Playing the default sound: the music could not be played" in the notification, with Snooze and Stop actions, and on the alarm screen opened from it.
  In the background, Android blocked the direct start, as expected, and showed the heads-up notification.
- `alarmtracks_test` covers which originals can serve as interim tracks; `alarmfallback_java_test` covers the default sound reason and choosing other alarms' copies.

- Permission round (2026-11-22, emulator): after `pm revoke` of `POST_NOTIFICATIONS`, opening the overview showed Android's permission dialog; after Don't allow, the overview showed the notification and display-over-other-apps warnings, and their buttons opened the dialog again and the overlay settings.
  With notifications off and display over other apps allowed (`appops set SYSTEM_ALERT_WINDOW allow`), an alarm going off with Strawberry in the background opened the alarm screen (`BAL_ALLOW_SAW_PERMISSION`), and Stop stopped it.
  Without that permission the start was blocked (`BAL_BLOCK`), and opening Strawberry showed the alarm screen.
  Switching off the Alarm clock category showed its warning, whose button opened the category's settings; switching it on again removed all warnings.
  `alarmpermissions_java_test` covers which warnings appear and when the dialog is shown.

- Playback chain (2026-11-23, API 34 emulator, random alarm with NAS songs):
  (a) App running, screen off: the app claimed the alarm about 6 to 8 seconds after it went off (the NAS checks take about 0.7 seconds per file there), Java played from second 3 until the claim, and `dumpsys audio` showed only the app's OpenSL ES player with `USAGE_ALARM`; snooze from the notification and Stop on the alarm screen silenced it.
  (b) Process killed, screen off: the alarm screen started the app, whose player was ready after about 20 seconds (the arm64 app runs under translation), then the app played the alarm with the alarm screen back on top; Stop silenced everything.
  Pausing the app's player while it played the alarm made Java take over; snooze from the alarm screen then silenced all sound.
  With the time-out reached, and with the phone unlocked and the app not running (start blocked, heads-up notification), Java kept playing.
  Not verified: the FP5, NAS songs on a real device, a secure lock screen, startup times on real hardware, and the playlist, last played, song and radio sources through the app.

- Volume keys (2026-11-23, FP5 report: no effect on the loudness while an alarm went off): the alarm screen did not set a volume control stream, so the keys changed the media volume.
  On the emulator, with the app playing the alarm and the alarm screen in front, `input keyevent KEYCODE_VOLUME_DOWN` and `KEYCODE_VOLUME_UP` changed the `STREAM_ALARM` index in `dumpsys audio` from 4 to 3 and 5 while the media volume stayed the same, the alarm kept sounding, and Stop restored the alarm volume.

- Review fixes (2026-11-23, API 34 emulator):
  Stop from the notification during the app start (process killed, screen off) no longer reopens the alarm screen: the app became ready about 12 seconds later, `AlarmActivity` was not started again, and nothing played; `alarmhandover_java_test` covers it.
  With a PIN set, the screen off and the process killed, the alarm screen stayed in front over the keyguard, the app was not started, and Java played with `USAGE_ALARM` until Stop.
  Back at the app's root while the alarm sounded brought the alarm screen forward and the process kept running.
  With the app playing the alarm, `kill -9` brought it back within a second (the visible alarm screen restarted the process), and removing the app's task (`am stack remove`, like a swipe in recents) ended the process, which Android restarted after about 5 seconds; both times Java sounded the alarm again ("Sounding the alarm again after the process ended"), Stop from the alarm screen or the notification silenced it, and the alarm volume went back to its previous value.
  Not verified: these cases on the FP5, a recents swipe by hand, and the longer restart delay when nothing brings the process back.
- Restart limits (2026-11-23, API 34 emulator, automatic stop set to 1 minute in the preferences): killed 20 seconds after it went off, the alarm sounded again "for at most 35 more second(s)" and stopped automatically 60 seconds after it went off.
  With the process paused (`kill -19`) past the automatic stop and then killed, the restarted service logged "Not sounding the alarm again: it was stopped, snoozed or is over", nothing played, no alarm screen or notification remained and the alarm volume was restored.
  After Snooze and `kill -9`, Android scheduled no restart of `AlarmService`; the snoozed alarm went off again a minute later and stopped from the notification.

**Still open:**
- Check the playback chain on the FP5: the app running as a night clock, the app closed, a secure lock screen and NAS songs; also that the volume keys change the alarm volume, and that the alarm keeps sounding after swiping the app away in recents.
- Check on the FP5 with a physical finger, after allowing notifications: the alarm screen over a secure lock screen, the permission prompts, audio volume and fade-in, auto stop, NAS songs and radio without network, and overnight reliability.
- Automatic stopping, the playlist, recently played, song and radio sources were not exercised on the emulator.
- The notification fallback without exact alarms (Android 12 and 12L only), http radio streams and http originals without copies were not tested.

## 29. Investigate network playback to Marantz amplifiers and casting devices

**Status:** In progress (NR1504 computer-hosted UPnP test tone heard; Strawberry playback not yet verified)

**Problem:** The app has no built-in network-output device picker or casting integration.
The user can connect Spotify to their Marantz amplifier and wants a comparable way to select an amplifier from Strawberry.

**Goal:** Explore playing Strawberry's local/NAS music through a network amplifier or casting receiver, with clear device selection and playback controls.
The requested long-term scope includes all discussed output options: Bluetooth, DLNA/UPnP, HEOS, Chromecast, AirPlay and investigation of Spotify Connect.
Do not silently reduce the roadmap to the user's Marantz or one protocol; assess each option separately and deliver feasible integrations in stages.
Requested coverage is not a claim that every protocol can legally or technically carry arbitrary local/NAS music.

**Initial target: Marantz NR1504**
- The [official specification sheet](https://www.marantz.com/on/demandware.static/-/Library-Sites-marantz_europe_shared/default/dwc36a586d/archive-downloads/nr1504_en04.pdf) lists DLNA 1.5, Windows PlayTo and AirPlay.
- Bluetooth requires the optional RX101 adapter; it is not built in.
- Investigate DLNA/UPnP renderer control first for this model, with AirPlay as another candidate; the receiver advertises UPnP renderer services, but actual Strawberry interoperability is not yet tested.
- The specification's Spotify entry does not establish Spotify Connect support; the connection method observed by the user remains unverified.

**Research (2026-11-29):**
- The [NR1504 product page](https://www.marantz.com/en/product/archive-av-receivers/nr1504/NR1504.html) lists DLNA 1.5, Windows PlayTo and AirPlay, and MP3, WMA, AAC, FLAC, ALAC and WAV network playback. Its [owner's manual](https://www.marantz.com/on/demandware.static/-/Library-Sites-marantz_europe_shared/default/dweefe4270/archive-downloads/nr1504ownersmanualinenglish.pdf) describes browsing a DLNA media server and shows how to display the installed firmware version and check for updates. The original manual describes a built-in Spotify login, not Spotify Connect; neither the installed firmware nor the method used on this receiver has been verified. Do not update the receiver as part of discovery.
- **DLNA/UPnP:** The best first candidate for this receiver. A control point discovers a renderer and asks it to fetch and play a media URL; PlayTo in the specification is encouraging but does not prove that this particular unit exposes the required services or supports every control. Query its advertised capabilities and test play, pause, seek, volume and track transitions on the actual device. [GUPnP](https://github.com/GNOME/gupnp) and [jUPnP](https://www.jupnp.org/docs/android/) are possible control-point libraries, not selected dependencies; assess Android integration, maintenance, transitive licences and F-Droid buildability before choosing one.
- **Bluetooth:** Android's existing system audio routing is a separate, immediate option for a paired audio receiver, not a network-casting implementation. The NR1504 specification lists an M-XPort for the optional RX101 adapter; do not assume the user's unit has it or that another adapter is available. Verify pairing and actual playback if suitable hardware exists.
- **HEOS:** The NR1504 product page does not list HEOS, so support on this receiver is unconfirmed. For other HEOS devices, Denon's [HEOS CLI specification](https://assets.denon.com/documentmaster/us/heos_cli_protocolspecification-version.pdf) documents discovery, playback control and a play-URL command. This is a separate candidate requiring device and licensing checks, not a replacement for UPnP on the NR1504.
- **Chromecast:** Google's [Cast SDK](https://developers.google.com/cast/docs/overview) uses a sender to control playback on a Cast receiver; the [Android sender](https://developers.google.com/cast/docs/android_sender) depends on Google Play services. Test a compatible Cast device and accessible media URLs, and assess an optional build and F-Droid implications before choosing it. The NR1504 specifications do not advertise built-in Cast.
- **AirPlay:** The NR1504 advertises AirPlay, but Apple's [app documentation](https://developer.apple.com/documentation/avfoundation/supporting-airplay-in-your-app) describes sending from Apple devices, not an Android sender SDK. Android sender implementations, protocol compatibility and licensing remain to be evaluated; do not promise support based on the receiver specification alone.
- **Spotify Connect:** Spotify remains excluded from Android (item 22). Spotify's [Android SDK](https://developer.spotify.com/documentation/android) controls the Spotify app; it does not establish a way for Strawberry to send arbitrary local or NAS music to a Connect device. Do not reintroduce Spotify integration as an output solution.

**Receiver discovery (2026-11-29):** With the user confirming the NR1504 was powered on and on the same network, the computer observed its AirTunes/AirPlay and web-service advertisements; its web root responded. A bounded SSDP MediaRenderer search, followed by multicast and direct searches for all services and MediaRenderer, received no response from the receiver. However, the receiver's UPnP description at port 8080 identified it as a MediaRenderer and advertised AVTransport, RenderingControl and ConnectionManager. The service descriptions list play, pause, seek, next-track, mute and volume actions; read-only queries returned `STOPPED`, `OK` and supported MIME types including FLAC, MP3 and WAV. These advertisements do not prove playback, seeking or transitions work. SSDP discovery still needs investigation; the firmware version remains unverified. No receiver settings or playback were changed.

**Playback probe (2026-11-29):** With the user's permission, a five-second, low-level generated WAV was offered from a temporary HTTP server on the computer. The receiver was initially stopped, unmuted and at volume 7; its volume was not changed. It accepted `SetAVTransportURI` and `Play`, but remained `TRANSITIONING` at zero before its UPnP connection reset and was briefly refused. It subsequently responded again with `NO_MEDIA_PRESENT` and `OK`. The probe exited before recording whether the receiver fetched the audio, so neither audible playback nor its failure cause is established; do not repeat it blindly. The computer's UFW firewall is active and its log shows a blocked SSDP response from another LAN device, but no matching receiver packet was found. Check the firewall and receiver behavior before retrying; no firewall settings were changed.

**Playback retries (2026-11-29):** A second short, quiet WAV probe was accepted, but stayed `TRANSITIONING`; the server received no HTTP request. The UFW log shows that it blocked the receiver's TCP connection to the test port. The probe stopped playback and closed the temporary server; receiver volume was not changed. The first attempt to authorize a receiver-only firewall exception did not complete. On subsequent attempts the user authorized it: the receiver fetched a generated five-second WAV from the computer, reported `PLAYING` with an advancing position, then `STOPPED`. The user confirmed hearing the tone on the repeated test. Each temporary firewall rule was removed and the remaining rules verified. Phone-hosted streaming and Strawberry integration remain unverified; this was a computer-hosted protocol probe.

**Media and lifecycle implications:** The existing Android player uses a local GStreamer audio sink, while NAS files are accessed through Strawberry's authenticated SMB file engine. A remote renderer cannot automatically read those private file handles or the phone's content URIs. A possible first implementation is a temporary, narrowly scoped phone-hosted HTTP endpoint that serves only explicitly selected tracks, with unguessable short-lived URLs, no NAS credentials in URLs or logs, and support for receiver requests and byte ranges; validate reachability, seeking, concurrent requests, access controls and cleanup on real devices before relying on it. Direct NAS DLNA URLs are an alternative only when the NAS exposes suitable resources; they are not implied by SMB access. Test receiver format support and explicitly report unsupported tracks; transcoding, service-specific stream rights and authenticated streaming sources need separate evaluation.

Remote playback bypasses the local GStreamer audio pipeline, so its equalizer, effects and local audio output cannot be assumed to apply. Design synchronization of position, queue, track changes, scrobbling, errors and disconnects, including behavior when the app is backgrounded or terminated; never silently start phone playback when a remote connection fails. Keep alarm playback independent of the selected remote output. Android's [local-network guidance](https://developer.android.com/privacy-and-security/local-network-permission) says direct LAN access requires runtime permission when targeting Android 17/API 37 or higher; the current Android 34 package does not require that new permission. Multicast discovery may also require a short-lived [Wi-Fi multicast lock](https://developer.android.com/reference/android/net/wifi/WifiManager.MulticastLock), which affects battery use. System-mediated output selection may help for supported Cast routes, but does not establish UPnP support.

**Implementation choices (2026-11-29):** Put output selection near the player controls and continue the current track at its position when changing outputs. When the source cannot seek, resume at the live point or restart the track with a notice. The requested scope includes local and NAS music, radio and streaming services; Spotify remains excluded from Android. The user agreed to test local/NAS playback on the FP5 as an incremental first build, with radio and streaming still required follow-up work.

**Implementation progress:** A seekable-file HTTP relay, SSDP renderer discovery and asynchronous UPnP control commands have been added as foundations. An output selector and player integration are in progress and have focused native tests, but review is not complete. A matching-signature Android test package was installed over the existing app on the FP5 on 2026-11-29 without clearing its data, and the app launched. Discovery, phone-hosted receiver playback, NAS files, output switching and alarm handover still require real-device testing. Radio and streaming are not yet supported by the network output.

**FP5 discovery check (2026-11-29):** The output picker initially reported no network players, though the phone could reach the receiver's HTTP device description. An independent multicast SSDP probe using an unconnected UDP socket received a response; a prior connected-UDP probe was not a valid test of unicast replies. In later attempts the app received and parsed the Marantz response, and the user reported it appeared on three repeated searches. The cause of the initial failure remains unknown. Phone-hosted playback has not yet been tested.

**First steps:**
- Verify the NR1504's available firmware, renderer capabilities and how Spotify currently connects to it.
  Spotify connectivity does not establish support for arbitrary local/NAS audio or access to the same integration from Strawberry.
- Assess supported options such as DLNA/UPnP renderers, HEOS, Chromecast or AirPlay against the actual device, available APIs, licensing and maintenance requirements.
  Record feasibility, limitations and validation requirements for every requested option, including Spotify Connect's service/content restrictions and Android's existing Bluetooth audio routing.
  Explicitly discuss any unsupported or restricted option with the user rather than promising universal compatibility.
- Agree the implementation order and design a shared device picker, active-output indication and return-to-phone behavior before implementation.
- Determine whether the receiver can fetch the media directly or needs a phone-hosted stream, accounting for NAS authentication, codecs, seeking, transcoding and network reachability.
  Never expose NAS credentials in receiver URLs or logs.
- Assess discovery permissions, background playback, audio focus, volume control, queue ownership and device/network disconnection handling.
- Implement only the agreed feasible scope, preserve existing phone/desktop output, and verify on the FP5 with the actual Marantz, including local/NAS tracks, pause/resume, seeking and track transitions.

## 30. Make Context collection statistics readable on Android

**Status:** Planned

**Problem:** On Android, the text displaying collection statistics on the Context page, including the total number of tracks, is too small to read comfortably.

**Goal:** Make the collection statistics readable on phone screens, respecting Android font scaling and preserving the desktop appearance.
Verify text size, wrapping and layout on the FP5 and emulator, including narrow screens and larger font settings.

## 31. Fit the Now Playing cover in landscape Context

**Status:** Planned

**Problem:** In landscape orientation, the Now Playing cover on the Android Context page is too large to fit the screen.

**Goal:** Adapt the cover size to the available landscape screen space while preserving its aspect ratio and image quality.
Keep the remaining content and cover actions usable, preserve the portrait and desktop layouts, and verify on the FP5 and emulator.

## 32. Add Android Collection browsing tabs

**Status:** Planned

**Goal:** Add separate Artists, Albums and Songs lists and a Search tab to the Android Collection, similar to the Qobuz navigation.
These browse and search the scanned local/NAS collection, not Qobuz favorites or its online catalog.
Put compilation artists in an expandable letter group named Various.

**Approach:**
- Keep the desktop Collection unchanged and preserve existing collection data, settings, playlist actions and navigation.
- Coordinate the new lists with item 27's touch scrolling and explicit selection-mode work.
- Keep each tab's position and selection where practical; handle collection updates and filtering without duplicate tracks in playlist actions.
- Verify browsing, search, Various, touch gestures and playlist actions on the emulator and FP5.

## 33. Make the Cover Manager usable on Android

**Status:** Planned

**Problem:** The user reports that Tools > Cover Manager is not functional in the current Android layout. This supersedes the earlier "Works" assessment in [the feature audit](./ANDROID_FEATURE_AUDIT.md) for the current layout.

**Goal:** Make it possible to browse album covers and use the existing cover actions by touch on a phone, without changing the desktop layout.

**Approach:**
- Reproduce the issue on the FP5 and emulator. Identify which controls are clipped, unreachable, or fail to respond to touch.
- Adapt the Android layout so album browsing, scrolling, and cover actions fit the available screen space. Reuse the existing cover-management logic.
- Verify browsing and cover actions on the FP5 and emulator in portrait and landscape, including Back navigation.

## 34. Monitor NAS collection changes and catch up after reconnecting

**Status:** Done (SMB change monitoring with polling fallback, reconnect and overflow reconciles, cancellable connecting, rescans of only the notified folders, and stopping monitors in the background implemented and verified with the loopback SMB server, the Android emulator and a real Synology NAS: an added file appeared and a deleted file became unavailable without restarting the app)

**Goal:** While collection monitoring is enabled, use SMB change notifications to detect changes on configured NAS folders and update the collection.
After a connection interruption, catch up on changes missed while disconnected without discarding existing entries if the NAS remains unavailable.

**Approach:**
- Keep NAS monitoring separate from local filesystem watching, and honor collection monitoring, startup-update and scan-cancellation settings.
- Handle unsupported notifications, reconnects, notification overflow, changed NAS settings, and app shutdown explicitly; avoid leaking credentials.
- Reconcile all folders after missed notifications, including in-place file changes that may not change a folder's modification time.
- Verify additions, modifications, removals, disconnection and reconnection, including changes made while offline, using a notification-capable SMB server and the existing collection safety regressions.
- Verify Android lifecycle behavior and document that the app cannot monitor while it is not running.

**Android lifecycle:** Nothing is monitored while the app is not in the foreground.
The NAS monitors stop when the app is hidden or suspended and start again when it is active, then scan the folders whose modification time changed meanwhile, like the update on startup.
Stopping cancels the monitors and stops a running NAS scan at once, scans already requested are skipped, so the monitors start again within seconds.
An in-place tag edit made while the app is hidden, which doesn't change its folder's modification time, is found by the next full reconcile, after an overflow, a changed location, a reconnect or a manual full scan.

**Unavailable songs:** A file deleted from the NAS stays in the collection as unavailable, with its play counts and ratings.
Settings > General > Collection > Automatic updating > Expire unavailable songs after removes such songs when the number of days has passed since they were last seen, unless a playlist contains them; 0 keeps them.
The expiry runs at the end of an incremental or full scan: the update on startup, the daily periodic update, Update changed collection folders and Do a full collection rescan, not after the scans of notified NAS folders.
Remove unavailable songs now, below that setting, removes all of them at once after a confirmation which shows how many there are.

## 35. Play a selected song with the main Play button on Android

**Status:** Planned

**Goal:** Select a song in Collection, the current playlist, saved playlists or a streaming service, then start that song with the main player's Play button.

**Partial progress:** The main Play button now starts a different opened playlist on Android, preserving its last played position when available.
Selecting an individual song to play across these sources remains planned.

**Approach:**
- Design a clear single-song selection that works with touch scrolling and Collection's existing multi-selection mode.
- Define how selection interacts with an existing playlist, queue, paused playback and the Play button when no song is selected before implementing it.
- Preserve desktop behavior and verify each source, navigation, playback and selection on the FP5 and emulator.

## 36. Prepare an F-Droid build

**Status:** Planned

**Goal:** Investigate and prepare Strawberry's Android build for distribution through F-Droid, subject to its review and acceptance.

**Approach:**
- Check the current [F-Droid inclusion policy](https://f-droid.org/docs/Inclusion_Policy/), including the fork's identity, licenses, source availability, non-free dependencies and any applicable anti-features.
- Create a command-line build suitable for F-Droid's build environment.
  Audit the current prebuilt Qt, GStreamer and OpenSSL dependencies and build them from source or establish an allowed alternative; do not assume those prebuilts are accepted.
- Decide which optional integrations can be distributed. Spotify is no longer included in Android builds; its historical plugin licence investigation is in item 22.
  Do not publish private API credentials.
- Prepare versioned releases and the required app and build metadata, and test the build and APK before submitting to the main repository.
  Evaluate reproducible builds and signing-key/update compatibility before publishing.
- Consider a separate F-Droid repository if main-repository inclusion is not feasible; discuss the distribution and signing choice before publishing.

## 37. Integrate Smart Playlists into playlist creation

**Status:** Planned

**Goal:** On Android, offer Smart Playlists as part of creating a playlist instead of a separate sidebar tab.

**Approach:**
- Design a clear choice between creating a regular playlist and using a Smart Playlist generator.
- Consider a Smart Playlist button in the Playlists toolbar, either to the right of Delete or between New playlist and New folder.
- Keep existing Smart Playlist definitions discoverable and editable, including long-press actions and the reusable preview behavior from item 16.
- Preserve existing playlists and playback, follow the Android hierarchy and Back navigation rules, and leave desktop navigation unchanged.
- Verify creation, editing, previews and navigation on the FP5 and emulator before removing the separate Android sidebar tab.

## 38. Audit remaining desktop-style popups on Android

**Status:** Planned

**Goal:** Identify and replace remaining desktop-style dialogs that are unusable or difficult to operate by touch on Android.

**Candidates found in code; device behavior not yet verified:**
- Smart Playlist invalid date-range warning.
- Subsonic, Jellyfin and Plex connection errors, confirmations and test results, including Jellyfin's unencrypted-connection warning.
- Collection folder errors and the confirmation before writing play counts and ratings to files.
- The collection rescan notice shown after certain database upgrades.

**Approach:**
- Audit other reachable dialogs as well, distinguishing desktop-only paths and Android's native file pickers from desktop-style popups.
- Verify candidates on the emulator and FP5 without changing saved credentials, triggering destructive actions or modifying the collection.
- Replace problematic Android dialogs with existing touch-friendly pages or confirmations, preserving explicit consent and desktop behavior.
- Test and review each change separately.
