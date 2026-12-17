#ifndef BERESTA_CORE_SETTINGS_H
#define BERESTA_CORE_SETTINGS_H

/* =========================================================
 * settings: GSettings, schema net.jlab13.beresta (data/net.jlab13.beresta.gschema.xml)
 *
 * The installed schemas are used when there are some; a run from the build tree uses the ones
 * compiled there (BERESTA_BUILD_DATADIR), so the app runs without installing. Tests set
 * GSETTINGS_BACKEND=memory.
 * ========================================================= */

#include <gio/gio.h>

// the app's settings (one object for the process)
GSettings *beresta_settings(void);
// TRUE when the program runs from the build tree (not installed): it then uses the build's own
// schemas, translations and icons
gboolean beresta_run_from_build_tree(void);
// settings of another schema of ours; path NULL for a schema with a fixed path
GSettings *beresta_settings_new(const char *schema_id, const char *path);
// settings that belong to one library (sync) live under a path with this: "" for the real
// library, "test-<hash of the key file>/" for a test one (--key-file)
const char *beresta_settings_library_namespace(void);

#endif // BERESTA_CORE_SETTINGS_H
