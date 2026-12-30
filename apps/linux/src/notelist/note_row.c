#include "notelist/note_row.h"

#include "core/i18n.h"
#include "notelist/note_format.h"

#define THUMB_SIDE 42

struct _BerestaNoteRow {
	GtkBox parent_instance;
	GtkListItem *item; // weak: it holds the row
	BerestaNote *note;
	GtkWidget *pin, *title, *tasks, *detail, *info_row, *info_icon, *info, *thumb;
};

G_DEFINE_FINAL_TYPE(BerestaNoteRow, beresta_note_row, GTK_TYPE_BOX)

static GtkWidget *label(const char *style) {
	GtkWidget *l = gtk_label_new(NULL);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
	gtk_label_set_single_line_mode(GTK_LABEL(l), TRUE);
	if (style)
		gtk_widget_add_css_class(l, style);
	return l;
}

static void beresta_note_row_dispose(GObject *obj) {
	BerestaNoteRow *self = BERESTA_NOTE_ROW(obj);
	g_clear_object(&self->note);
	G_OBJECT_CLASS(beresta_note_row_parent_class)->dispose(obj);
}

static void beresta_note_row_class_init(BerestaNoteRowClass *klass) {
	G_OBJECT_CLASS(klass)->dispose = beresta_note_row_dispose;
	gtk_widget_class_set_css_name(GTK_WIDGET_CLASS(klass), "noterow");
}

static void beresta_note_row_init(BerestaNoteRow *self) {
	gtk_orientable_set_orientation(GTK_ORIENTABLE(self), GTK_ORIENTATION_HORIZONTAL);
	gtk_box_set_spacing(GTK_BOX(self), 8);

	GtkWidget *lines = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_widget_set_hexpand(lines, TRUE);
	gtk_widget_set_valign(lines, GTK_ALIGN_CENTER);

	GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	self->pin	   = gtk_image_new_from_icon_name("view-pin-symbolic");
	gtk_widget_add_css_class(self->pin, "pin");
	self->title = label("title");
	gtk_widget_set_hexpand(self->title, TRUE);
	self->tasks = label("tasks");
	gtk_widget_add_css_class(self->tasks, "numeric");
	gtk_widget_add_css_class(self->tasks, "dim-label");
	gtk_label_set_ellipsize(GTK_LABEL(self->tasks), PANGO_ELLIPSIZE_NONE);
	gtk_box_append(GTK_BOX(top), self->pin);
	gtk_box_append(GTK_BOX(top), self->title);
	gtk_box_append(GTK_BOX(top), self->tasks);

	self->detail = label("detail");
	gtk_label_set_use_markup(GTK_LABEL(self->detail), TRUE);

	self->info_row	= gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	self->info_icon = gtk_image_new();
	gtk_widget_add_css_class(self->info_icon, "info-icon");
	gtk_widget_add_css_class(self->info_icon, "dim-label");
	self->info = label("info");
	gtk_widget_add_css_class(self->info, "dim-label");
	gtk_box_append(GTK_BOX(self->info_row), self->info_icon);
	gtk_box_append(GTK_BOX(self->info_row), self->info);

	gtk_box_append(GTK_BOX(lines), top);
	gtk_box_append(GTK_BOX(lines), self->detail);
	gtk_box_append(GTK_BOX(lines), self->info_row);

	// the middle square of the image (the list crops it), rounded (style: .thumbnail)
	self->thumb = gtk_image_new();
	gtk_image_set_pixel_size(GTK_IMAGE(self->thumb), THUMB_SIDE);
	gtk_widget_set_valign(self->thumb, GTK_ALIGN_CENTER);
	gtk_widget_set_overflow(self->thumb, GTK_OVERFLOW_HIDDEN);
	gtk_widget_add_css_class(self->thumb, "thumbnail");

	gtk_box_append(GTK_BOX(self), lines);
	gtk_box_append(GTK_BOX(self), self->thumb);
}

GtkWidget *beresta_note_row_new(GtkListItem *item) {
	BerestaNoteRow *self = g_object_new(BERESTA_TYPE_NOTE_ROW, NULL);
	self->item			 = item;
	return GTK_WIDGET(self);
}

void beresta_note_row_set_item(BerestaNoteRow *self, GtkListItem *item) {
	self->item = item;
	if (!item)
		g_clear_object(&self->note);
}

void beresta_note_row_show(BerestaNoteRow *self, BerestaNote *note, const char *date, const char *info, const char *info_icon,
		GdkPaintable *thumbnail) {
	g_set_object(&self->note, note);
	gtk_widget_set_visible(self->pin, note->pinned && !note->trashed);
	gtk_label_set_text(GTK_LABEL(self->title), *note->title ? note->title : C_("NoteList", "New Note"));
	gtk_widget_set_visible(self->tasks, note->tasks_total > 0);
	if (note->tasks_total) {
		g_autofree char *tasks = g_strdup_printf("%u/%u", note->tasks_done, note->tasks_total);
		gtk_label_set_text(GTK_LABEL(self->tasks), tasks);
	}
	g_autofree char *detail = beresta_note_list_detail_markup(date, note->snippet);
	gtk_label_set_markup(GTK_LABEL(self->detail), detail);
	gtk_widget_set_visible(self->info_row, info != NULL);
	gtk_label_set_text(GTK_LABEL(self->info), info ? info : "");
	gtk_image_set_from_icon_name(GTK_IMAGE(self->info_icon), info_icon);
	gtk_image_set_from_paintable(GTK_IMAGE(self->thumb), thumbnail);
	gtk_widget_set_visible(self->thumb, thumbnail != NULL);
}

BerestaNote *beresta_note_row_get_note(BerestaNoteRow *self) { return self->note; }

GtkListItem *beresta_note_row_get_item(BerestaNoteRow *self) { return self->item; }

char *beresta_note_row_describe(BerestaNoteRow *self) {
	return g_strdup_printf("%s%s|%s|%s|%s%s", gtk_widget_get_visible(self->pin) ? "📌" : "", gtk_label_get_text(GTK_LABEL(self->title)),
			gtk_widget_get_visible(self->tasks) ? gtk_label_get_text(GTK_LABEL(self->tasks)) : "",
			gtk_label_get_label(GTK_LABEL(self->detail)),
			gtk_widget_get_visible(self->info_row) ? gtk_label_get_text(GTK_LABEL(self->info)) : "",
			gtk_widget_get_visible(self->thumb) ? "|thumb" : "");
}
