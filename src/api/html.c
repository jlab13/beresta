#include <beresta/beresta.h>

#include "md/html.h"


/* =========================================================
 * HTML -> Markdown (brs_md_from_html): src/md/html.c behind the public types
 * ========================================================= */

struct image_ctx {
	brs_html_image_cb cb;
	void *arg;
};

static int image_thunk(void *arg, const struct brs_md_html_image_t *im) {
	const struct image_ctx *x		  = arg;
	const struct brs_html_image_t pub = {.mime = im->mime, .data = im->data, .len = im->len, .placeholder = im->placeholder};
	return x->cb(x->arg, &pub);
}

int brs_md_from_html(const char *html, size_t len, unsigned flags, brs_html_image_cb images, void *arg,
		void (*cb)(void *arg, const char *md, size_t md_len), void *out_arg) {
	if (flags & ~BRS_HTML_PLAIN)
		return BRS_ERR_INVALID;
	struct image_ctx x = {images, arg};
	brs_buf_t out	   = BRS_BUF_INIT;
	const int rc	   = brs_md_html(html, len, (flags & BRS_HTML_PLAIN) ? BRS_MD_HTML_PLAIN : 0, images ? image_thunk : NULL, &x, &out);
	if (rc == BRS_OK || (rc == BRS_DONE && (flags & BRS_HTML_PLAIN)))
		cb(out_arg, out.len ? (const char *)out.data : "", out.len);
	brs_buf_free(&out);
	return rc;
}
