#!/usr/bin/env bash
# Usage: ./make_webhook.sh https://<public-url>
# Writes webhook.json (contains the ingest token: not committed, not synced)
# and creates the Particle webhook with it.
set -euo pipefail
cd "$(dirname "$0")"
URL="${1:?public https URL of the ingest API}"
TOKEN=$(grep '^INGEST_TOKEN=' .env | cut -d= -f2-)
touch webhook.json && { xattr -w com.dropbox.ignored 1 webhook.json 2>/dev/null || true; }
sed -e "s#__URL__#${URL%/}#" -e "s#__TOKEN__#$TOKEN#" webhook.template.json > webhook.json
chmod 600 webhook.json
../node_modules/.bin/particle webhook create webhook.json
