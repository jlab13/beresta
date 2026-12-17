#include "attachments/attachment_presenter.h"

/* a stand-in until the attachments part is written: attachment links show as text */

struct _BerestaAttachmentPresenter {
	GObject parent_instance;
	BerestaLibrary *library;
	GtkTextView *view; // weak: the editor owns both
};

G_DEFINE_FINAL_TYPE(BerestaAttachmentPresenter, beresta_attachment_presenter, G_TYPE_OBJECT)

enum { PROP_0, PROP_INSERTING, N_PROPS };
static GParamSpec *props[N_PROPS];
enum { SIGNAL_NOTE_CHANGED, N_SIGNALS };
static guint signals[N_SIGNALS];

static void beresta_attachment_presenter_get_property(GObject *obj, guint id, GValue *value, GParamSpec *pspec) {
	switch (id) {
	case PROP_INSERTING:
		g_value_set_boolean(value, FALSE);
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
	}
}

static void beresta_attachment_presenter_dispose(GObject *obj) {
	BerestaAttachmentPresenter *self = BERESTA_ATTACHMENT_PRESENTER(obj);
	g_clear_object(&self->library);
	G_OBJECT_CLASS(beresta_attachment_presenter_parent_class)->dispose(obj);
}

static void beresta_attachment_presenter_class_init(BerestaAttachmentPresenterClass *klass) {
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	object_class->dispose	   = beresta_attachment_presenter_dispose;
	object_class->get_property = beresta_attachment_presenter_get_property;
	props[PROP_INSERTING]	   = g_param_spec_boolean("inserting", NULL, NULL, FALSE, G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
	g_object_class_install_properties(object_class, N_PROPS, props);
	signals[SIGNAL_NOTE_CHANGED] =
			g_signal_new("note-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void beresta_attachment_presenter_init(BerestaAttachmentPresenter *self) {}

BerestaAttachmentPresenter *beresta_attachment_presenter_new(BerestaLibrary *library, GtkTextView *view) {
	BerestaAttachmentPresenter *self = g_object_new(BERESTA_TYPE_ATTACHMENT_PRESENTER, NULL);
	self->library					 = g_object_ref(library);
	self->view						 = view;
	return self;
}

void beresta_attachment_presenter_set_editor(BerestaAttachmentPresenter *self, brs_editor_t *editor, gboolean editable) {}

void beresta_attachment_presenter_update(BerestaAttachmentPresenter *self, const struct brs_attachment_ref_t *refs, size_t n) {}

gboolean beresta_attachment_presenter_range_at(BerestaAttachmentPresenter *self, int offset, int *start, int *end) { return FALSE; }

gboolean beresta_attachment_presenter_can_paste(BerestaAttachmentPresenter *self, GdkContentFormats *formats) { return FALSE; }

void beresta_attachment_presenter_paste(BerestaAttachmentPresenter *self, GdkClipboard *clipboard, int offset) {}

void beresta_attachment_presenter_choose_files(BerestaAttachmentPresenter *self, int offset) {}

gboolean beresta_attachment_presenter_get_inserting(BerestaAttachmentPresenter *self) { return FALSE; }

void beresta_attachments_remove_temporary_copies(void) {}
