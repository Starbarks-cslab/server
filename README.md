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

## Authorization

Admin and user operations use the `X-Card-Identifier` header. 
Machine status updates and events require the registered device's `X-Device-Key`

## Tools

### Fake Device Tool

The Fake Device Tool simulates a capsule dispenser device for testing purposes. It can either publish the device state once or open a Tkinter-based UI to interact with the device.

```sh
/usr/bin/python3 -m tools.fakedevice.fake_device
```

## Managed Raspberry Pi

See [deployment](deployment/README.md) for the shared Pi installation, release
versions, private dashboard and service controls. The optional `[server]`
`bind_address` defaults to `0.0.0.0`; the managed API uses `127.0.0.1`.