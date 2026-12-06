# Authentication server

## Context

A REST server to perform operations on users and keep capsule dispenser device states updated.

## Build

```sh
cmake -B build -DBUILD_TESTING=ON -DFETCHCONTENT_SOURCE_DIR_DISPENSER_COMMON="$(pwd)/../common"
#cmake -G Ninja -B build -DBUILD_TESTING=ON -DFETCHCONTENT_SOURCE_DIR_DISPENSER_COMMON="$(pwd)/../common"

cmake --build build -j2
ctest --test-dir build --output-on-failure
```

## Running

```sh
./build/bin/auth_server --config auth_server.ini
```

Open `http://localhost:18080/docs` for swagger API documentation

## Authorization

Clients must include the `X-Card-Identifier` header in their requests to grant access according to the user's permissions

## Tools

### Fake Device Tool

The Fake Device Tool simulates a capsule dispenser device for testing purposes. It can either publish the device state once or open a Tkinter-based UI to interact with the device.

```sh
/usr/bin/python3 -m tools.fakedevice.fake_device
```