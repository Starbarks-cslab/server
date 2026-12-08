# MQTT broker

The primary MQTT broker of the Capsule Dispenser system: Mosquitto 2, running in
Docker on the server (Raspberry Pi 5, `pi5-lab00`). The controllers publish to it and
the server subscribes. The topic contract is defined in
`docs/02_model/CapsuleDispenser.protocol`.

## Files

| File | Purpose |
| --- | --- |
| `docker-compose.yml` | Runs `eclipse-mosquitto:2` as the `mosquitto` container |
| `config/mosquitto.conf` | Listener, authentication and persistence settings |
| `config/acl` | Which identity may publish or subscribe on which topic |
| `setup.sh` | Generates the passwords and starts the broker |
| `test.sh` | Smoke test of the topics, the ACL and authentication |
| `test-funnel.sh` | Test of the public path through Tailscale Funnel |

`setup.sh` also creates three files that are not in git: `credentials.env` (the
plain-text passwords, readable by root only), `config/passwd` (their hashes, read
by Mosquitto) and `server.env` (the server's password as `MQTT_PASSWORD`, readable by
root only and loaded by the server's systemd unit).

## Connection

The broker is reachable in two ways:

| Path | Host | Port | Transport |
| --- | --- | --- | --- |
| Public, through Tailscale Funnel | `pi5-lab00.tail2247b2.ts.net` | 8443 | MQTT over TLS |
| Tailnet or the Pi's LAN | `pi5-lab00` (`100.85.168.92`) or the LAN address | 1883 | MQTT over plain TCP |

Every client must authenticate with a username and password on both paths. Retained
messages and QoS 1 sessions are kept in the `mosquitto-data` volume.

The controllers use the public path, as the protocol contract specifies. Funnel
terminates TLS with a Let's Encrypt certificate for the hostname and forwards the
connection to port 1883, so a client needs the public root certificates (ISRG Root
X1/X2) to verify the server, and no client certificate.

Port 1883 is not encrypted. Inside the tailnet, Tailscale encrypts the traffic; on the
LAN it travels in clear text.

## Tailscale Funnel

Funnel is enabled on the Pi with:

```sh
tailscale funnel --bg --tls-terminated-tcp 8443 tcp://localhost:1883
```

The setting is stored by Tailscale and survives a reboot. `tailscale funnel status`
shows it, and `tailscale funnel --tls-terminated-tcp=8443 off` removes it. Funnel
accepts only ports 443, 8443 and 10000; 443 is left free for the server's HTTPS API.

With Funnel on, anyone on the internet can open a connection to the broker, so the
passwords are its only protection.

## Identities and topics

There is one identity per protocol participant. A publish outside these rules is
dropped silently by the broker, which is how MQTT 3.1.1 handles a denied publish.

| Username | Participant | Access | Topics |
| --- | --- | --- | --- |
| `main-controller` | Main (ESP32-S3) | publish | `capsule-dispenser/v1/{dispenserId}/main/status`, `capsule-dispenser/v1/{dispenserId}/events` |
| `module-controller` | Module (ESP32-C3) | publish | `capsule-dispenser/v1/{dispenserId}/modules/{moduleId}/status` |
| `server` | Server | subscribe | `capsule-dispenser/v1/#`, `$SYS/#` |
| `server` | Server | publish | `capsule-dispenser/v1/server/#` (status, heartbeat, device changes) |

| Topic | QoS | Retain |
| --- | --- | --- |
| `.../main/status` | 1 | yes |
| `.../modules/{moduleId}/status` | 1 | yes |
| `.../events` | 1 | no |

QoS and retain are chosen by the publisher on each message; the broker does not
enforce them.

## Deploy

The broker lives in `/srv/dispenser/broker` on the Pi. From the `server` repository:

```sh
scp -r broker root@pi5-lab00:/srv/dispenser/
ssh root@pi5-lab00 /srv/dispenser/broker/setup.sh
```

`setup.sh` generates a random password per identity on the first run and keeps them
on later runs. The passwords are in `/srv/dispenser/broker/credentials.env`:

```sh
ssh root@pi5-lab00 cat /srv/dispenser/broker/credentials.env
```

To replace all passwords, run `./setup.sh --rotate`; every client then needs its new
password. After editing `config/mosquitto.conf` or `config/acl`, copy the file again
and run `docker compose restart` in the broker folder.

The container restarts with Docker (`restart: unless-stopped`), and Docker starts at
boot, so the broker comes back after a reboot of the Pi.

## Test

```sh
ssh root@pi5-lab00 /srv/dispenser/broker/test.sh
```

The test publishes the example payloads of the protocol contract under the
`test-dispenser` ID and removes its retained messages at the end. It checks that:

- the server receives `mainStatus`, `moduleStatus` and `operationEvent`;
- a controller publishing on a topic it does not own is ignored;
- a late subscriber receives the two retained statuses but not the event;
- a controller cannot subscribe;
- an anonymous client and a wrong password are rejected.

A second test covers the public path:

```sh
ssh root@pi5-lab00 /srv/dispenser/broker/test-funnel.sh pi5-lab00.tail2247b2.ts.net
```

It looks up the Funnel address in public DNS, because inside the tailnet the hostname
resolves to the Tailscale address and would skip Funnel. It then publishes and
subscribes with MQTT over TLS on port 8443 and checks that an anonymous client is
rejected.

To watch the traffic by hand, on the Pi:

```sh
cd /srv/dispenser/broker && . ./credentials.env
docker exec mosquitto mosquitto_sub -u server -P "$SERVER_PASSWORD" -v -t 'capsule-dispenser/v1/#'
```

Broker logs: `docker logs -f mosquitto`.

## Not done yet

- **EMQX fallback and bridge.** Not configured; the report plans to remove the
  fallback.
- **Per-device identities.** All main controllers share one username, and so do all
  modules, so the broker cannot check that the `dispenserId` in a topic belongs to
  the publisher.
