#!/bin/sh
# Tests the broker through Tailscale Funnel: MQTT over TLS on port 8443, routed
# over the public internet. Run on the host.
# Usage: ./test-funnel.sh <funnel-hostname>   e.g. pi5-lab00.<tailnet>.ts.net
set -u
cd "$(dirname "$0")"
. ./credentials.env

HOST=${1:?usage: $0 <funnel-hostname>}
PORT=8443
TOPIC=capsule-dispenser/v1/test-dispenser/events

# Inside the tailnet the hostname resolves to the Tailscale address, which skips
# Funnel. Ask public DNS for the Funnel ingress address and pin the name to it.
IP=$(curl -s "https://dns.google/resolve?name=$HOST&type=A" |
    grep -o '"data":"[0-9.]*"' | head -1 | cut -d'"' -f4)
if [ -z "$IP" ]; then
    echo "FAIL  $HOST has no public address; is Funnel on?"
    exit 1
fi
echo "Funnel ingress for $HOST: $IP"

client() { # client <mosquitto_pub|mosquitto_sub> <args...>
    tool=$1; shift
    docker run --rm --add-host "$HOST:$IP" eclipse-mosquitto:2 \
        "$tool" -h "$HOST" -p "$PORT" --tls-use-os-certs "$@"
}

failures=0
check() { # check <description> <expected> <actual>
    if [ "$2" = "$3" ]; then
        echo "PASS  $1"
    else
        echo "FAIL  $1"
        echo "      expected: $2"
        echo "      actual:   $3"
        failures=$((failures + 1))
    fi
}

out=$(mktemp)
client mosquitto_sub -u server -P "$SERVER_PASSWORD" -q 1 -W 15 -C 1 -t "$TOPIC" > "$out" 2>&1 &
sleep 6
client mosquitto_pub -u main-controller -P "$MAIN_CONTROLLER_PASSWORD" -q 1 -t "$TOPIC" -m funnel-check
check "publish over TLS through Funnel accepted" "0" "$?"
wait
check "message delivered to server through Funnel" "funnel-check" "$(cat "$out")"
rm -f "$out"

client mosquitto_pub -t "$TOPIC" -m x >/dev/null 2>&1
check "anonymous client rejected through Funnel" "5" "$?"

echo
if [ "$failures" -eq 0 ]; then
    echo "All checks passed."
else
    echo "$failures check(s) failed."
    exit 1
fi
