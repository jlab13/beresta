#include "transport/transport_int.h"


/* =========================================================
 * a build without libcurl: the network storages are not there
 * ========================================================= */

int brs_transport_s3(brs_transport_t **t, const struct brs_s3_cfg_t *cfg) {
	if (t)
		*t = NULL;
	return BRS_ERR_STATE;
}

int brs_transport_webdav(brs_transport_t **t, const struct brs_webdav_cfg_t *cfg) {
	if (t)
		*t = NULL;
	return BRS_ERR_STATE;
}

int brs_transport_relay(brs_transport_t **t, const struct brs_relay_cfg_t *cfg) {
	if (t)
		*t = NULL;
	return BRS_ERR_STATE;
}
