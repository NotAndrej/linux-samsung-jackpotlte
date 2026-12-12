#!/bin/sh
# The s6sy761 sometimes comes up dead (its ID check is flaky at power-on); a
# re-probe runs the full hw_init and it senses again.
printf '%s\n' 4-0048 > /sys/bus/i2c/drivers/s6sy761/unbind 2>/dev/null
sleep 1
printf '%s\n' 4-0048 > /sys/bus/i2c/drivers/s6sy761/bind 2>/dev/null