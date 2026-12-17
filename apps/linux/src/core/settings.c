#include "core/settings.h"

#include "core/keyring.h"

gboolean beresta_run_from_build_tree(void) {
	static int from_build = -1;
	if (from_build < 0) {
		g_autofree char *exe   = g_file_read_link("/proc/self/exe", NULL);
		g_autofree char *build = g_path_get_dirname(BERESTA_BUILD_DATADIR);
		from_build			   = exe && g_str_has_prefix(exe, build);
	}
	return from_build;
}

static GSettingsSchemaSource *source(void) {
	static GSettingsSchemaSource *src;
	if (src)
		return src;
	GSettingsSchemaSource *def			 = g_settings_schema_source_get_default();
	g_autoptr(GSettingsSchema) installed = def ? g_settings_schema_source_lookup(def, BERESTA_APP_ID, TRUE) : NULL;
	// the build tree's own schemas when run from it, else the installed ones
	if ((!installed || beresta_run_from_build_tree()) && !g_getenv("GSETTINGS_SCHEMA_DIR")) {
		g_autoptr(GError) error = NULL;
		src						= g_settings_schema_source_new_from_directory(BERESTA_BUILD_DATADIR, def, FALSE, &error);
		if (src)
			return src;
		g_warning("settings: %s", error->message);
	}
	src = def ? g_settings_schema_source_ref(def) : NULL;
	return src;
}

GSettings *beresta_settings_new(const char *schema_id, const char *path) {
	GSettingsSchemaSource *src		  = source();
	g_autoptr(GSettingsSchema) schema = src ? g_settings_schema_source_lookup(src, schema_id, TRUE) : NULL;
	if (!schema)
		g_error("the settings schema %s is not installed (run the app from its build tree or install it)", schema_id);
	return g_settings_new_full(schema, NULL, path);
}

GSettings *beresta_settings(void) {
	static GSettings *settings;
	if (!settings)
		settings = beresta_settings_new(BERESTA_APP_ID, NULL);
	return settings;
}

const char *beresta_settings_library_namespace(void) {
	static char *ns;
	if (ns)
		return ns;
	const char *file = beresta_keyring_get_key_file();
	if (!file)
		return ns = g_strdup("");
	g_autofree char *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, file, -1);
	hash[12]			  = 0;
	return ns			  = g_strdup_printf("test-%s/", hash);
}
