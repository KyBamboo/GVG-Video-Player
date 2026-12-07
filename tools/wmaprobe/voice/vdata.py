# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
"""Where the WMA Voice probes keep their measurements: voice/data."""
import os

DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'data')

def path(name):
    return os.path.join(DIR, name)
