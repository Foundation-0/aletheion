#!/bin/bash
# After `omarchy update`: say so if the update broke something Aletheion needs.
report=$("$HOME/.local/bin/aletheion" doctor --problems 2>&1) && exit 0
echo "$report"
if command -v omarchy-notification-send >/dev/null; then
  omarchy-notification-send "Aletheion needs attention" "Run: aletheion doctor" || true
fi
