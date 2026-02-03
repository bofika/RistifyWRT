#!/bin/sh
set -eu

SHOW_ALL=0
if [ "${1:-}" = "--all" ]; then
    SHOW_ALL=1
fi

printf "%-12s %-8s %-8s %s\n" IFACE STATE CARRIER ADDRS

for path in /sys/class/net/*; do
    IFACE=$(basename "$path")
    if [ "$SHOW_ALL" -ne 1 ] && [ "$IFACE" = "lo" ]; then
        continue
    fi

    STATE="unknown"
    CARRIER="n/a"
    if [ -f "$path/operstate" ]; then
        STATE=$(cat "$path/operstate")
    fi
    if [ -f "$path/carrier" ]; then
        CARRIER=$(cat "$path/carrier")
    fi

    ADDRS=$(ip -o -4 addr show dev "$IFACE" 2>/dev/null | awk '{print $4}' | tr '\n' ' ')
    if [ -z "$ADDRS" ]; then
        ADDRS="-"
    fi

    if [ "$SHOW_ALL" -ne 1 ]; then
        if [ "$STATE" != "up" ] || [ "$CARRIER" != "1" ]; then
            continue
        fi
    fi

    printf "%-12s %-8s %-8s %s\n" "$IFACE" "$STATE" "$CARRIER" "$ADDRS"
 done
