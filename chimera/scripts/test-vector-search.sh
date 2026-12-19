#!/usr/bin/env bash
# Run against a development server started with --no-auth.
#   test-vector-search.sh --server 10.11|11.8 [--benchmark] [--reference MONGODB_URI]
# The optional reference needs MongoDB with mongot. Both use disposable databases.
source "$(dirname "${BASH_SOURCE[0]}")/_common.sh"
chimera_parse_server "$@"
chimera_require_running
python=${CHIMERA_AUTH_PYTHON:-python3}
"$python" -c 'import pymongo' || die 'install chimera/tests/auth/requirements.txt into a venv and set CHIMERA_AUTH_PYTHON'
note "exact vector search on $SERVER_VERSION"
"$python" "$CHIMERA_DIR/tests/vector_search/integration.py" \
  --port "$MONGO_PORT" --client "$MARIADB" --socket "$SOCKET" --pid "$(cat "$PIDFILE")" \
  "${CHIMERA_ARGS[@]+"${CHIMERA_ARGS[@]}"}"
note "exact vector search passed on $SERVER_VERSION"
