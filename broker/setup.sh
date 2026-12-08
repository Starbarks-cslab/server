#!/bin/sh
# Creates the broker users with random passwords, then starts the broker.
# Run once on the host. Run again with --rotate to replace all passwords.
set -eu
cd "$(dirname "$0")"

IMAGE=eclipse-mosquitto:2
USERS="server main-controller module-controller"
CREDS=credentials.env
SERVER_ENV=server.env

if [ -f "$CREDS" ] && [ "${1:-}" != "--rotate" ]; then
    echo "$CREDS already exists; keeping the current passwords (use --rotate to replace them)."
else
    umask 077
    : > "$CREDS"
    for user in $USERS; do
        pass=$(head -c 18 /dev/urandom | base64 | tr '+/' '-_')
        var=$(echo "$user" | tr 'a-z-' 'A-Z_')_PASSWORD
        echo "$var=$pass" >> "$CREDS"
    done

    # Hash the passwords into config/passwd, owned by the container's user.
    docker run --rm -i -v "$PWD/config:/mosquitto/config" "$IMAGE" sh -c '
        umask 077
        rm -f /mosquitto/config/passwd
        touch /mosquitto/config/passwd
        while IFS="=" read -r var pass; do
            user=$(echo "${var%_PASSWORD}" | tr "A-Z_" "a-z-")
            mosquitto_passwd -b /mosquitto/config/passwd "$user" "$pass"
        done
        chown mosquitto:mosquitto /mosquitto/config/passwd /mosquitto/config/acl
        chmod 0600 /mosquitto/config/passwd /mosquitto/config/acl
    ' < "$CREDS"
    echo "Passwords written to $PWD/$CREDS"
fi

# The server's own password, as the variable it reads at startup; loaded by
# dispenser-server.service.
(umask 077; sed -n 's/^SERVER_PASSWORD=/MQTT_PASSWORD=/p' "$CREDS" > "$SERVER_ENV")

docker compose up -d --force-recreate
docker compose ps
