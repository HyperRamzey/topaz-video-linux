"""Topaz Labs OFX integration for Nuke.

DO NOT EDIT
"""

import nuke

_TOPAZ_GROUP = "Topaz Labs"
_HIDDEN_IN_NUKE = ("Frame Interpolation",)


def _hide_topaz_unsupported():
    group = nuke.menu("Nodes").findItem(_TOPAZ_GROUP)
    if group is None:
        return
    for name in _HIDDEN_IN_NUKE:
        try:
            group.removeItem(name)
        except Exception:
            pass # nosec B110

_hide_topaz_unsupported()

