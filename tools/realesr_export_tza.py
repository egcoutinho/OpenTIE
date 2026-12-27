#!/usr/bin/env python3
"""Converts the published weights of realesr-general-x4v3, the network that
restores the dialogue screens (src/tie_app/remastered_import/screen_upscale.c),
to the TZA file that ships in resources/aeron/networks.

    realesr_export_tza.py realesr-general-x4v3.pth realesr-general-x4v3.tza

The weights are in the release v0.2.5.0 of github.com/xinntao/Real-ESRGAN
(BSD-3-Clause), with the SHA-256
8dc7edb9ac80ccdc30c3a5dca6616509367f05fbc184ad95b731f05bece96292.
It needs numpy, not PyTorch.
"""

import collections
import pickle
import struct
import sys
import zipfile

import numpy as np

STORAGES = {"FloatStorage": "<f4", "HalfStorage": "<f2"}


class Reader(pickle.Unpickler):
    """Reads the tensors of a PyTorch file, and refuses anything else."""

    def __init__(self, archive):
        self.archive = archive
        self.root = archive.namelist()[0].split("/")[0]
        super().__init__(archive.open(self.root + "/data.pkl"))

    def find_class(self, module, name):
        if (module, name) == ("collections", "OrderedDict"):
            return collections.OrderedDict
        if (module, name) == ("torch._utils", "_rebuild_tensor_v2"):
            return self.tensor
        if module == "torch" and name in STORAGES:
            return STORAGES[name]
        raise pickle.UnpicklingError(f"unexpected {module}.{name}")

    def persistent_load(self, storage):
        _, dtype, key, *_ = storage
        return np.frombuffer(self.archive.read(f"{self.root}/data/{key}"), dtype)

    @staticmethod
    def tensor(values, offset, shape, strides, *_):
        strides = [stride * values.itemsize for stride in strides]
        return np.lib.stride_tricks.as_strided(values[offset:], shape, strides).copy()


def write_tza(path, tensors):
    """Writes half floats, as aeron/tools/tza/tza.h describes the file."""
    data = bytearray(64)
    table = bytearray(struct.pack("<I", len(tensors)))
    for name, values in tensors.items():
        values = np.ascontiguousarray(values, "<f2")
        data += bytes(-len(data) % 64)
        table += struct.pack("<H", len(name)) + name.encode()
        table += struct.pack(f"<B{values.ndim}I", values.ndim, *values.shape)
        table += (b"oihw" if values.ndim == 4 else b"x") + b"h" + struct.pack("<Q", len(data))
        data += values.tobytes()
    data[:12] = struct.pack("<HBBQ", 0x41D7, 2, 0, len(data))
    with open(path, "wb") as file:
        file.write(data + table)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    with zipfile.ZipFile(sys.argv[1]) as archive:
        weights = Reader(archive).load()
    write_tza(sys.argv[2], weights.get("params", weights))


if __name__ == "__main__":
    main()
