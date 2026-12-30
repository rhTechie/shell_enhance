#!/bin/sh
# ensh /tmp/ensh_smoke.sh board 3  => ENSH_PASS, status 0
# ensh /tmp/ensh_smoke.sh wrong 3  => ENSH_BAD_ARGS, status 23
if [ "$#" -ne 2 ]; then
    echo ENSH_BAD_ARGS
    exit 23
elif [ "$1" = board ] && test "$2" = 3; then
    if [ ! -f "$0" ] || ! test -d /tmp; then
        exit 11
    fi
else
    echo ENSH_BAD_ARGS
    exit 23
fi

count=0
for item in first skip third stop never; do
    if [ "$item" = skip ]; then
        continue
    elif [ "$item" = stop ]; then
        break
    fi
    count=$((count + 1))
done
[ "$count" -eq 2 ] || exit 12

while [ "$count" -lt "$2" ]; do
    count=$((count + 1))
done
[ "$count" -eq 3 ] || exit 13
until [ "$count" -le 1 ]; do
    count=$((count - 1))
done
[ "$count" -eq 1 ] || exit 14

if echo ensh_token | grep -q ensh_token; then
    echo ENSH_PASS
    exit 0
fi
exit 15
