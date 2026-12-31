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
 * The network ones use libcurl and exist only with BRS_TRANSPORT_CURL: without it their
 * constructors (and brs_transport_open of their URIs) return BRS_ERR_STATE.
 *
 * The same semantics on every storage:
 * - Paths are those of req.h: segments of [a-z0-9._-] separated by '/', none empty, starting
 *   with '.' or holding "..", no leading '/', at most 512 bytes; anything else is
 *   BRS_ERR_INVALID. Files whose
 *   names break these rules (temporary files, .DS_Store, foreign objects) are left out of LIST.
 * - LIST of a missing directory is 200 with no entries (S3 has no directories); entries are
 *   sorted by name (bytewise); directories have size 0 and no ETag. On dir and WebDAV an
 *   emptied directory may still be listed.
 * - ETags are opaque and reported without the quotes of HTTP; if_none_match takes them back
 *   in that form. The dir storage makes them from the mtime (ns), size and inode of the file.
 * - NOTIFY, as req.h has it: path "" (or NULL), body the JSON {"from":"<tag>"} (1 to 1024
 *   bytes), which the relay gets as it is. The other storages answer 204 at once.
 * - Failures: 401/403 are status 0 + BRS_ERR_AUTH; connection errors, timeouts and 5xx are
 *   status 0 + BRS_ERR_NET (idempotent requests are retried once first); other unexpected
 *   statuses are BRS_ERR_NET; 413 (a body over the storage's limit, 100 MB on the relay) is
 *   BRS_ERR_RANGE; local file errors (body_path, save_path, dir) BRS_ERR_IO.
 * - GET with save_path writes the file only on 200; after any other outcome (304, 404, an
 *   error) the file does not exist.
 * - Limits, as the storage is not trusted: a GET body over max_len (if set) is status 0 +
 *   BRS_ERR_RANGE, found from the size or Content-Length before reading where possible. A LIST
 *   is BRS_ERR_RANGE past BRS_LIST_ENTRIES_MAX (100000) entries, past max_len bytes of the
 *   listing (all pages; dir counts a name and 64 bytes an entry) or a page over 8 MiB (64 MiB
 *   for a PROPFIND), or past 1000 pages. A network request (all its calls) ends with
 *   BRS_ERR_NET after 10 minutes and a second per 64 KiB of its body (PUT) or max_len (GET),
 *   and when no byte moved for 30 s.
 * - dir follows no symlink below its root: one anywhere in a path is status 0 +
 *   BRS_ERR_INVALID, as is a FIFO, socket or device where an object is; LIST leaves them out.
 *
 * A transport is used by one thread at a time; brs_transport_listen() may run in another
 * thread alongside, as it has its own connection.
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

// WebDAV and the relay send their credentials with every request (Basic, Bearer): over http
// only to a loopback host (localhost, 127.0.0.0/8, [::1]) unless insecure says so (a trusted
// LAN); any other http URL is BRS_ERR_INVALID. S3 signs instead (the secret never travels)
struct brs_webdav_cfg_t {
	const char *url; // the root directory, https://host/remote.php/dav/files/user/Beresta
	const char *user;
	const char *password;
	bool insecure; // allow http to any host
};

struct brs_relay_cfg_t {
	const char *url;	// https://beresta.<account>.workers.dev
	const char *secret; // the bearer token of the Worker
	bool insecure;		// allow http to any host
};

// the root directory is created if it is missing (its parent must exist)
int brs_transport_dir(brs_transport_t **t, const char *root);
int brs_transport_s3(brs_transport_t **t, const struct brs_s3_cfg_t *cfg);
int brs_transport_webdav(brs_transport_t **t, const struct brs_webdav_cfg_t *cfg);
int brs_transport_relay(brs_transport_t **t, const struct brs_relay_cfg_t *cfg);
// a storage from a URI:
//   dir:/path (or dir:relative/path, dir:///path)
//   s3://bucket/prefix?endpoint=https://...&region=auto&style=path|virtual
//     (no endpoint: AWS, https://s3.<region>.amazonaws.com with virtual hosts; region us-east-1)
//   webdav://host[:port]/path (http), webdavs://... (https)
//   relay://host[:port] (http), relays://host (https)
//   (http only to a loopback host, or with ?insecure=1: see brs_webdav_cfg_t)
// credentials may be the user:password of the URI (percent-encoded; access_key:secret_key for
// s3, the password or the whole user part as the relay secret); those not in the URI come from
// the environment (BERESTA_S3_ACCESS_KEY, BERESTA_S3_SECRET_KEY, BERESTA_WEBDAV_USER,
// BERESTA_WEBDAV_PASSWORD, BERESTA_RELAY_SECRET)
int brs_transport_open(brs_transport_t **t, const char *uri);
void brs_transport_free(brs_transport_t *t);

// perform one request; *resp is always filled and stays valid until the next call on t.
// Returns BRS_OK when the storage answered (the status is in resp), else the error that is also
// in resp->err (with status 0)
int brs_transport_exec(brs_transport_t *t, const struct brs_req_t *req, struct brs_resp_t *resp);
// who performs the requests of t in another thread is going away: a request in flight on a
// network storage fails with BRS_ERR_NET within about a second once *stop is non-zero, instead
// of running to its timeouts. Set while no request runs; NULL: no stop again
void brs_transport_set_stop(brs_transport_t *t, volatile int *stop);
// run one sync round to the end: brs_sync_begin, then take requests until BRS_ERR_BUSY or
// BRS_DONE, perform and complete each, repeat. Returns brs_sync_result() of the round, or the
// error that ended it
int brs_transport_sync(brs_transport_t *t, brs_sync_t *s, unsigned flags);

// the realtime listener of a relay: blocks, keeps a WebSocket to the relay and calls
// on_poke(arg, from) for every poke (from is the tag of the device that wrote; ignore your
// own), and on_poke(arg, NULL) after every (re)connect, as pokes may have been missed while
// disconnected. Sends "ping" every 30 s; a connection that fails or answers no "pong" within
// 10 s is made again after a backoff (1 s doubling up to 60 s).
// Returns BRS_OK once *stop is non-zero (checked about twice a second), the non-zero value
// on_poke returned, BRS_ERR_AUTH if the relay rejects the secret, or BRS_ERR_STATE if t is not
// a relay or libcurl has no WebSocket support (it needs curl >= 7.86 built with ws)
int brs_transport_listen(brs_transport_t *t, int (*on_poke)(void *arg, const char *from), void *arg, volatile int *stop);

#endif // BRS_TRANSPORT_TRANSPORT_H
