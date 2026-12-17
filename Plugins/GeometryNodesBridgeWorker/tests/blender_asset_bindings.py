"""Run in Blender 5.2 with --background --factory-startup --python-exit-code 1."""

import base64
import sys
from pathlib import Path
from unittest.mock import Mock, patch

import bpy
import numpy as np
from mathutils import Matrix

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))
from blender_evaluation import region
from geometry_nodes_bridge_worker.shared_memory import BridgeSharedHeader, BridgeInstanceBakeSharedHeader
from geometry_nodes_bridge_worker.geometry import BridgeGeometryInput, PrototypeType
from geometry_nodes_bridge_worker.worker import BridgeWorker
from geometry_nodes_bridge_worker.state import BridgeLoadedSource
from geometry_nodes_bridge_worker.common import make_extract_timing_breakdown


def proxy(size):
    def pack(values, dtype):
        return base64.b64encode(np.asarray(values, dtype=dtype).tobytes()).decode("ascii")

    return {
        "positions": pack([(0, 0, 0), (size, 0, 0), (0, size, 0)], "<f4"),
        "indices": pack([0, 1, 2], "<u4"),
        "triangle_slots": pack([0], "<i4"),
        "slot_names": ["Rock"],
        "uv0": pack([(0, 0), (1, 0), (0, 1)], "<f4"),
    }


def test_asset_bindings():
    worker = BridgeWorker.__new__(BridgeWorker)
    worker.component_states = {}
    worker.pipe = Mock()
    worker.shared_memory = region(BridgeSharedHeader)
    worker.instance_memory = region(BridgeInstanceBakeSharedHeader)
    worker.shared_slot_buffers = None
    owner = bpy.context.object
    group = bpy.data.node_groups.new("Native", "GeometryNodeTree")
    group.interface.new_socket(name="Geometry", in_out="OUTPUT", socket_type="NodeSocketGeometry")
    single = group.interface.new_socket(name="Rock", in_out="INPUT", socket_type="NodeSocketObject")
    many = group.interface.new_socket(name="Trees", in_out="INPUT", socket_type="NodeSocketCollection")
    modifier = owner.modifiers.new("Native", "NODES")
    modifier.node_group = group
    node = group.nodes.new
    link = group.links.new
    inputs = node("NodeGroupInput")
    output = node("NodeGroupOutput")
    obj = node("GeometryNodeObjectInfo")
    coll = node("GeometryNodeCollectionInfo")
    obj.inputs["As Instance"].default_value = True
    link(inputs.outputs["Rock"], obj.inputs[0])
    link(inputs.outputs["Trees"], coll.inputs[0])
    join = node("GeometryNodeJoinGeometry")
    link(obj.outputs["Geometry"], join.inputs[0])
    link(coll.outputs[0], join.inputs[0])
    link(join.outputs[0], output.inputs[0])
    original = bpy.data.objects.new("Original", owner.data.copy())
    getattr(modifier.properties.inputs, single.identifier).value = original
    desc = worker.build_geometry_input_descriptors(owner, modifier, {})
    assert [item["allowed_source_kinds"] for item in desc] == [["static_mesh_asset"], ["static_mesh_collection"]]
    targets = worker.build_target_descriptors([owner])
    worker.loaded_sources = {"source": BridgeLoadedSource(
        "source", "", owner.users_collection[0].name, [owner.name], targets,
    )}
    request = {
        "source_handle": "source", "target_id": targets[0]["id"], "component_handle": "actor",
        "asset_proxies": {"rock": proxy(100), "tree": proxy(200)},
        "geometry_bindings": [
            {"input_id": single.identifier, "source_kind": "static_mesh_asset", "asset_ids": ["rock"]},
            {"input_id": many.identifier, "source_kind": "static_mesh_collection", "asset_ids": ["tree", "rock"]},
        ],
    }

    def evaluate():
        return worker.evaluate_geometry_input(BridgeGeometryInput.from_payload(request))[0]

    def send(operation, **extra):
        worker.pipe.reset_mock()
        operation(dict(request, request_id="preview-test", **extra))
        worker.pipe.write_json.assert_called_once()
        return worker.pipe.write_json.call_args.args[0]

    for separate in (True, False):
        coll.inputs["Separate Children"].default_value = separate
        reply = send(worker.cook_target)
        assert reply["message_type"] == "CookComplete" and "slot" not in reply
        native = reply["native_preview"]
        assert native["instance_count"] == 3 and native["prototype_count"] == 2
        slot = BridgeInstanceBakeSharedHeader.from_buffer(worker.instance_memory).slots[native["slot"]]
        assert slot.sequence == native["sequence"] and slot.placement_count == 3
        result = evaluate()
        preview = worker.build_preview_buffers(result, make_extract_timing_breakdown())
        assert len(preview[0]) == 9 and np.isclose(preview[0].max(), 200)
        assert np.isclose(preview[2].sum(), 6)
        assert {slot["slot_id"] for slot in preview[4]} == {"UE_rock_0", "UE_tree_0"}, preview[4]
        bake = worker.build_instance_bake_payload(result)
        assert bake["true_instance_count"] == 3 and len(bake["prototypes"]) == 2
        assert {p["asset_id"] for p in bake["prototypes"]} == {"tree", "rock"}
        assert all("positions" not in p for p in bake["prototypes"])
        assert worker.serialize_instance_bake_payload(bake)
        assert not any(o.name.startswith("BridgeProxy_") for o in bpy.data.objects)
        assert not any(m.name.startswith("BridgeSlot") for m in bpy.data.materials)
        assert not any(c.name.startswith("BridgeCollection") for c in bpy.data.collections)

    # A sheared placement needs a generated mesh. Other placements still use native IDs.
    result.instances[0] = result.instances[0]._replace(transform=Matrix.Shear("XY", 4, (0.25, 0.15)))
    procedural, native = result.split_preview()
    assert procedural.instances == [result.instances[0]] and native.instances == result.instances[1:]
    bake = worker.build_instance_bake_payload(result)
    assert {p["prototype_type"] for p in bake["prototypes"]} == {
        PrototypeType.GENERATED_MESH, PrototypeType.UNREAL_ASSET_REFERENCE,
    }
    # Generated direct geometry and three native placements from a single evaluation.
    cube = node("GeometryNodeMeshCube")
    cube_link = link(cube.outputs[0], join.inputs[0])
    with patch.object(worker, "evaluate_geometry_input", wraps=worker.evaluate_geometry_input) as evaluate_input:
        mixed = send(worker.cook_target)
        assert evaluate_input.call_count == 1
    assert mixed["index_count"] == 36 and mixed["native_preview"]["instance_count"] == 3
    full = send(worker.evaluate_geometry, outputs=["mesh", "instances"])
    assert full["mesh"]["index_count"] == 45 and full["instances"]["instance_count"] == 4
    hierarchy = send(worker.request_instance_bake)
    assert hierarchy["instance_count"] == 4 and hierarchy["true_instance_count"] == 3

    # A resize of the second channel must never deliver only the procedural part.
    header = BridgeInstanceBakeSharedHeader.from_buffer(worker.instance_memory)
    stride = header.slot_stride
    header.slot_stride = 1
    assert send(worker.cook_target)["message_type"] == "ResizeRequired"
    header.slot_stride = stride
    group.links.remove(cube_link)

    output_link = output.inputs[0].links[0]
    group.links.remove(output_link)
    empty = send(worker.cook_target)
    assert empty["native_preview"] == {"instance_count": 0} and "slot" not in empty
    link(join.outputs[0], output.inputs[0])

    worker.release_component_state("actor", "source")
    assert not worker.component_states
    assert evaluate().true_instance_count == 3

    request["geometry_bindings"][1]["asset_ids"] = ["missing"]
    try:
        evaluate()
        raise AssertionError("invalid binding succeeded")
    except ValueError as exc:
        assert "Missing mesh proxy" in str(exc)
    assert not any(o.name.startswith("BridgeProxy_") for o in bpy.data.objects)
    request["geometry_bindings"].pop()
    obj.inputs["As Instance"].default_value = False
    result = evaluate()
    realized = send(worker.cook_target)
    assert realized["index_count"] == 3 and "native_preview" not in realized
    assert result.true_instance_count == 0
    assert result.meshes[0].type == PrototypeType.GENERATED_MESH
    obj.inputs["As Instance"].default_value = True
    request["component_handle"] = "other"
    request["geometry_bindings"][0]["asset_ids"] = ["tree"]
    assert evaluate().meshes[0].asset_id == "tree"
    request["component_handle"] = "actor"
    request["geometry_bindings"] = []
    assert evaluate().meshes[0].type == PrototypeType.GENERATED_MESH
    assert getattr(modifier.properties.inputs, single.identifier).value == original


if __name__ == "__main__":
    test_asset_bindings()
    print("Native Object and Collection bindings passed")
