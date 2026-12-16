"""Blender 5.2 background tests for standalone point and spline evaluation."""

import base64
from pathlib import Path
import sys
from unittest.mock import Mock

import bpy
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from geometry_nodes_bridge_worker.state import BridgeLoadedSource
from geometry_nodes_bridge_worker.worker import BridgeWorker


def decode(record, field="positions"):
    return np.frombuffer(base64.b64decode(record[field]), dtype="<f8").reshape(-1, 3)


def evaluate_graph(owner, group):
    worker = BridgeWorker.__new__(BridgeWorker)
    worker.pipe = Mock()
    worker.component_states = {}
    modifier = owner.modifiers.new("Spatial", "NODES")
    modifier.node_group = group
    worker.loaded_sources = {"source": BridgeLoadedSource(
        "source", "", owner.users_collection[0].name, [owner.name], worker.build_target_descriptors([owner]),
    )}

    def run(points=None, outputs=("points", "curves"), **overrides):
        worker.pipe.reset_mock()
        if points is not None:
            overrides["input_points"] = base64.b64encode(np.array(points, dtype="<f8").tobytes()).decode("ascii")
        worker.handle_message(dict(
            message_type="EvaluateGeometry", request_id="spatial", source_handle="source",
            outputs=list(outputs), **overrides,
        ))
        worker.pipe.write_json.assert_called_once()
        reply = worker.pipe.write_json.call_args.args[0]
        assert reply["message_type"] == "GeometryEvaluated"
        assert not worker.component_states
        assert "mesh" not in reply and "instances" not in reply
        return reply

    return run


def graph():
    group = bpy.data.node_groups.new("Spatial", "GeometryNodeTree")
    group.interface.new_socket(name="Geometry", in_out="OUTPUT", socket_type="NodeSocketGeometry")
    return group, group.nodes.new("NodeGroupOutput").inputs[0]


def test_generate():
    group, output = graph()
    group.interface.new_socket(name="Seed", in_out="INPUT", socket_type="NodeSocketInt")
    node = group.nodes.new
    link = group.links.new
    points = node("GeometryNodePoints")
    points.inputs["Count"].default_value = 64
    random = node("FunctionNodeRandomValue")
    random.data_type = "FLOAT_VECTOR"
    low, high, *_ = [s for s in random.inputs if s.enabled]
    low.default_value = (-5, -5, 0)
    high.default_value = (5, 5, 10)
    link(node("NodeGroupInput").outputs["Seed"], random.inputs["Seed"])
    link(next(s for s in random.outputs if s.enabled), points.inputs["Position"])
    link(points.outputs[0], output)
    run = evaluate_graph(bpy.context.object, group)
    result = run(seed=5)
    assert not result["curves"]
    cloud = result["points"][0]
    positions = decode(cloud)
    assert len(np.unique(positions, axis=0)) == 64
    assert (positions >= [-500, -500, 0]).all() and (positions <= [500, 500, 1000]).all()
    assert np.all(np.frombuffer(base64.b64decode(cloud["source_indices"]), dtype="<i4") == -1)
    assert np.array_equal(positions, decode(run(seed=5)["points"][0]))
    assert not np.array_equal(positions, decode(run(seed=6)["points"][0]))


def test_round_trip(data):
    owner = bpy.data.objects.new("PassThrough", data)
    bpy.context.collection.objects.link(owner)
    owner.location = (3, -2, 4)
    owner.rotation_euler.z = 0.6
    owner.scale = (0.8, 1.3, 2)
    bpy.context.view_layer.update()
    group, output = graph()
    group.interface.new_socket(name="Geometry", in_out="INPUT", socket_type="NodeSocketGeometry")
    node = group.nodes.new
    link = group.links.new
    source = node("NodeGroupInput").outputs[0]
    link(source, output)
    run = evaluate_graph(owner, group)
    positions = [[12.3456789123, -9, 0], [0, 10, 250], [0, 10, 250], [-300, 500, 75]]
    result = run(positions, outputs=["points"])
    assert "curves" not in result
    cloud = result["points"][0]
    assert np.array_equal(decode(cloud), positions)
    assert list(np.frombuffer(base64.b64decode(cloud["source_indices"]), dtype="<i4")) == [0, 1, 2, 3]
    assert not run([])["points"]

    if owner.type == "MESH":
        convert = node("GeometryNodeMeshToPoints")
        link(source, convert.inputs[0])
        source = convert.outputs[0]
    curve = node("GeometryNodePointsToCurves")
    link(source, curve.inputs["Points"])
    join = node("GeometryNodeJoinGeometry")
    link(source, join.inputs[0])
    link(curve.outputs[0], join.inputs[0])
    link(join.outputs[0], output)
    mixed = run(positions)
    assert np.array_equal(decode(mixed["points"][0]), positions)
    assert len(mixed["curves"]) == 1
    spline = mixed["curves"][0]
    assert spline["type"] == "linear" and not spline["closed"]
    np.testing.assert_allclose(decode(spline), positions, atol=0.0002)


def test_splines():
    owner = bpy.data.objects.new("CurveOutput", bpy.data.meshes.new("CurveOutput"))
    bpy.context.collection.objects.link(owner)
    group, output = graph()
    join = group.nodes.new("GeometryNodeJoinGeometry")
    link = group.links.new
    bezier = group.nodes.new("GeometryNodeCurvePrimitiveBezierSegment")
    bezier.inputs["Start"].default_value = (0, 0, 0)
    bezier.inputs["Start Handle"].default_value = (1, 1, 0)
    bezier.inputs["End Handle"].default_value = (2, 1, 0)
    bezier.inputs["End"].default_value = (3, 0, 0)
    link(bezier.outputs[0], join.inputs[0])
    link(group.nodes.new("GeometryNodeCurvePrimitiveCircle").outputs[0], join.inputs[0])
    link(join.outputs[0], output)
    run = evaluate_graph(owner, group)
    result = run(outputs=["curves"])
    assert "points" not in result and len(result["curves"]) == 2
    by_type = {c["type"]: c for c in result["curves"]}
    assert by_type["linear"]["closed"]
    np.testing.assert_allclose(decode(by_type["bezier"], "leave")[0], [300, -300, 0])
    np.testing.assert_allclose(decode(by_type["bezier"], "arrive")[1], [300, 300, 0])


if __name__ == "__main__":
    test_generate()
    test_round_trip(bpy.data.meshes.new("Input"))
    test_round_trip(bpy.data.pointclouds.new("Input"))
    test_splines()
    print("Spatial evaluation passed")
