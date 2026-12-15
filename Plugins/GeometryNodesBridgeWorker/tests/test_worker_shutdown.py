"""Run with Blender's bundled Python on Windows."""

import ctypes
import sys
import unittest
from argparse import Namespace
from pathlib import Path
from unittest.mock import Mock

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from geometry_nodes_bridge_worker.shared_memory import BridgeSharedHeader
from geometry_nodes_bridge_worker.worker import BridgeWorker


class WorkerShutdownTest(unittest.TestCase):
    def test_shutdown(self):
        for cook_count in (0, 2):
            with self.subTest(cook_count=cook_count):
                args = Namespace(
                    pipe_name="unused",
                    shared_memory_bytes=4096,
                    shared_memory_name=None,
                    instance_memory_bytes=4096,
                    instance_memory_name=None,
                )
                worker = BridgeWorker(args)
                worker.pipe = Mock()
                worker.pipe.read_json.return_value = {"message_type": "Shutdown"}

                header = BridgeSharedHeader.from_buffer(worker.shared_memory)
                header.header_bytes = ctypes.sizeof(header)
                header.slot_count = 2
                header.slot_stride = (len(worker.shared_memory) - header.header_bytes) // header.slot_count
                del header  # The test must not hold an exported pointer during shutdown.

                for _ in range(cook_count):
                    slot = worker.write_mesh_to_shared_memory(
                        np.eye(3, dtype=np.float32),
                        np.zeros((3, 3), dtype=np.float32),
                        np.zeros((3, 2), dtype=np.float32),
                        np.arange(3, dtype=np.uint32),
                    )
                    self.assertIsNotNone(slot)

                self.assertEqual(worker.run(), 0)
                worker.pipe.close.assert_called_once()
                self.assertTrue(worker.shared_memory.closed)
                self.assertTrue(worker.instance_memory.closed)


if __name__ == "__main__":
    unittest.main()
