"""Run with blender --background --factory-startup --python-exit-code 1 --python <this file>."""

import sys
from pathlib import Path

import bpy

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from geometry_nodes_bridge_worker.worker import BridgeWorker


def test_modifier_inputs():
    group = bpy.data.node_groups.new("BridgeInputs", "GeometryNodeTree")
    group.interface.new_socket(name="Geometry", in_out="OUTPUT", socket_type="NodeSocketGeometry")
    ids = {}
    for kind in ("Float", "Int", "Bool", "Vector", "Color", "String", "Menu"):
        item = group.interface.new_socket(name=kind, in_out="INPUT", socket_type="NodeSocket" + kind)
        ids[kind] = item.identifier

    group.interface.new_socket(name="Unconnected", in_out="INPUT", socket_type="NodeSocketMenu")

    # Keep options 0 and 2 to catch accidental use of list indices.
    switch = group.nodes.new("GeometryNodeMenuSwitch")
    switch.enum_items.new("C")
    switch.enum_items.remove(switch.enum_items[1])
    inputs = group.nodes.new("NodeGroupInput")
    group.links.new(inputs.outputs["Menu"], switch.inputs[0])

    obj = bpy.data.objects.new("BridgeTarget", bpy.data.meshes.new("BridgeMesh"))
    modifier = obj.modifiers.new("BridgeTest", "NODES")
    modifier.node_group = group
    sockets = modifier.properties.inputs
    getattr(sockets, ids["Float"]).type = "ATTRIBUTE"
    getattr(sockets, ids["Bool"]).type = "LAYER"

    # Only exercise reflection and assignment, without opening a pipe or creating mappings.
    worker = BridgeWorker.__new__(BridgeWorker)
    edits = {
        "Float": 1.25,
        "Int": 7,
        "Bool": True,
        "String": "Bridge",
        "Vector": [1, 2, 3],
        "Color": [0.25, 0.5, 0.75, 1],
        "Menu": 2,
    }
    worker.apply_geometry_nodes_inputs(obj, modifier, {ids[key]: value for key, value in edits.items()})
    schema = {entry["label"]: entry for entry in worker.build_geometry_nodes_schema_for_target(modifier)}
    assert getattr(sockets, ids["Float"]).type == "VALUE"
    assert getattr(sockets, ids["Bool"]).type == "VALUE"
    assert schema["Float"]["default"] == edits["Float"]
    assert schema["Int"]["default"] == edits["Int"]
    assert schema["Bool"]["default_bool"] is True
    assert schema["String"]["default_string"] == edits["String"]
    assert schema["Vector"]["default_vector"] == edits["Vector"]
    assert schema["Color"]["default_color"] == edits["Color"]
    assert "Unconnected" not in schema
    assert schema["Menu"]["default"] == 2
    assert [opt["value"] for opt in schema["Menu"]["enum_options"]] == [0, 2]
    assert getattr(sockets, ids["Menu"]).value == "C"

    try:
        worker.apply_geometry_nodes_inputs(obj, modifier, {ids["Menu"]: 1})
    except RuntimeError as error:
        assert ids["Menu"] in str(error)
    else:
        raise AssertionError("Removed menu value accepted")
    assert getattr(sockets, ids["Menu"]).value == "C"


if __name__ == "__main__":
    test_modifier_inputs()
    print("Geometry Nodes modifier inputs passed")
