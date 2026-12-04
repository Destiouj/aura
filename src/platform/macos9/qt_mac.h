/* Embedded QuickTime 6 movie player for Aura on Mac OS 9.
 *
 * Dynamically loads QuickTimeLib via CFM (so Aura runs even without
 * QuickTime installed and needs no Apple QuickTime headers or stub
 * libraries at link time). Fetches only the remote MP4's 'moov' box
 * over HTTP (jumping over 'mdat' with Range), rewrites it into a
 * QuickTime 6 reference movie (src/media/mp4ref.h), and embeds a
 * QuickTime MovieController directly inside the BrowserWin just like
 * Internet Explorer 5's QuickTime extension. */
#ifndef AURA_MACOS9_QT_MAC_H
#define AURA_MACOS9_QT_MAC_H

#include "core/core.h"
#include "paint/paint.h"

#include <Multiverse.h>
#include <stdbool.h>

typedef struct MacQtPlayer MacQtPlayer;

/* Loads QuickTimeLib and calls EnterMovies() once at launch. */
void mac_qt_init(void);
/* Calls ExitMovies() at quit (after all windows are closed). */
void mac_qt_quit(void);
/* True when QuickTimeLib loaded and EnterMovies() succeeded. */
bool mac_qt_available(void);
/* True when any browser window currently has a loading or playing movie. */
bool mac_qt_any_active(void);

MacQtPlayer *mac_qt_new(WindowPtr win);
void mac_qt_free(MacQtPlayer *q);

/* Starts streaming an http:// MP4/MOV URL inside doc_rect (document
 * coordinates relative to page origin). Returns true if started. */
bool mac_qt_play(MacQtPlayer *q, const char *url, AuIRect doc_rect, AuIRect page_rect, int scroll_x, int scroll_y);
/* Stops playback/fetching and removes the embedded controller. */
void mac_qt_stop(MacQtPlayer *q);

/* Updates the embedded controller's window rect and clip after scroll or resize. */
void mac_qt_layout(MacQtPlayer *q, AuIRect page_rect, int scroll_x, int scroll_y);
/* Current visible window rectangle to exclude from BrowserWin's CopyBits. */
AuIRect mac_qt_visible_rect(const MacQtPlayer *q);
/* True while a movie is loading, playing, or showing a status box. */
bool mac_qt_is_active(const MacQtPlayer *q);

void mac_qt_idle(MacQtPlayer *q);
void mac_qt_draw(MacQtPlayer *q);
void mac_qt_activate(MacQtPlayer *q, bool on);
/* Passes mouse/key events to MCIsPlayerEvent. Returns true if consumed. */
bool mac_qt_event(MacQtPlayer *q, const EventRecord *ev);

/* True when the active stream has a parsed movie index ready to save as a
 * self-contained QuickTime 6 .mov file. */
bool mac_qt_can_save(const MacQtPlayer *q);
/* Prompts via StandardPutFile and saves the active stream as a self-contained
 * QuickTime 6 .mov ('MooV'/'TVOD') readable offline by QuickTime Player 6. */
void mac_qt_save_mov(MacQtPlayer *q, const char *suggested_name);

#endif
