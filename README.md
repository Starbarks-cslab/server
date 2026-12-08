# Authentication server

## Context

A REST server to perform operations on users and keep capsule dispenser device states updated.

## Build

Requires CMake 3.24 or newer. Mosquitto is built from its submodule; its CMake configuration requires the cJSON and OpenSSL development packages.

```sh
git submodule update --init --recursive
sudo apt install libcjson-dev libssl-dev
```

```sh
cmake -S . -B build -DBUILD_TESTING=ON -DFETCHCONTENT_SOURCE_DIR_DISPENSER_COMMON="$(realpath ../common)"

cmake --build build -j2
ctest --test-dir build --output-on-failure
```

## Running

```sh
./build/bin/auth_server --config auth_server.ini
```

Open `http://localhost:18080/docs` for swagger API documentation

## MQTT

With `[mqtt] enabled = true` the server publishes its status, a heartbeat and device changes under `capsule-dispenser/v1/server/`.

For a broker that requires authentication, set `username` under `[mqtt]` and pass the password in the `MQTT_PASSWORD` environment variable. The password is never read from the INI file, and the server refuses to start if a username is set without it.

```sh
MQTT_PASSWORD=... ./build/bin/auth_server --config auth_server.ini
```

## Deployment on the Raspberry Pi

`deploy/` holds the settings and the systemd unit for the server in `/srv/dispenser/server`. The unit reads `MQTT_PASSWORD` from `/srv/dispenser/broker/server.env`, which the broker's `setup.sh` writes.

```sh
sudo cp deploy/dispenser-server.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now dispenser-server
journalctl -u dispenser-server -f
```

The database and logs are kept in `/var/lib/dispenser-server`.

## Authorization

Clients must include the `X-Card-Identifier` header in their requests to grant access according to the user's permissions

## Tools

### Fake Device Tool

The Fake Device Tool simulates a capsule dispenser device for testing purposes. It can either publish the device state once or open a Tkinter-based UI to interact with the device.

```sh
/usr/bin/python3 -m tools.fakedevice.fake_device
```