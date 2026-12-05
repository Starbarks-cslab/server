# Authentication server

## Context

A REST server to perform operations on users and keep capsule dispenser device states updated.

## Build

```sh
cmake -B build -DBUILD_TESTING=ON
# cmake -G Ninja -B build -DBUILD_TESTING=ON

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
