/* Native Mac OS 9 in-app updater and build switcher (upgrade / downgrade).
 *
 * Checks http://os94ever.arph.org/updates.txt on startup (when enabled in
 * Preferences -> General) and on demand. Downloads ONLY the standalone
 * MacBinary II app binary (Milla-VERSION.app.bin), streams its data and
 * resource forks into Milla.new in the running application's folder, preserves
 * the user's custom 'SIZE' (-1) Memory setting, renames the running app to
 * Milla.old, moves Milla.new into place, and relaunches via LaunchApplication
 * right as the old process exits. */
#ifndef AURA_MACOS9_UPDATER_MAC_H
#define AURA_MACOS9_UPDATER_MAC_H

#include <Multiverse.h>
#include <stdbool.h>

/* Called once after mac_net_init(): deletes leftover Milla.old and starts
 * a background update check when g_browser->prefs.check_updates is true. */
void mac_updater_startup(void);

/* Called from main.c idle_all(): drives deferred alerts, progress updates,
 * binary swap, and delayed Milla.old cleanup. */
void mac_updater_idle(void);

/* True while checking for updates or downloading a build binary. */
bool mac_updater_busy(void);

/* Called at the very end of main() after au_app_quit/mac_net_quit so the new
 * Milla binary launches cleanly with saved session/prefs. */
void mac_updater_finish_relaunch(void);

/* Preferences -> General pane controls (embedded in the General user pane). */
void prefs_updater_build(WindowPtr win, ControlHandle pane, short y_check_row);
bool prefs_updater_click(ControlHandle c);
void prefs_updater_idle(WindowPtr win);
void prefs_updater_close(void);

#endif
