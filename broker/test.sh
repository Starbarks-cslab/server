#!/bin/sh
# Smoke test for the broker: authentication, ACL, QoS 1 delivery and retain
# behaviour on the three topics of the protocol contract. Run on the host.
set -u
cd "$(dirname "$0")"
. ./credentials.env

BASE=capsule-dispenser/v1/test-dispenser
MAIN_STATUS=$BASE/main/status
MODULE_STATUS=$BASE/modules/test-module/status
EVENTS=$BASE/events

MAIN_PAYLOAD='{"dispenserId":"test-dispenser","timestamp":"2026-12-03T10:00:00Z","connection":"primary","fault":"none"}'
MODULE_PAYLOAD='{"dispenserId":"test-dispenser","moduleId":"test-module","timestamp":"2026-12-03T10:00:00Z","flavorId":"espresso","weightGrams":120.5,"stock":12,"state":"idle","fault":"none"}'
EVENT_PAYLOAD='{"eventId":"event-001","dispenserId":"test-dispenser","moduleId":"test-module","timestamp":"2026-12-03T10:00:00Z","kind":"dispenseSucceeded","requestId":"request-001","userId":"user-1","flavorId":"espresso","quantity":1}'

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

pub() { # pub <user> <password> <mosquitto_pub args...>
    u=$1 p=$2; shift 2
    docker exec mosquitto mosquitto_pub -h localhost -u "$u" -P "$p" -q 1 "$@"
}
sub() { # sub <seconds> <topic>: prints what the server identity receives
    docker exec mosquitto mosquitto_sub -h localhost -u server -P "$SERVER_PASSWORD" \
        -q 1 -W "$1" -t "$2" -F '%r %t %p' 2>/dev/null
}
clear_retained() {
    pub main-controller "$MAIN_CONTROLLER_PASSWORD" -t "$MAIN_STATUS" -r -n
    pub module-controller "$MODULE_CONTROLLER_PASSWORD" -t "$MODULE_STATUS" -r -n
}

clear_retained

# 1. Live delivery: the server is subscribed while the controllers publish.
out=$(mktemp)
sub 4 "$BASE/#" > "$out" &
sleep 1
pub main-controller "$MAIN_CONTROLLER_PASSWORD" -t "$MAIN_STATUS" -r -m "$MAIN_PAYLOAD"
pub module-controller "$MODULE_CONTROLLER_PASSWORD" -t "$MODULE_STATUS" -r -m "$MODULE_PAYLOAD"
pub main-controller "$MAIN_CONTROLLER_PASSWORD" -t "$EVENTS" -m "$EVENT_PAYLOAD"
# ACL violations: each controller publishes on a topic it does not own.
pub main-controller "$MAIN_CONTROLLER_PASSWORD" -t "$MODULE_STATUS" -m "acl-violation"
pub module-controller "$MODULE_CONTROLLER_PASSWORD" -t "$EVENTS" -m "acl-violation"
wait
check "mainStatus delivered to server"   "0 $MAIN_STATUS $MAIN_PAYLOAD"     "$(grep -F "$MAIN_STATUS" "$out")"
check "moduleStatus delivered to server" "0 $MODULE_STATUS $MODULE_PAYLOAD" "$(grep -F "$MODULE_STATUS" "$out")"
check "operationEvent delivered to server" "0 $EVENTS $EVENT_PAYLOAD"       "$(grep -F "$EVENTS" "$out")"
check "publishes outside the ACL are dropped" "0" "$(grep -c acl-violation "$out")"
rm -f "$out"

# 2. Retain: a late subscriber gets both statuses, but not the event.
late=$(sub 2 "$BASE/#" | sort)
expected=$(printf '%s\n%s' "1 $MAIN_STATUS $MAIN_PAYLOAD" "1 $MODULE_STATUS $MODULE_PAYLOAD" | sort)
check "statuses are retained, events are not" "$expected" "$late"

# 3. Controllers cannot read the topics.
leak=$(docker exec mosquitto mosquitto_sub -h localhost -u module-controller \
    -P "$MODULE_CONTROLLER_PASSWORD" -W 2 -t "$BASE/#" 2>/dev/null)
check "controllers cannot subscribe" "" "$leak"

# 4. Authentication.
docker exec mosquitto mosquitto_pub -h localhost -t "$EVENTS" -m x >/dev/null 2>&1
check "anonymous client rejected" "5" "$?"
docker exec mosquitto mosquitto_pub -h localhost -u server -P wrong -t "$EVENTS" -m x >/dev/null 2>&1
check "wrong password rejected" "5" "$?"

clear_retained
check "retained test messages cleared" "" "$(sub 2 "$BASE/#")"

# 5. The server publishes on its own topics; a controller cannot.
SERVER_TOPIC=capsule-dispenser/v1/server/test
out=$(mktemp)
sub 3 "$SERVER_TOPIC" > "$out" &
sleep 1
pub main-controller "$MAIN_CONTROLLER_PASSWORD" -t "$SERVER_TOPIC" -m "acl-violation"
pub server "$SERVER_PASSWORD" -t "$SERVER_TOPIC" -m "server-test"
wait
check "only the server publishes on its own topics" "0 $SERVER_TOPIC server-test" "$(cat "$out")"
rm -f "$out"

echo
if [ "$failures" -eq 0 ]; then
    echo "All checks passed."
else
    echo "$failures check(s) failed."
    exit 1
fi
