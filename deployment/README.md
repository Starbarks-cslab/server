# Capsule dispenser on pi5-lab00

From a team account on the Pi:

```sh
cd /srv/dispenser/managed/server/deployment
./manage status
./manage start
./manage logs
./manage stop
./manage update
```

Start and stop persist across reboots. Start checks the existing Docker
container `mosquitto`, starts it only if needed and waits for port 1883
before launching the stack. Stop never stops or removes that container.
The broker retains its own Docker restart policy. Update fast-forwards the server and
dashboard, builds and tests on the Pi, and keeps a stopped stack stopped.
Use Ctrl+C to leave the journal. Status reports installed commit IDs, local
patches, running executable paths, PIDs, boot state and the served UI release.
The browser needs Tailscale but no local development environment:

- [Dashboard](https://pi5-lab00.tail2247b2.ts.net:9443/)
- [Swagger](https://pi5-lab00.tail2247b2.ts.net:9443/docs)

| Owner | Service | Loopback port |
| --- | --- | --- |
| dispenser.target | Nginx: static dashboard, `/docs`, `/openapi.json`, `/api/`, `/health`, `/mqtt` | 18081 |
| dispenser.target | auth_server (SQLite, no bootstrap) | 18080 |
| dispenser.target | Mosquitto: local API publisher and read-only browser subscriptions | 11883, 19001 |
| Shared, start only | Existing Docker container `mosquitto` | 1883 |

The bridge forwards only server status, heartbeat and device changes to the
shared broker. It imports controller presence and each controller's peripheral report in the opposite direction.
The browser receives these topics read-only over WSS, not the shared
MQTT password. The local TCP publisher trusts processes on this Pi.
The API still requires an administrator card. Tailscale Serve, SSH, the shared
broker and existing Funnel routes are independent; stopping the API also stops
responses to controllers using those API routes.

## Controller status over MQTT

Controllers report status on `capsule-dispenser/v1/<deviceId>/main/status` and
`capsule-dispenser/v1/<deviceId>/modules/<moduleId>/status`. The bridge forwards
both to the local broker and the API applies them exactly as the realtime REST
status routes do, which remain available. On the shared broker the server
account needs read access to both topics and the controllers write access.
A main controller forwarding a reading it received from a module over BLE adds
`"via":"main"`; the module's own reading has no such field. Whichever copy
arrives first is applied and the API log names its origin.
A message that is malformed, or names a device or module that is not
registered, is logged once and dropped.

## Controller presence on the shared broker

The shared Mosquitto 2.1.4 container loads `controller-presence.c` as a plugin.
It reports authenticated `main-controller` and `module-controller` clients
independently of REST registration. The non-retained topic
`capsule-dispenser/v1/controllers/online` carries a JSON map of client IDs to
roles on connect, disconnect, persistent session offline and every five seconds.
The server account needs read access; controllers need no new permissions.
Client IDs are visible to users with access to the private WSS endpoint.

This is a separate, one-time broker administrator operation, **not** part of
`manage update`. Coordinate the disconnect with all users. From `deployment`
with the Mosquitto submodule initialized, build against the matching Alpine
image and headers (3.24 and Mosquitto 2.1.4 on this Pi):

```sh
mkdir -p local/presence
docker run --rm -v "$PWD/../external/mosquitto/include:/headers:ro" \
  -v "$PWD/controller-presence.c:/presence.c:ro" -v "$PWD/local/presence:/out" \
  alpine:3.24 sh -ec 'apk add --no-cache gcc musl-dev cjson-dev
    gcc -Wall -Wextra -Werror -O2 -fPIC -shared -I/headers /presence.c -o /out/controller-presence.so -lcjson'
```

Back up the shared broker configuration first. Install the library mode 0755
in `/srv/dispenser/broker/config/`, then add this line once to its
`mosquitto.conf`:

```text
plugin /mosquitto/config/controller-presence.so
```

Restart the shared container with `docker restart mosquitto`. Once the updated
bridge is running, verify with `mosquitto_sub -h 127.0.0.1 -p 11883 -W 12 -C 1
-t capsule-dispenser/v1/controllers/online`. An empty broker reports `{}`.
To roll back, restore the prior broker configuration and restart the container.
Recheck binary compatibility before changing the shared image.

## One-time setup

Target: Raspberry Pi OS/Debian trixie arm64 with Docker enabled at boot,
the existing `mosquitto` container, Git, CMake 3.24+, C++20,
libcjson-dev, libssl-dev, Node 20/npm, Tailscale, curl, sqlite3,
mosquitto-clients, sudo, iproute2, systemd and a `team` group. The build
extracts Debian Nginx and Mosquitto packages locally, **not** system daemons.
Run from a dedicated, trusted checkout at the path above. Review scripts
before use. On a fresh checkout run `chmod +x setup manage build smoke`.

1. Run `./setup` as a team administrator, not as root. This creates a
   dedicated non-login `dispenser-app` user, gives it the managed clone,
   enables its user manager at boot and installs a sudoers rule allowing
   `team` to run `manage` as that account only. The service account may
   inspect the named broker's state and start it via two exact sudo rules;
   it does not need Docker group membership. Treat team members as
   trusted operators. User units live under that account's
   `~/.config/systemd/user/`; rerun `./manage register` after unit changes.
   Registration does not start the stack. The system journal is external.
2. Setup registers a systemd `LoadCredential` drop-in for the dedicated
   `dispenser-app` user manager, sourcing `/srv/dispenser/broker/server.env`.
   The manager stages the credential in its private runtime directory (0600)
   because user units do not automatically inherit the manager's credentials.
   The bridge reads `MQTT_PASSWORD` at startup and writes a mode-0600 config
   in its private systemd runtime directory, removed on stop. No password is
   stored in a release. After password
   rotation, stop the managed stack and rerun setup to refresh the user
   manager's credential before restarting. Run `./manage update` to build.
3. **Coordinate cutover first.** Confirm the current API's data path and
   operator, verify controllers use Funnel rather than direct LAN port 18080,
   and arrange to stop the old service and prevent its automatic restart.
   Save a consistent final export with `sqlite3 "$OLD_DB" ".backup '$EXPORT'"`
   as the owner, with an absolute, private export path. Keep the original.
   Check `sqlite3 "$EXPORT" 'PRAGMA integrity_check'` returns `ok` and
   there is no listener on 18080. Never overwrite existing managed data.

   ```sh
   sudo test ! -e local/data/users.sqlite3 &&
     sudo install -o dispenser-app -g dispenser-app -m 600 "$EXPORT" local/data/users.sqlite3
   ```

4. Confirm tailnet grants restrict TCP 9443 to the intended team and
   `tailscale serve status` shows 9443 unused. Do **not** run Funnel on
   that port. Leave existing public device routes on 443 and 8443 alone.

   ```sh
   ./manage start
   sudo tailscale serve --bg --https=9443 http://127.0.0.1:18081
   tailscale serve status
   ```

5. Verify the private URLs, Swagger schema, administrator login, live heartbeat
   and a controller update. Check broker forwarding separately: the local
   health check does not prove that the shared broker accepted the password.
   For first-cutover recovery, stop the new target, disable only the new
   route (`sudo tailscale serve --https=9443 off`) and have the original
   operator restore the previous service with the original database.
   Reconcile any new writes before reverting.

## Releases and recovery

Ignored `local/` contains builds, dashboard sources, secrets, `data/`,
`backups/`, `releases/` and the `current` symlink. Never publish that folder.
Update stages before stopping the target, backs up SQLite before switching,
and rolls back the symlink and backup on a failed running health check.
Use a maintenance window: writes during a failed switch may be lost.
For manual recovery stop the target, retain a copy of the failed data,
point `local/current` to the previous release and use SQLite `.restore` with
its matching backup as `dispenser-app` before starting. Keep adequate free
space; old releases and backups are retained until reviewed by an operator.
`./smoke /absolute/path/to/release` tests a staged build as the release
owner using disposable data and loopback ports 29880, 29881, 29883, 29884
and 29001; it never connects to the shared broker.
