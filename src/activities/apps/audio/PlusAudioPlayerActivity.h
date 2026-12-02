#pragma once

/*
 * Local audio player for the Metalio E-INK4 Plus.
 *
 * The page is only compiled into the Plus shell (CROSSPOINT_PLUS_PORT); every
 * other target sees an empty translation unit. Decoding and the BH1098 link
 * live in the port's cpyos_media/cpyos_metalio_bsp components; this file is the
 * list + transport UI.
 *
 *   files under /music: .wav, .mp3, .opus, .ogg
 *
 * Back from the player stops playback and returns to the list (or pops back to
 * the file browser when the page was pushed from there); Back from the list
 * leaves the app. Playback never runs on the UI task (plus_media owns a
 * worker), and the page prevents auto-sleep while a track is active.
 *
 * The player page is laid out like the rest of the shell: header + subheader,
 * a rounded cover card (embedded APIC / Opus picture, or the music-note
 * placeholder), title, format line, progress bar, clock and three rounded
 * transport buttons whose hit boxes are the drawn rects.
 */

#if defined(CROSSPOINT_PLUS_PORT)

#include <cstdint>
#include <string>
#include <utility>

#include <I18nKeys.h>

#include "activities/Activity.h"

class PlusAudioPlayerActivity final : public Activity {
 public:
  // initialPath: a file under /music (selected in the list) or anywhere else on
  // the SD card (played directly; the caller's Back returns to the file
  // browser). fromFileBrowser also changes Back from the transport to pop this
  // page instead of showing the /music list.
  PlusAudioPlayerActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                          std::string initialPath = {}, bool fromFileBrowser = false)
      : Activity("PlusAudioPlayer", renderer, mappedInput),
        initialPath_(std::move(initialPath)),
        fromFileBrowser_(fromFileBrowser) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  void prepareForSleep() override;
  bool preventAutoSleep() override;

  void debugConfirm() override;
  void debugCancel() override;

 private:
  enum class Phase : uint8_t { List, Player, Error };

  struct Track {
    char name[256];
    uint32_t bytes;
  };

  static constexpr int kMaxTracks = 64;

  void loadTracks();
  void playPath(const std::string& path);
  void playTrack(int index);
  void moveSelection(int delta);
  void stepTrack(int delta);
  bool seekBy(int seconds);

  /* Cover art: extracted once per track into a 1-bit BMP the page draws 1:1. */
  void refreshCover(const std::string& path);
  void clearCover();
  void resolveFailure();
  void togglePlayback();
  void handlePlayerTouch(int x, int y);

  void renderPlayer();
  void renderFailure();

  int rowCount() const;
  int rowHeight() const;
  int listTop() const;
  int listHeight() const;
  std::string rowTitleOf(int row) const;
  std::string rowSubtitleOf(int row) const;

  std::string initialPath_;
  std::string externalName_;
  std::string lastPath_;   /* what was handed to plus_media::play() */
  std::string coverPath_;  /* track whose cover was built into coverBmpPath_ */
  std::string reason_;     /* failure reason for Phase::Error ("file not found") */
  bool fromFileBrowser_ = false;
  bool external_ = false; /* playing a path outside the /music list */

  Phase phase_ = Phase::List;
  Track tracks_[kMaxTracks] = {};
  int count_ = 0;
  int selected_ = 0;
  bool coverReady_ = false;
  uint32_t lastSecond_ = 0;
  int lastState_ = -1;
};

#endif  // CROSSPOINT_PLUS_PORT