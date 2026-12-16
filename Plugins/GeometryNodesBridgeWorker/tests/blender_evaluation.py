"""Run inside Blender with --background --factory-startup --python-exit-code 1."""

import ctypes
import sys
from pathlib import Path
from unittest.mock import Mock, patch

import bpy

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from geometry_nodes_bridge_worker.shared_memory import BridgeSharedHeader, BridgeInstanceBakeSharedHeader
from geometry_nodes_bridge_worker.state import BridgeLoadedSource
from geometry_nodes_bridge_worker.worker import BridgeWorker


def region(header_type):
    data = bytearray(65536)
    header = header_type.from_buffer(data)
    header.header_bytes = ctypes.sizeof(header_type)
    header.slot_count = 2
    header.slot_stride = (len(data) - header.header_bytes) // 2
    return data


def test_evaluation():
    worker = BridgeWorker.__new__(BridgeWorker)
    worker.component_states = {}
    worker.pipe = Mock()
    worker.shared_memory = region(BridgeSharedHeader)
    worker.instance_memory = region(BridgeInstanceBakeSharedHeader)
    worker.shared_slot_buffers = None

    owner = bpy.context.object
    group = bpy.data.node_groups.new("Evaluation", "GeometryNodeTree")
    group.interface.new_socket(name="Geometry", in_out="OUTPUT", socket_type="NodeSocketGeometry")
    seed = group.interface.new_socket(name="Seed", in_out="INPUT", socket_type="NodeSocketInt")
    seed.default_value = 3
    modifier = owner.modifiers.new("Rows", "NODES")
    modifier.node_group = group
    node = group.nodes.new
    link = group.links.new
    inputs = node("NodeGroupInput")
    output = node("NodeGroupOutput")
    line = node("GeometryNodeMeshLine")
    cube = node("GeometryNodeMeshCube")
    instances = node("GeometryNodeInstanceOnPoints")
    link(inputs.outputs["Seed"], line.inputs["Count"])
    link(line.outputs[0], instances.inputs["Points"])
    link(cube.outputs[0], instances.inputs["Instance"])
    link(instances.outputs[0], output.inputs[0])
    targets = worker.build_target_descriptors([owner])
    worker.loaded_sources = {"source": BridgeLoadedSource(
        "source", "", owner.users_collection[0].name, [owner.name], targets,
    )}

    def evaluate(outputs, **overrides):
        worker.pipe.reset_mock()
        worker.handle_message(dict(
            message_type="EvaluateGeometry", source_handle="source", request_id="evaluation",
            outputs=outputs, **overrides,
        ))
        worker.pipe.write_json.assert_called_once()
        reply = worker.pipe.write_json.call_args.args[0]
        assert reply["request_id"] == "evaluation" and reply["target_id"] == targets[0]["id"]
        assert reply["source_handle"] == "source"
        return reply

    baseline = len(bpy.data.objects), len(bpy.data.meshes)
    both = ["mesh", "instances"]
    with patch.object(worker, "evaluate_geometry_input", wraps=worker.evaluate_geometry_input) as evaluate_input:
        reply = evaluate(both, seed=5)
        assert evaluate_input.call_count == 1
    assert reply["message_type"] == "GeometryEvaluated"
    assert reply["mesh"]["index_count"] == 5 * 36
    assert reply["instances"]["instance_count"] == 5
    assert not worker.component_states
    assert (len(bpy.data.objects), len(bpy.data.meshes)) == baseline

    reply = evaluate(["instances"], values={seed.identifier: 4})
    assert "mesh" not in reply and reply["instances"]["instance_count"] == 4
    reply = evaluate(["mesh"])
    assert "instances" not in reply and reply["mesh"]["index_count"] == 3 * 36
    assert evaluate(both, seed=100)["message_type"] == "ResizeRequired"
    assert not worker.component_states

    with patch.object(worker, "extract_geometry_output", side_effect=RuntimeError("adapter failed")):
        try:
            evaluate(both, seed=6)
            raise AssertionError("Adapter error was ignored")
        except RuntimeError as exc:
            assert str(exc) == "adapter failed"
    assert not worker.component_states
    assert (len(bpy.data.objects), len(bpy.data.meshes)) == baseline

    link(cube.outputs[0], output.inputs[0])
    reply = evaluate(both)
    assert reply["instances"] == {"instance_count": 0} and reply["mesh"]["index_count"] == 36


if __name__ == "__main__":
    test_evaluation()
    print("Standalone geometry evaluation passed")
