#include "app/shortcuts.h"

#include "core/i18n.h"

// libadwaita 1.8 has AdwShortcutsDialog; until then GTK's window (deprecated in GTK 4.18)
G_GNUC_BEGIN_IGNORE_DEPRECATIONS

typedef struct {
	const char *title;
	const char *action; // the keys come from the app's accels
	const char *keys;	// or these (keys of the text with no action)
} Item;

static GtkShortcutsGroup *group(const char *title, const Item *items, gsize n) {
	GtkShortcutsGroup *g = g_object_new(GTK_TYPE_SHORTCUTS_GROUP, "title", title, NULL);
	for (gsize i = 0; i < n; i++) {
		GtkShortcutsShortcut *s =
				items[i].action ? g_object_new(GTK_TYPE_SHORTCUTS_SHORTCUT, "title", items[i].title, "action-name", items[i].action, NULL)
								: g_object_new(GTK_TYPE_SHORTCUTS_SHORTCUT, "title", items[i].title, "accelerator", items[i].keys, NULL);
		gtk_shortcuts_group_add_shortcut(g, s);
	}
	return g;
}

// two columns of at most 15 rows: one page
static GtkShortcutsSection *section(const char *name, const char *title) {
	return g_object_new(GTK_TYPE_SHORTCUTS_SECTION, "section-name", name, "title", title, "max-height", 15, NULL);
}

#define GROUP(section, title, items) gtk_shortcuts_section_add_group(section, group(title, items, G_N_ELEMENTS(items)))

static GtkShortcutsWindow *build(void) {
	const Item general[] = {
			{C_("Menu", "Preferences"), "app.preferences"},
			{C_("Menu", "Keyboard Shortcuts"), "app.shortcuts"},
			{C_("Window", "Main Menu"), NULL, "F10"},
			{C_("Menu", "Show Sidebar"), "win.toggle-sidebar"},
			{C_("Menu", "Hide Markdown"), NULL, "<Ctrl>slash"}, // (without the keypad's, which looks the same)
			{C_("Menu", "Enter Full Screen"), "win.fullscreen"},
			{C_("Menu", "Close"), "win.close"},
			{C_("App", "Quit"), "app.quit"},
	};
	const Item notes[] = {
			{C_("Menu", "New Note"),				 "list.new-note"		},
			{C_("Menu", "New Folder"),			   "sidebar.new-folder" },
			{C_("Menu", "Open Note in New Window"), "note.open-in-window"},
			{C_("Menu", "Pin Note"),				 "note.pin"		   },
			{C_("Menu", "Search Notes"),			 "win.focus-search"   },
			{C_("Menu", "Sync Now"),				 "app.sync-now"	   },
			{C_("Menu", "Go to Folders"),			  "win.focus-folders"	 },
			{C_("Menu", "Go to Notes List"),		 "win.focus-list"	 },
			{C_("Menu", "Go to Note"),			   "win.focus-note"	   },
	};
	const Item edit[] = {
			{C_("Menu", "Undo"),					 "editor.undo"		  },
			{C_("Menu", "Redo"),					 "editor.redo"		  },
			{C_("Menu", "Paste and Match Style"),  "editor.paste-plain"	  },
			{C_("Menu", "Select All"),			   "editor.select-all"	  },
			{C_("Menu", "Find…"),				  "editor.find"		   },
			{C_("Menu", "Find and Replace…"),	  "editor.find-replace"  },
			{C_("Menu", "Find Next"),			  "editor.find-next"		},
			{C_("Menu", "Find Previous"),		  "editor.find-previous" },
			{C_("Menu", "Use Selection for Find"), "editor.find-selection"},
			{C_("Menu", "Attach File…"),			 "editor.attach-file"	 },
	};
	const Item format[] = {
			{C_("Menu", "Title"),	  "editor.format-title"	   },
			{C_("Menu", "Heading"),	"editor.format-heading"   },
			{C_("Menu", "Subheading"), "editor.format-subheading"},
			{C_("Menu", "Body"),		 "editor.format-body"		 },
			{C_("Menu", "Monostyle"),  "editor.format-monostyle" },
	};
	const Item lists[] = {
			{C_("Menu", "Bulleted List"),	  "editor.bulleted-list" },
			{C_("Menu", "Dashed List"),		"editor.dashed-list"	},
			{C_("Menu", "Numbered List"),	  "editor.numbered-list" },
			{C_("Menu", "Checklist"),		  "editor.checklist"		},
			{C_("Menu", "Mark as Checked"), "editor.mark-checked"	 },
			{C_("Menu", "Quote"),			  "editor.quote"			},
			{C_("Menu", "Increase Indent"), "editor.indent"		   },
			{C_("Menu", "Decrease Indent"), "editor.outdent"		},
			{C_("Menu", "Move Item Up"),	 "editor.move-item-up"  },
			{C_("Menu", "Move Item Down"),  "editor.move-item-down"},
	};
	const Item text[] = {
			{C_("Menu", "Bold"),			 "editor.bold"		  },
			{C_("Menu", "Italic"),		   "editor.italic"		  },
			{C_("Menu", "Strikethrough"),  "editor.strikethrough" },
			{C_("Menu", "Add Link"),		 "editor.add-link"	  },
			{C_("Menu", "Insert Divider"), "editor.insert-divider"},
	};
	const Item font[] = {
			{C_("Menu", "Bigger"),	   "app.font-bigger" },
			{C_("Menu", "Smaller"),		"app.font-smaller"},
			{C_("Menu", "Default Size"), "app.font-reset"	 },
	};
	const Item table[] = {
			{C_("Menu", "Insert Table"), "editor.insert-table"},
			{C_("Menu", "Add Row Above"), "editor.table-add-row-above"},
			{C_("Menu", "Add Row Below"), "editor.table-add-row-below"},
			{C_("Menu", "Add Column Before"), "editor.table-add-column-before"},
			{C_("Menu", "Add Column After"), "editor.table-add-column-after"},
			{C_("Menu", "Next Cell"), NULL, "Tab"},
			{C_("Menu", "Previous Cell"), NULL, "<Shift>Tab"},
			{C_("Menu", "Cell Below"), NULL, "Return"},
			{C_("Menu", "Cell Above"), NULL, "<Shift>Return"},
			{C_("Menu", "Line Break in Cell"), NULL, "<Alt>Return"},
			{C_("Menu", "Tab Character"), NULL, "<Ctrl>Tab"},
	};

	// a section per page: GtkShortcutsSection re-flows its groups each time it is shown and then
	// puts its pages in reverse order (GTK 4.18). The window offers the sections in its title
	GtkShortcutsSection *main = section("general", C_("Menu", "General"));
	GROUP(main, C_("Menu", "General"), general);
	GROUP(main, C_("Menu", "Notes"), notes);
	GtkShortcutsSection *editing = section("edit", C_("Menu", "Edit"));
	GROUP(editing, C_("Menu", "Edit"), edit);
	GROUP(editing, C_("Menu", "Table"), table);
	// the Format menu's parts: a group is never split, and the whole menu in one would make the
	// window taller than a laptop's screen
	GtkShortcutsSection *formats = section("format", C_("Menu", "Format"));
	GROUP(formats, C_("Menu", "Format"), format);
	GROUP(formats, C_("Menu", "Text"), text);
	GROUP(formats, C_("Menu", "Lists"), lists);
	GROUP(formats, C_("Menu", "Font"), font);

	// the help overlay of an application window: only then does it show the accelerators of its
	// action-name items (GtkShortcutsWindow resolves them through the window it is set on)
	GtkShortcutsWindow *window = g_object_new(GTK_TYPE_SHORTCUTS_WINDOW, NULL);
	gtk_shortcuts_window_add_section(window, main);
	gtk_shortcuts_window_add_section(window, editing);
	gtk_shortcuts_window_add_section(window, formats);
	return window;
}

void beresta_shortcuts_present(GtkWidget *parent) {
	GtkRoot *root = parent ? gtk_widget_get_root(parent) : NULL;
	if (!GTK_IS_APPLICATION_WINDOW(root))
		return;
	GtkApplicationWindow *app_window = GTK_APPLICATION_WINDOW(root);
	if (!gtk_application_window_get_help_overlay(app_window))
		gtk_application_window_set_help_overlay(app_window, build());
	gtk_window_present(GTK_WINDOW(gtk_application_window_get_help_overlay(app_window)));
}

G_GNUC_END_IGNORE_DEPRECATIONS
