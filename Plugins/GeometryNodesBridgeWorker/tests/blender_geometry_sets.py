"""Run with blender --background --factory-startup --python-exit-code 1 --python <this file>."""

import sys
from pathlib import Path
from unittest.mock import patch

import bpy
import numpy as np
from mathutils import Matrix, Quaternion

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from geometry_nodes_bridge_worker.worker import BridgeWorker


def baked_positions(bake):
    chunks = []
    for placement in bake["placements"]:
        proto = bake["prototypes"][placement["prototype_index"]]
        transform = placement["transform"]
        x, y, z, w = transform["rotation"]
        matrix = Matrix.LocRotScale(transform["translation"], Quaternion((w, x, y, z)), transform["scale3d"])
        chunks.append(proto["positions"] @ np.array(matrix.to_3x3()).T + np.array(matrix.translation))
    return np.concatenate(chunks)


def assert_same_geometry(expected, actual):
    # Blender may reorder faces on realization. Compare triangle counts and vertex locations.
    assert actual.shape == expected.shape, (actual.shape, expected.shape)
    for source, target in ((expected, actual), (actual, expected)):
        for point in np.unique(source, axis=0):
            assert np.min(np.linalg.norm(target - point, axis=1)) < 0.002, point


def test_geometry_sets():
    worker = BridgeWorker.__new__(BridgeWorker)
    bpy.ops.mesh.primitive_cube_add(size=1)
    target = bpy.context.object
    target.location = (1, 2, 3)
    target.rotation_euler.z = 0.2
    group = bpy.data.node_groups.new("BridgeGeometry", "GeometryNodeTree")
    group.interface.new_socket(name="Geometry", in_out="OUTPUT", socket_type="NodeSocketGeometry")
    target.modifiers.new("Geometry", "NODES").node_group = group
    node = group.nodes.new
    link = group.links.new
    output = node("NodeGroupOutput").inputs[0]
    realize = node("GeometryNodeRealizeInstances")

    def evaluate(socket):
        link(socket, output)
        bpy.context.view_layer.update()
        return bpy.context.evaluated_depsgraph_get()

    def compare(socket, instances, prototypes, direct=0):
        graph = evaluate(socket)
        with patch.object(
            worker, "extract_local_render_buffers_for_mesh", wraps=worker.extract_local_render_buffers_for_mesh
        ) as extract:
            preview = worker.extract_render_buffers_for_geometry_nodes_target(target, graph)[0]
            if prototypes == 1:
                assert extract.call_count == 1
        with patch.object(
            worker, "register_instance_prototype", wraps=worker.register_instance_prototype
        ) as register:
            bake = worker.build_instance_bake_payload_for_target(target, graph)[0]
            if prototypes == 1:
                assert register.call_count == 1
        assert bake["true_instance_count"] == instances
        assert len(bake["placements"]) == instances + direct
        assert len(bake["prototypes"]) == prototypes
        link(socket, realize.inputs[0])
        graph = evaluate(realize.outputs[0])
        expected = worker.extract_render_buffers_for_object(target, graph)[0][0]
        assert_same_geometry(expected, preview[0])
        assert_same_geometry(expected, baked_positions(bake))
        assert worker.build_instance_bake_payload_for_target(target, graph)[0] is None

    def repeat(socket, count, offset):
        line = node("GeometryNodeMeshLine")
        line.inputs["Count"].default_value = count
        line.inputs["Offset"].default_value = offset
        instances = node("GeometryNodeInstanceOnPoints")
        link(line.outputs[0], instances.inputs["Points"])
        link(socket, instances.inputs["Instance"])
        return instances

    cube = node("GeometryNodeMeshCube")
    row = repeat(cube.outputs[0], 4, (2, 0, 0))
    grid = repeat(row.outputs[0], 3, (0, 3, 0))
    row.inputs["Rotation"].default_value.z = 0.4
    grid.inputs["Rotation"].default_value.x = 0.3
    compare(grid.outputs[0], 12, 1)
    cube.inputs["Size"].default_value = (1.75, 0.75, 1.25)
    # A nonuniform parent scale plus a child rotation introduces shear.
    grid.inputs["Scale"].default_value = (2, 1, 1)
    compare(grid.outputs[0], 12, 1)

    collection = bpy.data.collections.new("Tiles")
    collection.instance_offset = (1, 2, 0)
    child = bpy.data.collections.new("Subgroup")
    child.instance_offset = (3, -2, 0)
    collection.children.link(child)
    inner = bpy.data.collections.new("Inset")
    inner.instance_offset = (1, 0, 0)
    for index, owner in enumerate((collection, child, inner)):
        member = bpy.data.objects.new("Tile", target.data)
        member.location = (index * 2, 1, 0)
        owner.objects.link(member)
    empty = bpy.data.objects.new("Nested collection", None)
    empty.instance_type = "COLLECTION"
    empty.instance_collection = inner
    empty.location = (0, 4, 0)
    collection.objects.link(empty)
    info = node("GeometryNodeCollectionInfo")
    info.inputs["Collection"].default_value = collection
    mixed = node("GeometryNodeJoinGeometry")
    link(cube.outputs[0], mixed.inputs[0])
    link(info.outputs[0], mixed.inputs[0])
    for separate in (False, True):
        info.inputs["Separate Children"].default_value = separate
        compare(mixed.outputs[0], 3, 2, direct=1)


if __name__ == "__main__":
    test_geometry_sets()
    print("GeometrySet preview and bake passed")
