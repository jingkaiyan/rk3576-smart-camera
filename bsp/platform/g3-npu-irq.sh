#!/bin/sh
# Temporary, reversible RK3576 comparison. Run inside a private test directory.
set -eu
umask 077
test "$(id -u)" = 0
restore(){
    while read -r n mask;do
        grep -Eq "^ *$n:.*27700000.npu" /proc/interrupts || return 1
        echo "$mask" >"/proc/irq/$n/smp_affinity_list"
    done <irq.save
}
case "${1:-}" in
restore) restore; exit;;
apply) ;;
*) exit 2;;
esac
test ! -e irq.save
test "$(cat /sys/devices/system/cpu/online)" = 0-7
set -- $(awk '/27700000\.npu/ && $1~/^[0-9]+:$/ {sub(":","",$1);print $1}' /proc/interrupts)
test "$#" = 2
for n do
    mask=$(cat "/proc/irq/$n/smp_affinity_list")
    test "$mask" = 0-7
    echo "$n $mask" >>irq.partial
done
mv irq.partial irq.save
trap restore EXIT
trap 'exit 1' INT TERM
echo 1-3 >"/proc/irq/$1/smp_affinity_list"
echo 2-3 >"/proc/irq/$2/smp_affinity_list"
for n do cat "/proc/irq/$n/effective_affinity_list"; done
trap - EXIT
