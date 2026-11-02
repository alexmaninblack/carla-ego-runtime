# SPDX-FileCopyrightText: 2026 maninblack
# SPDX-License-Identifier: MIT
"""One explicit source list per native composition; no product/profile fallback."""
from pathlib import Path


def sources(root,profile='health'):
    root=Path(root)
    if profile not in ('health','vision'):raise ValueError('DRIVING_PROFILE_INVALID')
    names=['tools/native/DrivingCore.swift']
    if profile=='health':names+=['tools/native/HealthTelemetry.swift','tools/KeyboardControl.swift']
    else:names+=['tools/native/VisionDisplay.swift','tools/native/VisionDrivingControl.swift']
    result=[root/name for name in names]
    if any(not p.is_file() or p.is_symlink() for p in result):raise ValueError('DRIVING_SOURCE_COMPOSITION_INCOMPLETE')
    return result


def text(root,profile='health'):
    return '\n'.join(p.read_text() for p in sources(root,profile))


def control_prefix(root):
    value=(Path(root)/'tools/native/DrivingCore.swift').read_text()
    marker='// Display panels can consume data and request keyboard focus, never send controls.'
    if value.count(marker)!=1:raise ValueError('DRIVING_CONTROL_CORE_BOUNDARY_INVALID')
    return value.split(marker)[0]
