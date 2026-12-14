#!/bin/sh
set -eu
cd "$(dirname "$0")"
container=${HOMESIM_DB_CONTAINER:-homesim-postgres}
volume=${HOMESIM_DB_VOLUME:-homesim_pgdata}
port=${HOMESIM_DB_PORT:-55432}
case "${1:-}" in
  start)
    if docker inspect "$container" >/dev/null 2>&1; then
      docker start "$container" >/dev/null
    else
      docker run -d --name "$container" \
        -e POSTGRES_DB=homesim -e POSTGRES_USER=homesim -e POSTGRES_PASSWORD=homesim \
        -p "127.0.0.1:$port:5432" -v "$volume:/var/lib/postgresql/data" \
        -v "$(pwd)/sql/schema.sql:/docker-entrypoint-initdb.d/01-schema.sql:ro" \
        postgres:16 >/dev/null
    fi
    attempt=0
    until docker exec "$container" pg_isready -h 127.0.0.1 -U homesim -d homesim >/dev/null 2>&1 &&
          [ "$(docker exec "$container" psql -U homesim -d homesim -Atqc "SELECT count(*) FROM pg_trigger WHERE tgname = 'device_state_accounting' AND NOT tgisinternal" 2>/dev/null || :)" = 1 ]; do
      attempt=$((attempt + 1))
      if [ "$attempt" -ge 60 ]; then
        printf 'PostgreSQL chua san sang hoac schema chua duoc khoi tao.\n' >&2
        docker logs --tail 20 "$container" >&2
        exit 1
      fi
      sleep 1
    done
    printf 'PostgreSQL san sang tai 127.0.0.1:%s.\n' "$port"
    ;;
  stop)
    docker stop "$container" >/dev/null
    printf 'Da dung PostgreSQL. Du lieu van duoc luu trong Docker volume %s.\n' "$volume"
    ;;
  *)
    printf 'Cach dung: %s start|stop\n' "$0" >&2
    exit 1
    ;;
esac
