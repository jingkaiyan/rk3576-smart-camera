#!/bin/sh
set -eu
if [ "$#" -ne 0 ]; then
    echo "Use the Qt interface to select the camera profile." >&2
    exit 2
fi
if systemctl is-active --quiet rk3576-drm-preview.service; then
    exit 0
fi
# The service survives closing the desktop terminal during the KMS handover.
exec sudo systemctl start rk3576-drm-preview.service
