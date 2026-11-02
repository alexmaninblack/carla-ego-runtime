# SPDX-FileCopyrightText: 2026 maninblack
# SPDX-License-Identifier: MIT
"""Read the actual production composition, not a copied test implementation."""
import importlib.util
from pathlib import Path

ROOT=Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('gateway_native_ui_sources',ROOT/'tools/native_ui_sources.py')
module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module)


def health_source():return module.text(ROOT,'health')
