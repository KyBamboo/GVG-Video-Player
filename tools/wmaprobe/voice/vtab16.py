# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Kyle Tucker. See LICENSE.
import json, os
import numpy as np
import vtab
_h = os.path.dirname(os.path.abspath(__file__))
_J = json.load(open(os.path.join(_h, 'data', 'lsp16i_global.json')))
E0 = np.array(_J['E0']); D = {int(k): np.array(v) for k, v in _J['D'].items()}
def lsp16i(v):
    return E0[v[0]] + D[1][v[1]] + D[2][v[2]] + D[3][v[3]] + D[4][v[4]]
def model(v):
    return vtab.stabilize(lsp16i(v))
