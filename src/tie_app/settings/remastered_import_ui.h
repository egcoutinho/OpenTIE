#ifndef TIE_APP_SETTINGS_REMASTERED_IMPORT_UI_H
#define TIE_APP_SETTINGS_REMASTERED_IMPORT_UI_H

/*
 * The Import for Remastered button of Settings > Remaster, and the window that
 * shows an import while it runs. The import itself is in
 * remastered_import/import.h; it runs on a thread of its own.
 *
 * Builds without the importer (no TIE_HAS_REMASTERED_IMPORT) get empty
 * versions of these, so settings.c doesn't need to test for it.
 */

#include <stdbool.h>
#include <stddef.h>

#include "aeron/scene/ui.h"
#include "tie_app/config/app_config.h"
#include "tie_app/setup/remastered_folder.h"

/* Saves the settings to the config file now. */
typedef bool (*TieRemasteredImportPersistFn)(char* error, size_t capacity);

#ifdef TIE_HAS_REMASTERED_IMPORT

/* Whether this build can import: the TFTC-C row and the button are shown. */
static inline bool TieRemasteredImportUi_Available(void) { return true; }

/* The button, with the reason when it can't be used. `destination` is the
 * folder that is shown; `status` is what it holds. Pressing it sets
 * `launch->remastered_folder` to `destination`, saves the settings with
 * `persist` and starts the import. */
void TieRemasteredImportUi_Draw(AeronUiContext* ui, TieAppLaunchOptions* launch, const char* destination,
								TieRemasterStatus status, TieRemasteredImportPersistFn persist);

/* The window of a running or finished import. Call it inside the Settings window. */
void TieRemasteredImportUi_DrawModal(AeronUiContext* ui);

/* Whether the window is open: Settings can't be closed until it is. */
bool TieRemasteredImportUi_Busy(void);

/* Changes each time an import ends: what a folder holds may have changed. */
unsigned TieRemasteredImportUi_Generation(void);

/* Forget what the button checked, as when Settings opens. */
void TieRemasteredImportUi_Refresh(void);

/* Stops a running import and waits for its thread. */
void TieRemasteredImportUi_Shutdown(void);

#else

static inline bool TieRemasteredImportUi_Available(void) { return false; }
static inline void TieRemasteredImportUi_Draw(AeronUiContext* ui, TieAppLaunchOptions* launch,
											  const char* destination, TieRemasterStatus status,
											  TieRemasteredImportPersistFn persist) {
	(void)ui, (void)launch, (void)destination, (void)status, (void)persist;
}
static inline void TieRemasteredImportUi_DrawModal(AeronUiContext* ui) { (void)ui; }
static inline bool TieRemasteredImportUi_Busy(void) { return false; }
static inline unsigned TieRemasteredImportUi_Generation(void) { return 0; }
static inline void TieRemasteredImportUi_Refresh(void) {}
static inline void TieRemasteredImportUi_Shutdown(void) {}

#endif

#endif /* TIE_APP_SETTINGS_REMASTERED_IMPORT_UI_H */
