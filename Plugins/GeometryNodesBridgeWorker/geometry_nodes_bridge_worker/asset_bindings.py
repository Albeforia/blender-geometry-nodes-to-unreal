"""Temporary Object and Collection socket values for one Geometry Nodes evaluation."""

import base64
from contextlib import contextmanager, ExitStack

from .common import bpy, np


SOCKET_KINDS = {
    "NodeSocketObject": "static_mesh_asset",
    "NodeSocketCollection": "static_mesh_collection",
}


def asset_sockets(modifier):
    for item in modifier.node_group.interface.items_tree:
        if item.item_type == "SOCKET" and item.in_out == "INPUT" and not item.hide_in_modifier:
            kind = SOCKET_KINDS.get(item.socket_type)
            if kind:
                yield item, kind


def create_proxy_mesh(asset_id, payload, created):
    def read(key, dtype):
        return np.frombuffer(base64.b64decode(payload[key], validate=True), dtype=dtype)

    positions = read("positions", "<f4").reshape(-1, 3)
    uv = read("uv0", "<f4").reshape(-1, 2)
    triangles = read("indices", "<u4").reshape(-1, 3)
    slots = read("triangle_slots", "<i4")
    names = payload["slot_names"]
    if not len(triangles) or len(uv) != len(positions) or triangles.max() >= len(positions):
        raise ValueError("Invalid Unreal mesh proxy vertex or index buffers")
    if len(slots) != len(triangles) or slots.min() < 0 or slots.max() >= len(names):
        raise ValueError("Invalid Unreal mesh proxy material slots")

    mesh = bpy.data.meshes.new("BridgeProxy")
    created.append(mesh)
    # UE centimeters to Blender meters, keeping the original pivot and UV convention.
    mesh.from_pydata((positions * (0.01, -0.01, 0.01)).tolist(), [], triangles.tolist())
    for index, name in enumerate(names):
        material = bpy.data.materials.new("BridgeSlot")
        created.append(material)
        material["bridge_slot_id"] = f"UE_{asset_id}_{index}"
        material["bridge_slot_name"] = name
        mesh.materials.append(material)
    mesh.polygons.foreach_set("material_index", slots)
    layer = mesh.uv_layers.new(name="UVMap")
    layer.uv.foreach_set("vector", uv[triangles.ravel()].ravel())
    mesh.update()
    return mesh


@contextmanager
def bind_asset_proxies(target, modifier, inputs):
    """Restore modifier defaults before deleting temporary IDs, including on errors."""
    bindings = [b for b in inputs.bindings if b.get("source_kind") in SOCKET_KINDS.values()]
    if not bindings:
        yield {}
        return

    sockets = {item.identifier: kind for item, kind in asset_sockets(modifier)}
    created = []
    meshes = {}
    references = {}
    with ExitStack() as cleanup:
        cleanup.callback(lambda: bpy.data.batch_remove(ids=created) if created else None)
        cleanup.callback(target.update_tag)
        for binding in bindings:
            identifier = binding["input_id"]
            kind = binding["source_kind"]
            if sockets.pop(identifier, None) != kind:
                raise ValueError(f"Missing, duplicate or incompatible Geometry Nodes asset input '{identifier}'")
            ids = binding["asset_ids"]
            if not ids or (kind == "static_mesh_asset" and len(ids) != 1):
                raise ValueError(f"Invalid mesh count for input '{identifier}'")

            collection = None
            if kind == "static_mesh_collection":
                collection = bpy.data.collections.new("BridgeCollection")
                created.append(collection)
            for index, asset_id in enumerate(ids):
                if asset_id not in inputs.asset_proxies:
                    raise ValueError(f"Missing mesh proxy for input '{identifier}'")
                if asset_id not in meshes:
                    meshes[asset_id] = create_proxy_mesh(asset_id, inputs.asset_proxies[asset_id], created)
                # Separate Children sorts by name. Preserve list order, including repeated assets.
                obj = bpy.data.objects.new(f"BridgeProxy_{index:08d}", meshes[asset_id])
                created.append(obj)
                references[obj] = asset_id
                if collection is not None:
                    collection.objects.link(obj)

            socket = getattr(modifier.properties.inputs, identifier)
            cleanup.callback(setattr, socket, "type", socket.type)
            cleanup.callback(setattr, socket, "value", socket.value)
            socket.type = "VALUE"
            socket.value = collection if collection is not None else obj

        target.update_tag()
        yield references
