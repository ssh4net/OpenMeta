"""
Python helper scripts for OpenMeta.
"""

from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from .metatransfer import (
        get_exr_attribute_batch,
        get_libraw_orientation,
        probe_exr_attribute_batch,
        probe_libraw_orientation,
        update_dng_sdk_file,
    )

__all__ = [
    "get_exr_attribute_batch",
    "get_libraw_orientation",
    "probe_exr_attribute_batch",
    "probe_libraw_orientation",
    "update_dng_sdk_file",
]


def __getattr__(name: str):
    # Importing the CLI at package startup would load it a second time
    # when Python runs it with -m.
    if name not in __all__:
        raise AttributeError(f"module {__name__!r} has no attribute {name!r}")
    from . import metatransfer

    value = getattr(metatransfer, name)
    globals()[name] = value
    return value


def __dir__():
    return sorted(set(globals()).union(__all__))
