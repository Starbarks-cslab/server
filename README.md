# Authentication server

```sh
cmake -B build -DBUILD_TESTING=ON
# cmake -G Ninja -B build -DBUILD_TESTING=ON

cmake --build build -j2
ctest --test-dir build --output-on-failure
./build/bin/auth_server --config auth_server.ini
```