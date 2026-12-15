#!/usr/bin/env bash
# Deploys the Beresta relay (worker.js, docs/relay.md) through the Cloudflare API, without
# wrangler: the script with its bindings (the R2 bucket, the Durable Object Hub, PREFIX), the
# Durable Object migration the first time, the secret RELAY_SECRET, and then either the custom
# domain DOMAIN or, without one, the workers.dev URL. Safe to run again and again: the code is
# uploaded anew, the migration is applied once, the secret is set only when the Worker has none.
#
#   ./deploy.sh            deploy
#   ./deploy.sh --secret   deploy and set RELAY_SECRET again from SECRET_FILE (after changing it)
#
# Once, by hand (README.md): the R2 bucket BUCKET, an API token, the settings below in deploy.env.
# The secret never leaves SECRET_FILE except for the API call that sets it: it is not printed and
# not put on a command line. If SECRET_FILE does not exist when the secret is to be set, a random
# one is written there first.
set -euo pipefail

cd "$(dirname "$0")"
# Settings: in deploy.env next to this script (not in git), or in the environment
if [ -f deploy.env ]; then . ./deploy.env; fi
ACCOUNT=${ACCOUNT:-}                    # the account ID (dashboard: Workers & Pages, Account details)
SCRIPT=${SCRIPT:-beresta-relay}         # the Worker's name
BUCKET=${BUCKET:-beresta}               # the R2 bucket
JURISDICTION=${JURISDICTION:-}          # "eu" if the bucket was made with that jurisdiction
PREFIX=${PREFIX-relay/}                 # the objects' key prefix in the bucket: "" or ending in '/'
DOMAIN=${DOMAIN:-}                      # a custom domain, e.g. beresta.example.com; empty: workers.dev
ZONE=${ZONE:-}                          # the zone ID of DOMAIN's site (only with DOMAIN)
SECRET_FILE=${SECRET_FILE:-$HOME/.config/beresta/relay-secret}
TOKEN=${CLOUDFLARE_API_TOKEN:-$(tr -d '\n' <~/.config/cloudflare/token)}
COMPAT_DATE=2026-12-01

SET_SECRET=0
case ${1:-} in
"") ;;
--secret) SET_SECRET=1 ;;
*) echo "usage: $0 [--secret]" >&2; exit 2 ;;
esac
[ -n "$ACCOUNT" ] || { echo "deploy.sh: set ACCOUNT (in deploy.env)" >&2; exit 1; }
[ -z "$DOMAIN" ] || [ -n "$ZONE" ] || { echo "deploy.sh: DOMAIN needs ZONE" >&2; exit 1; }
[[ $PREFIX == "" || $PREFIX =~ ^[a-z0-9._-]+(/[a-z0-9._-]+)*/$ ]] || { echo "deploy.sh: bad PREFIX" >&2; exit 1; }
API=https://api.cloudflare.com/client/v4/accounts/$ACCOUNT

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
# the token goes to curl in a file, not on its command line
printf 'Authorization: Bearer %s\n' "$TOKEN" >"$TMP/auth"

# A call of the API; stops on any error the API reports, prints the result
api() {
	local out
	out=$(curl -sS -H @"$TMP/auth" "$@")
	jq -e .success >/dev/null <<<"$out" || { jq -c .errors <<<"$out" >&2; return 1; }
	jq -c '.result | if type == "object" then del(.script) else . end' <<<"$out"
}

# The Durable Object class needs its migration (SQLite-backed, as the Free plan allows) exactly once:
# the Worker remembers the tag of the last one applied
tag=$(api "$API/workers/scripts" | jq -r --arg s "$SCRIPT" '.[] | select(.id == $s) | .migration_tag // empty')
case $tag in
"") migrations='{"new_tag": "v1", "steps": [{"new_sqlite_classes": ["Hub"]}]}' first=" with the Durable Object migration" ;;
v1) migrations=null first="" ;;
*) echo "deploy.sh: $SCRIPT has the migration tag $tag, not v1: is it another Worker?" >&2; exit 1 ;;
esac

# keep_bindings: an upload replaces the bindings, and RELAY_SECRET is not among these
jq -n --arg date "$COMPAT_DATE" --arg bucket "$BUCKET" --arg jur "$JURISDICTION" --arg prefix "$PREFIX" \
	--argjson migrations "$migrations" '{
	main_module: "worker.js",
	compatibility_date: $date,
	bindings: [
		({type: "r2_bucket", name: "BUCKET", bucket_name: $bucket} + (if $jur != "" then {jurisdiction: $jur} else {} end)),
		{type: "durable_object_namespace", name: "HUB", class_name: "Hub"},
		{type: "plain_text", name: "PREFIX", text: $prefix}
	],
	keep_bindings: ["secret_text"]
} + (if $migrations != null then {migrations: $migrations} else {} end)' >"$TMP/metadata.json"

echo "deploy.sh: uploading $SCRIPT$first" >&2
api -X PUT "$API/workers/scripts/$SCRIPT" \
	-F "metadata=@$TMP/metadata.json;type=application/json" \
	-F "worker.js=@worker.js;type=application/javascript+module" | jq -c '{id, modified_on, migration_tag}'

# The secret: only when the Worker has none, or when asked
have=$(api "$API/workers/scripts/$SCRIPT/secrets" | jq '[.[] | select(.name == "RELAY_SECRET")] | length')
if [ "$have" = 0 ] || [ "$SET_SECRET" = 1 ]; then
	if [ ! -s "$SECRET_FILE" ]; then
		mkdir -p "$(dirname "$SECRET_FILE")"
		(umask 077 && openssl rand -base64 32 | tr '+/' '-_' | tr -d '=\n' >"$SECRET_FILE")
		echo "deploy.sh: a new secret in $SECRET_FILE" >&2
	fi
	jq -n --rawfile s "$SECRET_FILE" '{name: "RELAY_SECRET", type: "secret_text", text: ($s | sub("\\s+$"; ""))}' \
		>"$TMP/secret.json"
	jq -e '.text | length >= 16 and (test("\\s") | not)' "$TMP/secret.json" >/dev/null ||
		{ echo "deploy.sh: the secret in $SECRET_FILE is shorter than 16 characters or has spaces" >&2; exit 1; }
	api -X PUT "$API/workers/scripts/$SCRIPT/secrets" -H 'Content-Type: application/json' \
		--data @"$TMP/secret.json" >/dev/null
	echo "deploy.sh: RELAY_SECRET set from $SECRET_FILE" >&2
else
	echo "deploy.sh: RELAY_SECRET is set already (--secret sets it again from $SECRET_FILE)" >&2
fi

if [ -n "$DOMAIN" ]; then
	# Only through the custom domain: no workers.dev URL, no preview URLs. An account without a
	# workers.dev subdomain refuses this, harmlessly
	api -X POST "$API/workers/scripts/$SCRIPT/subdomain" -H 'Content-Type: application/json' \
		--data '{"enabled": false, "previews_enabled": false}' >/dev/null 2>&1 || true
	echo "deploy.sh: custom domain $DOMAIN" >&2
	api -X PUT "$API/workers/domains" -H 'Content-Type: application/json' \
		--data "$(jq -nc --arg h "$DOMAIN" --arg s "$SCRIPT" --arg z "$ZONE" \
			'{hostname: $h, service: $s, zone_id: $z, environment: "production"}')" | jq -c '{hostname, service}'
	host=$DOMAIN
else
	sub=$(api "$API/workers/subdomain" | jq -r .subdomain) ||
		{ echo "deploy.sh: the account has no workers.dev subdomain: open Workers & Pages in the dashboard once, or set DOMAIN" >&2; exit 1; }
	api -X POST "$API/workers/scripts/$SCRIPT/subdomain" -H 'Content-Type: application/json' \
		--data '{"enabled": true, "previews_enabled": false}' >/dev/null
	host=$SCRIPT.$sub.workers.dev
fi
echo "deploy.sh: done. Beresta: relays://$host with BERESTA_RELAY_SECRET from $SECRET_FILE" >&2
