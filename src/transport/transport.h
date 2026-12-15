#ifndef BRS_TRANSPORT_TRANSPORT_H
#define BRS_TRANSPORT_TRANSPORT_H

#include "sync/req.h"
#include "sync/sync.h"


/* =========================================================
 * storages for the desktop (Linux, the CLI): perform brs_req_t synchronously
 *
 * dir: a local directory (tests, or a folder synced by Syncthing / Dropbox / iCloud Drive).
 * s3: any S3-compatible storage (Cloudflare R2, Backblaze B2, MinIO, AWS) with SigV4 signing.
 * webdav: Nextcloud, Synology, Koofr and others.
 * relay: the Beresta relay Worker (relay/, docs/relay.md): storage and realtime with one secret.
 * The network ones use libcurl and exist only with BRS_TRANSPORT_CURL.
 * ========================================================= */

typedef struct brs_transport_t brs_transport_t;

struct brs_s3_cfg_t {
	const char *endpoint; // https://<account>.r2.cloudflarestorage.com
	const char *region;	  // "auto" for R2
	const char *bucket;
	const char *prefix; // "" or a path inside the bucket, without leading or trailing '/'
	const char *access_key;
	const char *secret_key;
	bool virtual_host; // bucket.endpoint instead of endpoint/bucket
};

struct brs_webdav_cfg_t {
	const char *url; // the root directory, https://host/remote.php/dav/files/user/Beresta
	const char *user;
	const char *password;
};

struct brs_relay_cfg_t {
	const char *url;	// https://beresta.<account>.workers.dev
	const char *secret; // the bearer token of the Worker
};

int brs_transport_dir(brs_transport_t **t, const char *root);
int brs_transport_s3(brs_transport_t **t, const struct brs_s3_cfg_t *cfg);
int brs_transport_webdav(brs_transport_t **t, const struct brs_webdav_cfg_t *cfg);
int brs_transport_relay(brs_transport_t **t, const struct brs_relay_cfg_t *cfg);
// a storage from a URI: dir:/path, s3://bucket/prefix?endpoint=...&region=..., webdav(s)://host/path,
// relay(s)://host; credentials not in the URI come from the environment (BERESTA_S3_ACCESS_KEY,
// BERESTA_S3_SECRET_KEY, BERESTA_WEBDAV_USER, BERESTA_WEBDAV_PASSWORD, BERESTA_RELAY_SECRET)
int brs_transport_open(brs_transport_t **t, const char *uri);
void brs_transport_free(brs_transport_t *t);

// perform one request; *resp stays valid until the next call on t
int brs_transport_exec(brs_transport_t *t, const struct brs_req_t *req, struct brs_resp_t *resp);
// run one sync round to the end (brs_sync_begin, then next / exec / complete)
int brs_transport_sync(brs_transport_t *t, brs_sync_t *s, unsigned flags);

#endif // BRS_TRANSPORT_TRANSPORT_H
