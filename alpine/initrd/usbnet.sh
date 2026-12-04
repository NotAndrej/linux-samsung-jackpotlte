#!/bin/sh
# USB gadget: RNDIS network (usb0) + ACM serial (ttyGS0)
mount -t configfs none /sys/kernel/config 2>/dev/null
G=/sys/kernel/config/usb_gadget/jt
mkdir -p "$G" 2>/dev/null
cd "$G" || exit 0
echo 0x1d6b > idVendor; echo 0x0104 > idProduct
mkdir -p strings/0x409 configs/c.1/strings/0x409
echo jackpotlte > strings/0x409/serialnumber
echo Samsung > strings/0x409/manufacturer
echo "Galaxy A8 Linux" > strings/0x409/product
echo cfg > configs/c.1/strings/0x409/configuration
mkdir -p functions/rndis.usb0 functions/acm.usb0
ln -sf functions/rndis.usb0 configs/c.1/ 2>/dev/null
ln -sf functions/acm.usb0 configs/c.1/ 2>/dev/null
# NOTE: use ls, not cat, on /sys/class/udc (it is a directory)
UDCNAME=$(ls /sys/class/udc 2>/dev/null | head -n1)
[ -n "$UDCNAME" ] && echo "$UDCNAME" > UDC 2>/dev/null
n=0; while [ ! -c /dev/ttyGS0 ] && [ $n -lt 20 ]; do sleep 1; n=$((n+1)); done
n=0; while [ ! -d /sys/class/net/usb0 ] && [ $n -lt 20 ]; do sleep 1; n=$((n+1)); done
ifconfig lo up 2>/dev/null
ifconfig usb0 172.16.42.2 netmask 255.255.255.0 up 2>/dev/null
