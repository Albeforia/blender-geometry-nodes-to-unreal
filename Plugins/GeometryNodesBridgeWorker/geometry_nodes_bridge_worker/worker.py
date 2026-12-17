import argparse
import ctypes
import hashlib
import json
import math
import mmap
import os
import sys
import time
from contextlib import closing

from .asset_bindings import asset_sockets, bind_asset_proxies
from .common import (
    BRIDGE_ROOT_COLLECTION_NAME,
    SUPPORTED_OBJECT_TYPES,
    Matrix,
    Quaternion,
    Vector,
    bpy,
    convert_curve_vector_from_unreal,
    convert_curve_vector_to_unreal,
    coerce_numeric_sequence,
    elapsed_ms,
    get_interface_item_category_path,
    get_supported_gn_socket_type,
    make_extract_timing_breakdown,
    np,
    to_float_list,
)
from .geometry import (
    BridgeGeometryInput, BridgeGeometryOutput, BridgeInstance, BridgeMeshPrototype, GeometryTraversal, PrototypeType,
)
from .shared_memory import (
    BridgeInstanceBakeMaterialSlotRecord,
    BridgeInstanceBakePayloadHeader,
    BridgeInstanceBakePlacementRecord,
    BridgeInstanceBakePrototypeRecord,
    BridgeInstanceBakeSectionRecord,
    BridgeInstanceBakeSharedHeader,
    BridgeSharedHeader,
)
from .spatial import apply_input_points, collect_spatial, pack_curves, pack_points, resolve_point_origins
from .state import BridgeComponentState, BridgeLoadedSource
from .transport import NamedPipeServer

class BridgeWorker:
    def __init__(self, args: argparse.Namespace) -> None:
        self.args = args
        self.pipe = NamedPipeServer(args.pipe_name)
        self.shared_memory = mmap.mmap(-1, args.shared_memory_bytes, tagname=args.shared_memory_name)
        self.instance_memory = mmap.mmap(-1, args.instance_memory_bytes, tagname=args.instance_memory_name)
        self.loaded_sources: dict[str, BridgeLoadedSource] = {}
        self.component_states: dict[tuple[str, str], BridgeComponentState] = {}
        self.shared_slot_buffers: list[memoryview] | None = None

    def send(self, message_type: str, **payload: object) -> None:
        payload["message_type"] = message_type
        self.pipe.write_json(payload)

    def send_for_request(
        self,
        message_type: str,
        request_id: str = "",
        source_handle: str = "",
        target_id: str = "",
        **payload: object,
    ) -> None:
        if request_id:
            payload["request_id"] = request_id
        if source_handle:
            payload["source_handle"] = source_handle
        if target_id:
            payload["target_id"] = target_id
        self.send(message_type, **payload)

    def get_root_collection(self):
        if bpy is None or bpy.context.scene is None:
            raise RuntimeError("A Blender scene is required for the bridge worker")

        root_collection = bpy.data.collections.get(BRIDGE_ROOT_COLLECTION_NAME)
        if root_collection is None:
            root_collection = bpy.data.collections.new(BRIDGE_ROOT_COLLECTION_NAME)

        if bpy.context.scene.collection.children.get(root_collection.name) is None:
            bpy.context.scene.collection.children.link(root_collection)

        return root_collection

    def make_source_collection_name(self, source_handle: str) -> str:
        digest = hashlib.sha1(source_handle.encode("utf-8")).hexdigest()[:12]
        return f"BridgeSource_{digest}"

    def make_component_state_key(self, source_handle: str, component_handle: str) -> tuple[str, str]:
        return (source_handle, component_handle)

    def make_component_object_name(self, source_handle: str, component_handle: str, target_name: str) -> str:
        digest = hashlib.sha1(f"{source_handle}|{component_handle}|{target_name}".encode("utf-8")).hexdigest()[:12]
        return f"BridgeComponent_{digest}_{target_name}"

    def release_component_state(self, component_handle: str, source_handle: str = "") -> None:
        if bpy is None or not component_handle:
            return

        keys_to_release = [
            state_key
            for state_key, state in self.component_states.items()
            if state.component_handle == component_handle and (not source_handle or state.source_handle == source_handle)
        ]
        if not keys_to_release and source_handle:
            keys_to_release = [
                state_key
                for state_key, state in self.component_states.items()
                if state.component_handle == component_handle
            ]

        for state_key in keys_to_release:
            state = self.component_states.pop(state_key, None)
            if state is None:
                continue

            bridge_object = bpy.data.objects.get(state.object_name)
            if bridge_object is not None:
                self.remove_working_target(bridge_object)

    @staticmethod
    def remove_working_target(obj):
        data = obj.data
        bpy.data.objects.remove(obj, do_unlink=True)
        if data is not None and data.users == 0:
            bpy.data.batch_remove(ids=[data])

    def duplicate_target(self, source, descriptor, original, scope):
        collection = bpy.data.collections.get(source.collection_name)
        if collection is None:
            raise RuntimeError(f"Loaded source collection '{source.collection_name}' is no longer available")

        obj = original.copy()
        try:
            if original.data is not None:
                obj.data = original.data.copy()
            obj.name = self.make_component_object_name(source.source_handle, scope, descriptor["object_name"])
            collection.objects.link(obj)
            modifier = obj.modifiers.get(descriptor["modifier_name"])
            if modifier is None or modifier.type != "NODES" or modifier.node_group is None:
                raise RuntimeError("Failed to duplicate the Geometry Nodes target modifier")
            return obj, modifier
        except Exception:
            self.remove_working_target(obj)
            raise

    def unload_source(self, source_handle: str) -> None:
        source_state = self.loaded_sources.pop(source_handle, None)
        if source_state is None or bpy is None:
            return

        component_handles = [
            state.component_handle
            for state in self.component_states.values()
            if state.source_handle == source_handle
        ]
        for component_handle in component_handles:
            self.release_component_state(component_handle, source_handle)

        for object_name in reversed(source_state.object_names):
            bridge_object = bpy.data.objects.get(object_name)
            if bridge_object is not None:
                bpy.data.objects.remove(bridge_object, do_unlink=True)

        source_collection = bpy.data.collections.get(source_state.collection_name)
        if source_collection is not None:
            bpy.data.collections.remove(source_collection, do_unlink=True)

    def collect_geometry_nodes_candidates(self, target_objects: list) -> list[tuple[object, object]]:
        candidates = []
        for target_object in target_objects:
            if target_object is None or getattr(target_object, "type", "") not in SUPPORTED_OBJECT_TYPES:
                continue

            for modifier in target_object.modifiers:
                if self.is_discoverable_geometry_nodes_modifier(modifier):
                    candidates.append((target_object, modifier))
        return candidates

    def is_discoverable_geometry_nodes_modifier(self, modifier) -> bool:
        if modifier is None or getattr(modifier, "type", "") != "NODES":
            return False

        node_group = getattr(modifier, "node_group", None)
        if node_group is None:
            return False

        modifier_name = str(getattr(modifier, "name", "") or "").strip().casefold()
        node_group_name = str(getattr(node_group, "name", "") or "").strip().casefold()

        # Blender 5.x surfaces its built-in Auto Smooth as a node modifier.
        # It is useful for shading, but should not appear as a bridge target.
        if modifier_name == "auto smooth" and node_group_name == "auto smooth":
            return False

        return True

    def load_source_objects(self, blend_file: str, source_handle: str) -> BridgeLoadedSource:
        if bpy is None:
            raise RuntimeError("Real mesh cooking requires Blender's bpy module")
        if not blend_file:
            raise RuntimeError("Blend file path is required")
        if not os.path.exists(blend_file):
            raise RuntimeError(f"Blend file not found: {blend_file}")

        collection_name = self.make_source_collection_name(source_handle)
        self.unload_source(source_handle)

        with bpy.data.libraries.load(blend_file, link=False) as (data_from, data_to):
            data_to.objects = list(data_from.objects)

        loaded_objects = [bridge_object for bridge_object in data_to.objects if bridge_object is not None]
        root_collection = self.get_root_collection()
        source_collection = bpy.data.collections.new(collection_name)
        root_collection.children.link(source_collection)

        for bridge_object in loaded_objects:
            if source_collection.objects.get(bridge_object.name) is None:
                source_collection.objects.link(bridge_object)

        targets = self.build_target_descriptors(loaded_objects)
        source_state = BridgeLoadedSource(
            source_handle=source_handle,
            blend_file=blend_file,
            collection_name=collection_name,
            object_names=[bridge_object.name for bridge_object in loaded_objects],
            targets=targets,
        )
        self.loaded_sources[source_handle] = source_state
        return source_state

    def build_target_descriptors(self, target_objects: list) -> list[dict[str, object]]:
        descriptors: list[dict[str, object]] = []
        for target_object, modifier in self.collect_geometry_nodes_candidates(target_objects):
            target_id = f"{target_object.name}|{modifier.name}"
            descriptors.append(
                {
                    "id": target_id,
                    "label": f"{target_object.name} / {modifier.name}",
                    "object_name": target_object.name,
                    "modifier_name": modifier.name,
                    "object_type": str(getattr(target_object, "type", "") or ""),
                }
            )

        descriptors.sort(key=lambda entry: (str(entry["object_name"]), str(entry["modifier_name"])))
        return descriptors

    def ensure_source_loaded(self, payload: dict) -> None:
        request_id = str(payload.get("request_id") or "")
        source_handle = str(payload.get("source_handle") or "").strip()
        blend_file = str(payload.get("blend_file") or "").strip()
        force_reload = bool(payload.get("force_reload", False))

        if not source_handle:
            raise RuntimeError("source_handle is required")

        source_state = self.loaded_sources.get(source_handle)
        if source_state is not None and not force_reload:
            if blend_file and blend_file != source_state.blend_file:
                force_reload = True
            else:
                self.send_for_request(
                    "SourceLoaded",
                    request_id=request_id,
                    source_handle=source_handle,
                    blend_file=source_state.blend_file,
                    targets=source_state.targets,
                )
                return

        if not blend_file:
            if source_state is not None:
                blend_file = source_state.blend_file
            else:
                raise RuntimeError("blend_file is required")

        source_state = self.load_source_objects(blend_file, source_handle)
        self.send_for_request(
            "SourceLoaded",
            request_id=request_id,
            source_handle=source_handle,
            blend_file=source_state.blend_file,
            targets=source_state.targets,
        )

    def resolve_source_state(self, source_handle: str) -> BridgeLoadedSource:
        if not source_handle:
            raise RuntimeError("source_handle is required")

        source_state = self.loaded_sources.get(source_handle)
        if source_state is None:
            raise RuntimeError(f"Source is not loaded: {source_handle}")

        return source_state

    def resolve_target(self, source_handle: str, target_id: str):
        source_state = self.resolve_source_state(source_handle)
        if not target_id:
            raise RuntimeError("target_id is required")

        target_descriptor = source_state.targets_by_id.get(target_id)
        if target_descriptor is None:
            raise RuntimeError(f"Target '{target_id}' was not found in loaded source '{source_handle}'")

        target_object = bpy.data.objects.get(str(target_descriptor["object_name"]))
        if target_object is None:
            raise RuntimeError(f"Object '{target_descriptor['object_name']}' is no longer available")

        modifier_name = str(target_descriptor["modifier_name"])
        modifier = target_object.modifiers.get(modifier_name)
        if modifier is None or modifier.type != "NODES" or modifier.node_group is None:
            raise RuntimeError(
                f"Geometry Nodes modifier '{modifier_name}' on '{target_object.name}' is no longer available"
            )

        return source_state, target_descriptor, target_object, modifier

    def does_modifier_use_owner_geometry(self, modifier) -> bool:
        if modifier is None or modifier.node_group is None:
            return False

        geometry_item = self.find_owner_geometry_interface_item(modifier)
        if geometry_item is None:
            return False

        geometry_socket_identifier = str(getattr(geometry_item, "identifier", "") or "").strip()
        geometry_socket_label = str(getattr(geometry_item, "name", "") or "").strip()

        for node in modifier.node_group.nodes:
            if getattr(node, "bl_idname", "") != "NodeGroupInput":
                continue

            for output in node.outputs:
                if not bool(getattr(output, "is_linked", False)):
                    continue

                socket_identifier = str(getattr(output, "identifier", "") or "").strip()
                socket_name = str(getattr(output, "name", "") or "").strip()
                if geometry_socket_identifier and socket_identifier == geometry_socket_identifier:
                    return True
                if geometry_socket_label and socket_name == geometry_socket_label:
                    return True

        return False

    def find_owner_geometry_interface_item(self, modifier):
        if modifier is None or modifier.node_group is None:
            return None

        for item in modifier.node_group.interface.items_tree:
            if getattr(item, "item_type", "") != "SOCKET":
                continue
            if getattr(item, "in_out", "") != "INPUT":
                continue

            socket_type = str(getattr(item, "socket_type", "") or "")
            if socket_type == "NodeSocketGeometry" or socket_type.startswith("NodeSocketGeometry"):
                return item

        return None

    def export_curve_owner_snapshot(self, target_object) -> dict[str, object]:
        curve_data = getattr(target_object, "data", None)
        if curve_data is None or len(curve_data.splines) != 1:
            return {"curve_type": "None", "closed": False, "points": []}

        spline = curve_data.splines[0]
        if getattr(spline, "type", "") != "BEZIER":
            return {"curve_type": "Unsupported", "closed": bool(getattr(spline, "use_cyclic_u", False)), "points": []}

        points: list[dict[str, object]] = []
        for bezier_point in spline.bezier_points:
            position = convert_curve_vector_to_unreal(bezier_point.co)
            arrive_tangent = convert_curve_vector_to_unreal((bezier_point.co - bezier_point.handle_left) * 3.0)
            leave_tangent = convert_curve_vector_to_unreal((bezier_point.handle_right - bezier_point.co) * 3.0)
            radius = float(getattr(bezier_point, "radius", 1.0) or 1.0)
            points.append(
                {
                    "position": position,
                    "arrive_tangent": arrive_tangent,
                    "leave_tangent": leave_tangent,
                    "roll_degrees": float(math.degrees(float(getattr(bezier_point, "tilt", 0.0) or 0.0))),
                    "scale": [radius, radius, radius],
                    "point_type": "Curve",
                }
            )

        return {
            "curve_type": "Bezier",
            "closed": bool(getattr(spline, "use_cyclic_u", False)),
            "points": points,
        }

    def build_target_capabilities(self, target_object, modifier) -> dict[str, object]:
        capabilities: dict[str, object] = {
            "target_kind": "standard",
            "supports_curve_owner": False,
            "curve_owner_message": "",
            "owner_curve": {
                "curve_type": "None",
                "closed": False,
                "points": [],
            },
        }

        if target_object is None or getattr(target_object, "type", "") != "CURVE":
            return capabilities

        capabilities["target_kind"] = "curve_owner"

        if not self.does_modifier_use_owner_geometry(modifier):
            capabilities["curve_owner_message"] = "Curve-owner targets must consume the modifier Geometry input."
            return capabilities

        curve_data = getattr(target_object, "data", None)
        if curve_data is None:
            capabilities["curve_owner_message"] = "Curve-owner target is missing curve data."
            return capabilities

        if len(curve_data.splines) != 1:
            capabilities["curve_owner_message"] = "Curve-owner v1 requires exactly one spline on the target curve object."
            return capabilities

        spline = curve_data.splines[0]
        if getattr(spline, "type", "") != "BEZIER":
            capabilities["curve_owner_message"] = (
                f"Curve-owner v1 only supports Bezier splines; found {getattr(spline, 'type', 'Unknown')}."
            )
            return capabilities

        capabilities["supports_curve_owner"] = True
        capabilities["curve_owner_message"] = "Curve-owner target is compatible."
        capabilities["owner_curve"] = self.export_curve_owner_snapshot(target_object)
        return capabilities

    def build_geometry_input_descriptors(self, target_object, modifier, capabilities: dict[str, object]) -> list[dict[str, object]]:
        if target_object is None or modifier is None or modifier.node_group is None:
            return []

        descriptors = [
            {"input_id": item.identifier, "label": item.name, "uses_owner_geometry": False,
             "allowed_source_kinds": [kind]}
            for item, kind in asset_sockets(modifier)
        ]
        return self.owner_geometry_descriptors(target_object, modifier, capabilities) + descriptors

    def owner_geometry_descriptors(self, target_object, modifier, capabilities):
        object_type = str(getattr(target_object, "type", "") or "")
        if object_type not in {"MESH", "CURVE"}:
            return []

        if not self.does_modifier_use_owner_geometry(modifier):
            return []

        geometry_item = self.find_owner_geometry_interface_item(modifier)
        if geometry_item is None:
            return []

        allowed_source_kinds: list[str] = []
        if object_type == "MESH":
            allowed_source_kinds.append("static_mesh_component")
        elif object_type == "CURVE" and bool(capabilities.get("supports_curve_owner", False)):
            allowed_source_kinds.extend(["embedded_spline", "spline_component"])

        if not allowed_source_kinds:
            return []

        input_id = str(getattr(geometry_item, "identifier", "") or "").strip() or "Input_0"
        label = str(getattr(geometry_item, "name", "") or "").strip() or "Base geometry"
        return [
            {
                "input_id": input_id,
                "label": label,
                "uses_owner_geometry": True,
                "allowed_source_kinds": allowed_source_kinds,
            }
        ]

    def resolve_component_target(self, source_state: BridgeLoadedSource, target_descriptor: dict[str, object], target_object, component_handle: str):
        if not component_handle:
            raise RuntimeError("component_handle is required for component-local geometry overrides")

        state_key = self.make_component_state_key(source_state.source_handle, component_handle)
        existing_state = self.component_states.get(state_key)
        if existing_state is not None and existing_state.target_id == str(target_descriptor["id"]):
            existing_object = bpy.data.objects.get(existing_state.object_name)
            if existing_object is not None:
                existing_modifier = existing_object.modifiers.get(str(target_descriptor["modifier_name"]))
                if existing_modifier is not None and existing_modifier.type == "NODES" and existing_modifier.node_group is not None:
                    return existing_object, existing_modifier

        if existing_state is not None:
            self.release_component_state(component_handle, source_state.source_handle)

        duplicate_object, duplicate_modifier = self.duplicate_target(
            source_state, target_descriptor, target_object, component_handle
        )
        self.component_states[state_key] = BridgeComponentState(
            source_handle=source_state.source_handle,
            component_handle=component_handle,
            target_id=str(target_descriptor["id"]),
            object_name=duplicate_object.name,
        )
        return duplicate_object, duplicate_modifier

    def apply_curve_owner_payload(self, target_object, curve_payload: dict) -> None:
        if bpy is None:
            raise RuntimeError("Curve-owner payload application requires Blender's bpy module")

        curve_data = getattr(target_object, "data", None)
        if curve_data is None:
            raise RuntimeError("Curve-owner target does not have curve data")

        points = curve_payload.get("points", [])
        if not isinstance(points, list) or not points:
            raise RuntimeError("Curve-owner payload must include at least one spline point")

        while len(curve_data.splines) > 0:
            curve_data.splines.remove(curve_data.splines[0])

        spline = curve_data.splines.new(type="BEZIER")
        if len(points) > 1:
            spline.bezier_points.add(len(points) - 1)

        spline.use_cyclic_u = bool(curve_payload.get("closed", False))
        curve_data.dimensions = "3D"

        for point_index, point_payload in enumerate(points):
            bezier_point = spline.bezier_points[point_index]
            point_position = convert_curve_vector_from_unreal(point_payload.get("position", (0.0, 0.0, 0.0)))
            arrive_tangent = convert_curve_vector_from_unreal(point_payload.get("arrive_tangent", (0.0, 0.0, 0.0)))
            leave_tangent = convert_curve_vector_from_unreal(point_payload.get("leave_tangent", (0.0, 0.0, 0.0)))
            point_type = str(point_payload.get("point_type", "Curve") or "Curve").strip().lower()

            bezier_point.co = point_position
            bezier_point.handle_left = point_position - (arrive_tangent / 3.0)
            bezier_point.handle_right = point_position + (leave_tangent / 3.0)

            handle_type = "FREE"
            if point_type in {"linear", "constant"}:
                handle_type = "VECTOR"
            bezier_point.handle_left_type = handle_type
            bezier_point.handle_right_type = handle_type

            bezier_point.tilt = math.radians(float(point_payload.get("roll_degrees", 0.0) or 0.0))

            scale_values = to_float_list(point_payload.get("scale", (1.0, 1.0, 1.0)), 3, 1.0)
            bezier_point.radius = float(sum(scale_values) / len(scale_values))

        target_object.update_tag()

    def get_unreal_conversion_matrix(self):
        if Matrix is None:
            raise RuntimeError("mathutils.Matrix is unavailable")

        return Matrix(
            (
                (100.0, 0.0, 0.0, 0.0),
                (0.0, -100.0, 0.0, 0.0),
                (0.0, 0.0, 100.0, 0.0),
                (0.0, 0.0, 0.0, 1.0),
            )
        )

    def convert_unreal_transform_to_matrix(self, transform_payload: dict | None):
        if Matrix is None or Quaternion is None or Vector is None:
            raise RuntimeError("mathutils transform helpers are unavailable")

        normalized_transform = transform_payload if isinstance(transform_payload, dict) else {}
        translation = Vector(tuple(to_float_list(normalized_transform.get("translation", (0.0, 0.0, 0.0)), 3, 0.0)))
        rotation_values = to_float_list(normalized_transform.get("rotation", (0.0, 0.0, 0.0, 1.0)), 4, 0.0)
        rotation = Quaternion((rotation_values[3], rotation_values[0], rotation_values[1], rotation_values[2]))
        scale = Vector(tuple(to_float_list(normalized_transform.get("scale3d", (1.0, 1.0, 1.0)), 3, 1.0)))
        unreal_matrix = Matrix.LocRotScale(translation, rotation, scale)
        conversion = self.get_unreal_conversion_matrix()
        return conversion.inverted() @ unreal_matrix @ conversion

    def apply_mesh_owner_geometry_payload(self, target_object, mesh_payload: dict) -> None:
        if bpy is None:
            raise RuntimeError("Mesh owner-geometry payload application requires Blender's bpy module")
        if target_object is None or getattr(target_object, "type", "") != "MESH":
            raise RuntimeError("Mesh owner-geometry bindings require a mesh target object")

        mesh_data = getattr(target_object, "data", None)
        if mesh_data is None or not isinstance(mesh_data, bpy.types.Mesh):
            raise RuntimeError("Mesh owner-geometry target does not have writable mesh data")

        raw_positions = mesh_payload.get("positions", []) if isinstance(mesh_payload, dict) else []
        raw_triangles = mesh_payload.get("triangles", []) if isinstance(mesh_payload, dict) else []

        positions = np.asarray(raw_positions, dtype=np.float32)
        if positions.ndim != 1 or positions.size == 0 or positions.size % 3 != 0:
            raise RuntimeError("Mesh owner-geometry payload must include a flat positions array with XYZ triplets")

        triangles = np.asarray(raw_triangles, dtype=np.int32)
        if triangles.ndim != 1 or triangles.size < 3 or triangles.size % 3 != 0:
            raise RuntimeError("Mesh owner-geometry payload must include triangle indices in groups of three")

        positions = positions.reshape((-1, 3))
        vertex_count = positions.shape[0]
        if np.any(triangles < 0) or np.any(triangles >= vertex_count):
            raise RuntimeError("Mesh owner-geometry payload contains triangle indices outside the vertex range")

        positions = np.ascontiguousarray(positions, dtype=np.float32)
        positions[:, 0] *= 0.01
        positions[:, 1] *= -0.01
        positions[:, 2] *= 0.01

        relative_transform = self.convert_unreal_transform_to_matrix(mesh_payload.get("transform", {}))
        local_space_transform = target_object.matrix_world.inverted_safe() @ relative_transform
        linear_matrix = np.array(local_space_transform.to_3x3(), dtype=np.float32)
        translation = np.array(local_space_transform.to_translation(), dtype=np.float32)
        positions = positions @ linear_matrix.T
        positions += translation

        face_indices = triangles.reshape((-1, 3)).tolist()
        vertex_positions = [tuple(vertex) for vertex in positions.tolist()]

        mesh_data.clear_geometry()
        mesh_data.from_pydata(vertex_positions, [], face_indices)
        mesh_data.update()
        target_object.update_tag()

    def apply_geometry_binding_payloads(self, target_object, geometry_bindings_payload: list[dict[str, object]]) -> None:
        if not isinstance(geometry_bindings_payload, list):
            return

        for binding_payload in geometry_bindings_payload:
            if not isinstance(binding_payload, dict):
                continue

            source_kind = str(binding_payload.get("source_kind", "") or "").strip().lower()
            if source_kind == "static_mesh_component":
                mesh_payload = binding_payload.get("mesh", {})
                if not isinstance(mesh_payload, dict):
                    raise RuntimeError("Static mesh geometry binding is missing mesh payload data")
                self.apply_mesh_owner_geometry_payload(target_object, mesh_payload)
            elif source_kind in {"embedded_spline", "spline_component"}:
                curve_payload = binding_payload.get("curve", {})
                if not isinstance(curve_payload, dict):
                    raise RuntimeError("Spline geometry binding is missing curve payload data")
                self.apply_curve_owner_payload(target_object, curve_payload)

    def build_geometry_nodes_schema_for_target(self, modifier) -> list[dict[str, object]]:
        if modifier is None or modifier.node_group is None:
            return []

        schema: list[dict[str, object]] = []
        for item in modifier.node_group.interface.items_tree:
            if getattr(item, "item_type", "") != "SOCKET":
                continue
            if getattr(item, "in_out", "") != "INPUT":
                continue

            input_type = get_supported_gn_socket_type(getattr(item, "socket_type", ""))
            if input_type is None:
                continue

            entry: dict[str, object] = {
                "id": item.identifier,
                "label": item.name,
                "type": input_type,
            }

            category_path = get_interface_item_category_path(item)
            if category_path:
                entry["category"] = category_path

            description = str(getattr(item, "description", "") or "").strip()
            if description:
                entry["description"] = description

            socket = getattr(modifier.properties.inputs, item.identifier)
            if input_type in {"float", "integer"}:
                entry["default"] = socket.value
                entry["min"] = item.min_value
                entry["max"] = item.max_value
            elif input_type == "boolean":
                entry["default_bool"] = socket.value
            elif input_type == "vector3":
                entry["default_vector"] = to_float_list(socket.value, 3)
            elif input_type == "color":
                entry["default_color"] = to_float_list(socket.value, 4)
            elif input_type == "string":
                entry["default_string"] = socket.value
            elif input_type == "enum":
                # Blender stores an identifier, while Unreal serializes the RNA enum value.
                options = socket.bl_rna.properties["value"].enum_items
                if not options:
                    continue

                selected = options.get(socket.value)
                if selected is None:
                    raise RuntimeError(f"Unknown menu selection '{socket.value}' for Geometry Nodes input '{item.identifier}'")

                entry["default"] = selected.value
                entry["enum_options"] = [
                    {"id": option.identifier, "label": option.name, "value": option.value}
                    for option in options
                ]

            schema.append(entry)

        return schema

    def describe_target(self, payload: dict) -> None:
        request_id = str(payload.get("request_id") or "")
        source_handle = str(payload.get("source_handle") or "").strip()
        target_id = str(payload.get("target_id") or "").strip()

        total_start_time = time.perf_counter()
        resolve_start_time = total_start_time
        source_state, _target_descriptor, target_object, modifier = self.resolve_target(source_handle, target_id)
        resolve_end_time = time.perf_counter()

        cached_description = source_state.target_descriptions_by_id.get(target_id)
        if cached_description is not None:
            total_end_time = time.perf_counter()
            self.send_for_request(
                "TargetDescription",
                request_id=request_id,
                source_handle=source_handle,
                target_id=target_id,
                timing_worker_describe_total_ms=elapsed_ms(total_start_time, total_end_time),
                timing_worker_describe_resolve_ms=elapsed_ms(resolve_start_time, resolve_end_time),
                timing_worker_describe_capabilities_ms=0.0,
                timing_worker_describe_geometry_inputs_ms=0.0,
                timing_worker_describe_schema_ms=0.0,
                timing_worker_describe_cache_hit=True,
                **cached_description,
            )
            return

        capabilities_start_time = time.perf_counter()
        capabilities = self.build_target_capabilities(target_object, modifier)
        capabilities_end_time = time.perf_counter()

        geometry_inputs_start_time = time.perf_counter()
        geometry_inputs = self.build_geometry_input_descriptors(target_object, modifier, capabilities)
        geometry_inputs_end_time = time.perf_counter()

        schema_start_time = time.perf_counter()
        schema = self.build_geometry_nodes_schema_for_target(modifier)
        schema_end_time = time.perf_counter()
        total_end_time = schema_end_time

        target_description_payload = {
            "schema": schema,
            "geometry_inputs": geometry_inputs,
            "object_name": target_object.name,
            "modifier_name": modifier.name,
            **capabilities,
        }
        source_state.target_descriptions_by_id[target_id] = dict(target_description_payload)

        self.send_for_request(
            "TargetDescription",
            request_id=request_id,
            source_handle=source_handle,
            target_id=target_id,
            timing_worker_describe_total_ms=elapsed_ms(total_start_time, total_end_time),
            timing_worker_describe_resolve_ms=elapsed_ms(resolve_start_time, resolve_end_time),
            timing_worker_describe_capabilities_ms=elapsed_ms(capabilities_start_time, capabilities_end_time),
            timing_worker_describe_geometry_inputs_ms=elapsed_ms(geometry_inputs_start_time, geometry_inputs_end_time),
            timing_worker_describe_schema_ms=elapsed_ms(schema_start_time, schema_end_time),
            timing_worker_describe_cache_hit=False,
            **target_description_payload,
        )

    @staticmethod
    def resolve_enum_identifier(socket, identifier: str, raw_value) -> str:
        options = socket.bl_rna.properties["value"].enum_items
        for option in options:
            if raw_value in (option.value, option.identifier, option.name):
                return option.identifier
        raise RuntimeError(f"Unknown enum option '{raw_value}' for Geometry Nodes input '{identifier}'")

    def apply_geometry_nodes_inputs(self, target_object, modifier, values: dict[str, object]) -> None:
        if modifier is None or modifier.node_group is None or not isinstance(values, dict):
            return

        did_apply_value = False
        for item in modifier.node_group.interface.items_tree:
            if getattr(item, "item_type", "") != "SOCKET":
                continue
            if getattr(item, "in_out", "") != "INPUT":
                continue

            input_type = get_supported_gn_socket_type(getattr(item, "socket_type", ""))
            if input_type is None:
                continue

            identifier = item.identifier
            if identifier not in values:
                continue

            socket = getattr(modifier.properties.inputs, identifier)
            value = values[identifier]
            if input_type == "float":
                value = float(value)
            elif input_type == "integer":
                value = int(value)
            elif input_type == "boolean":
                value = bool(value)
            elif input_type == "vector3":
                value = coerce_numeric_sequence(value, len(socket.value), ("x", "y", "z"), socket.value)
            elif input_type == "color":
                value = coerce_numeric_sequence(value, len(socket.value), ("r", "g", "b", "a"), socket.value)
            elif input_type == "string":
                value = str(value)
            elif input_type == "enum":
                value = self.resolve_enum_identifier(socket, identifier, value)

            if socket.type != "VALUE":
                socket.type = "VALUE"
            socket.value = value
            did_apply_value = True

        if did_apply_value and target_object is not None:
            target_object.update_tag()

    def make_material_slot_id(self, slot_name: str, material_name: str, slot_index: int) -> str:
        slot_name = str(slot_name or "").strip()
        material_name = str(material_name or "").strip()
        if slot_name and material_name and slot_name != material_name:
            return f"{slot_name}|{material_name}"
        if slot_name:
            return slot_name
        if material_name:
            return material_name
        return f"MaterialSlot_{slot_index}"

    def build_material_slot_descriptors_for_mesh(self, mesh) -> list[dict[str, object]]:
        material_slots: list[dict[str, object]] = []
        mesh_materials = list(getattr(mesh, "materials", []) or [])
        for slot_index, material in enumerate(mesh_materials):
            if material is not None and material.get("bridge_slot_id"):
                material_slots.append({
                    "slot_id": material["bridge_slot_id"],
                    "slot_name": material["bridge_slot_name"],
                    "material_name": material["bridge_slot_name"],
                })
                continue
            material_name = ""
            if material is not None:
                material_name = str(getattr(material, "name", "") or "").strip()

            slot_name = material_name or f"MaterialSlot_{slot_index}"
            material_slots.append(
                {
                    "slot_id": self.make_material_slot_id(slot_name, material_name, slot_index),
                    "slot_name": slot_name,
                    "material_name": material_name or slot_name,
                }
            )

        if not material_slots:
            material_slots.append(
                {
                    "slot_id": "Default",
                    "slot_name": "Default",
                    "material_name": "Default",
                }
            )

        return material_slots

    def extract_local_render_buffers_for_mesh(
        self,
        mesh,
        extract_timings: dict[str, float] | None = None,
    ):
        prepare_start_time = time.perf_counter()
        mesh.calc_loop_triangles()
        if hasattr(mesh, "calc_normals_split"):
            mesh.calc_normals_split()
        prepare_end_time = time.perf_counter()
        if extract_timings is not None:
            extract_timings["mesh_prepare_ms"] += elapsed_ms(prepare_start_time, prepare_end_time)

        triangle_count = len(mesh.loop_triangles)
        if triangle_count == 0:
            return None

        read_start_time = time.perf_counter()
        vertex_coords = np.empty(len(mesh.vertices) * 3, dtype=np.float32)
        mesh.vertices.foreach_get("co", vertex_coords)
        vertex_coords = vertex_coords.reshape(-1, 3)

        triangle_vertex_indices = np.empty(triangle_count * 3, dtype=np.int32)
        mesh.loop_triangles.foreach_get("vertices", triangle_vertex_indices)

        triangle_loop_indices = np.empty(triangle_count * 3, dtype=np.int32)
        mesh.loop_triangles.foreach_get("loops", triangle_loop_indices)

        material_slots = self.build_material_slot_descriptors_for_mesh(mesh)
        triangle_material_indices = np.empty(triangle_count, dtype=np.int32)
        mesh.loop_triangles.foreach_get("material_index", triangle_material_indices)
        if len(material_slots) == 1:
            triangle_material_indices.fill(0)
        else:
            np.clip(triangle_material_indices, 0, len(material_slots) - 1, out=triangle_material_indices)

        packed_positions = np.empty((triangle_count * 3, 3), dtype=np.float32)
        np.take(vertex_coords, triangle_vertex_indices, axis=0, out=packed_positions)
        try:
            loop_normals = np.empty(len(mesh.loops) * 3, dtype=np.float32)
            mesh.loops.foreach_get("normal", loop_normals)
            loop_normals = loop_normals.reshape(-1, 3)
            packed_normals = np.empty((triangle_count * 3, 3), dtype=np.float32)
            np.take(loop_normals, triangle_loop_indices, axis=0, out=packed_normals)
        except (AttributeError, RuntimeError):
            vertex_normals = np.empty(len(mesh.vertices) * 3, dtype=np.float32)
            mesh.vertices.foreach_get("normal", vertex_normals)
            vertex_normals = vertex_normals.reshape(-1, 3)
            packed_normals = np.empty((triangle_count * 3, 3), dtype=np.float32)
            np.take(vertex_normals, triangle_vertex_indices, axis=0, out=packed_normals)

        if mesh.uv_layers.active is not None and len(mesh.uv_layers.active.data) > 0:
            loop_uv = np.empty(len(mesh.uv_layers.active.data) * 2, dtype=np.float32)
            mesh.uv_layers.active.data.foreach_get("uv", loop_uv)
            loop_uv = loop_uv.reshape(-1, 2)
            packed_uv0 = np.empty((triangle_count * 3, 2), dtype=np.float32)
            np.take(loop_uv, triangle_loop_indices, axis=0, out=packed_uv0)
        else:
            packed_uv0 = np.zeros((triangle_count * 3, 2), dtype=np.float32)

        read_end_time = time.perf_counter()
        if extract_timings is not None:
            extract_timings["mesh_read_ms"] += elapsed_ms(read_start_time, read_end_time)

        expand_start_time = time.perf_counter()
        expand_end_time = time.perf_counter()
        if extract_timings is not None:
            extract_timings["mesh_expand_ms"] += elapsed_ms(expand_start_time, expand_end_time)
        extracted_buffers = (
            packed_positions,
            packed_normals,
            packed_uv0,
            np.ascontiguousarray(triangle_material_indices, dtype=np.int32),
            material_slots,
        )
        return extracted_buffers

    def compose_transform_matrices(self, parent_transform, local_transform):
        if parent_transform is None:
            return local_transform.copy() if local_transform is not None else None
        if local_transform is None:
            return parent_transform.copy()
        return parent_transform @ local_transform

    def build_preview_mesh_payload(self, extracted_buffers):
        positions, normals, uv0, triangle_material_indices, material_slots = extracted_buffers
        if positions.size == 0:
            return None

        triangle_positions = positions.reshape(-1, 3, 3)
        triangle_normals = normals.reshape(-1, 3, 3)
        triangle_uv0 = uv0.reshape(-1, 3, 2)
        normalized_material_indices = np.array(triangle_material_indices, dtype=np.int32, copy=False)
        if normalized_material_indices.shape[0] != triangle_positions.shape[0]:
            raise RuntimeError("Triangle material index count does not match extracted triangle buffers")

        sorted_triangle_order = np.argsort(normalized_material_indices, kind="stable")
        sorted_material_indices = normalized_material_indices[sorted_triangle_order]
        sorted_positions = np.ascontiguousarray(triangle_positions[sorted_triangle_order].reshape(-1, 3), dtype=np.float32)
        sorted_normals = np.ascontiguousarray(triangle_normals[sorted_triangle_order].reshape(-1, 3), dtype=np.float32)
        sorted_uv0 = np.ascontiguousarray(triangle_uv0[sorted_triangle_order].reshape(-1, 2), dtype=np.float32)

        slot_ranges: list[dict[str, object]] = []
        if sorted_material_indices.size > 0:
            run_start_indices = [0]
            run_start_indices.extend((np.nonzero(np.diff(sorted_material_indices))[0] + 1).tolist())
            run_end_indices = run_start_indices[1:] + [sorted_material_indices.shape[0]]

            first_vertex = 0
            for run_start_index, run_end_index in zip(run_start_indices, run_end_indices):
                slot_index = int(sorted_material_indices[run_start_index])
                if slot_index < 0 or slot_index >= len(material_slots):
                    continue

                slot = material_slots[slot_index]
                slot_name = str(slot.get("slot_name") or "").strip()
                material_name = str(slot.get("material_name") or "").strip()
                slot_id = str(slot.get("slot_id") or self.make_material_slot_id(slot_name, material_name, slot_index))
                vertex_count = int((run_end_index - run_start_index) * 3)
                slot_ranges.append(
                    {
                        "slot_id": slot_id,
                        "slot_name": slot_name or slot_id,
                        "material_name": material_name or slot_name or slot_id,
                        "first_vertex": first_vertex,
                        "vertex_count": vertex_count,
                    }
                )
                first_vertex += vertex_count

        preview_mesh_payload = {
            "positions": sorted_positions,
            "normals": sorted_normals,
            "uv0": sorted_uv0,
            "slot_ranges": slot_ranges,
        }
        return preview_mesh_payload

    def transform_render_buffers(self, positions, normals, uv0, transform_matrix, convert_to_unreal: bool):
        transformed_positions = np.array(positions, dtype=np.float32, copy=True)
        transformed_normals = np.array(normals, dtype=np.float32, copy=True)
        transformed_uv0 = np.array(uv0, dtype=np.float32, copy=True)

        if transform_matrix is not None:
            linear_matrix = np.array(transform_matrix.to_3x3(), dtype=np.float32)
            translation = np.array(transform_matrix.to_translation(), dtype=np.float32)
            transformed_positions = transformed_positions @ linear_matrix.T
            transformed_positions += translation

            normal_matrix = np.array(transform_matrix.to_3x3().inverted_safe().transposed(), dtype=np.float32)
            transformed_normals = transformed_normals @ normal_matrix.T
            normal_lengths = np.linalg.norm(transformed_normals, axis=1, keepdims=True)
            normal_lengths = np.maximum(normal_lengths, 1e-8)
            transformed_normals = transformed_normals / normal_lengths

        if convert_to_unreal:
            transformed_positions *= 100.0
            transformed_positions[:, 1] *= -1.0
            transformed_normals[:, 1] *= -1.0

        return (
            np.ascontiguousarray(transformed_positions, dtype=np.float32),
            np.ascontiguousarray(transformed_normals, dtype=np.float32),
            np.ascontiguousarray(transformed_uv0, dtype=np.float32),
        )

    def transform_render_part(
        self,
        render_part,
        transform_matrix,
        convert_to_unreal: bool,
        extract_timings: dict[str, float] | None = None,
    ):
        transform_start_time = time.perf_counter()
        transformed_positions, transformed_normals, transformed_uv0 = self.transform_render_buffers(
            render_part[0],
            render_part[1],
            render_part[2],
            transform_matrix,
            convert_to_unreal,
        )
        if extract_timings is not None:
            extract_timings["transform_ms"] += elapsed_ms(transform_start_time)
        return (
            transformed_positions,
            transformed_normals,
            transformed_uv0,
            np.array(render_part[3], dtype=np.int32, copy=True),
            [dict(slot) for slot in render_part[4]],
        )

    def convert_matrix_to_unreal_transform(self, transform_matrix):
        if Matrix is None:
            raise RuntimeError("mathutils.Matrix is unavailable")

        resolved_transform = transform_matrix.copy() if transform_matrix is not None else Matrix.Identity(4)
        conversion = self.get_unreal_conversion_matrix()
        converted_transform = conversion @ resolved_transform @ conversion.inverted()
        location, rotation, scale = converted_transform.decompose()
        normalized_rotation = rotation.normalized()
        return {
            "translation": [float(location.x), float(location.y), float(location.z)],
            "rotation": [
                float(normalized_rotation.x),
                float(normalized_rotation.y),
                float(normalized_rotation.z),
                float(normalized_rotation.w),
            ],
            "scale3d": [float(scale.x), float(scale.y), float(scale.z)],
        }

    def merge_render_parts(self, render_parts):
        ordered_slot_keys: list[tuple[str, str, str]] = []
        slot_metadata_by_key: dict[tuple[str, str, str], dict[str, object]] = {}
        slot_chunks: dict[tuple[str, str, str], list[tuple[np.ndarray, np.ndarray, np.ndarray]]] = {}

        for render_part in render_parts:
            positions, normals, uv0, triangle_material_indices, material_slots = render_part
            if positions.size == 0:
                continue

            triangle_positions = positions.reshape(-1, 3, 3)
            triangle_normals = normals.reshape(-1, 3, 3)
            triangle_uv0 = uv0.reshape(-1, 3, 2)
            normalized_material_indices = np.array(triangle_material_indices, dtype=np.int32, copy=False)

            if normalized_material_indices.shape[0] != triangle_positions.shape[0]:
                raise RuntimeError("Triangle material index count does not match extracted triangle buffers")

            for slot_index, slot in enumerate(material_slots):
                slot_name = str(slot.get("slot_name") or "").strip()
                material_name = str(slot.get("material_name") or "").strip()
                slot_id = str(slot.get("slot_id") or self.make_material_slot_id(slot_name, material_name, slot_index))
                slot_key = (slot_id, slot_name, material_name)
                if slot_key not in slot_metadata_by_key:
                    ordered_slot_keys.append(slot_key)
                    slot_metadata_by_key[slot_key] = {
                        "slot_id": slot_id,
                        "slot_name": slot_name or slot_id,
                        "material_name": material_name or slot_name or slot_id,
                    }

                triangle_mask = normalized_material_indices == slot_index
                if not np.any(triangle_mask):
                    continue

                slot_chunks.setdefault(slot_key, []).append(
                    (
                        np.ascontiguousarray(triangle_positions[triangle_mask].reshape(-1, 3), dtype=np.float32),
                        np.ascontiguousarray(triangle_normals[triangle_mask].reshape(-1, 3), dtype=np.float32),
                        np.ascontiguousarray(triangle_uv0[triangle_mask].reshape(-1, 2), dtype=np.float32),
                    )
                )

        if not ordered_slot_keys:
            return None

        merged_positions_parts = []
        merged_normals_parts = []
        merged_uv0_parts = []
        merged_indices_parts = []
        material_slot_descriptors: list[dict[str, object]] = []
        section_descriptors: list[dict[str, object]] = []

        vertex_offset = 0
        index_offset = 0
        section_index = 0

        for slot_key in ordered_slot_keys:
            chunks = slot_chunks.get(slot_key)
            if not chunks:
                continue

            section_positions = np.concatenate([chunk[0] for chunk in chunks], axis=0)
            section_normals = np.concatenate([chunk[1] for chunk in chunks], axis=0)
            section_uv0 = np.concatenate([chunk[2] for chunk in chunks], axis=0)
            section_vertex_count = int(section_positions.shape[0])
            section_index_count = section_vertex_count

            merged_positions_parts.append(section_positions)
            merged_normals_parts.append(section_normals)
            merged_uv0_parts.append(section_uv0)
            merged_indices_parts.append(np.arange(vertex_offset, vertex_offset + section_vertex_count, dtype=np.uint32))

            slot_metadata = dict(slot_metadata_by_key[slot_key])
            slot_metadata["section_index"] = section_index
            material_slot_descriptors.append(slot_metadata)
            section_descriptors.append(
                {
                    "section_index": section_index,
                    "slot_id": slot_metadata["slot_id"],
                    "slot_name": slot_metadata["slot_name"],
                    "material_name": slot_metadata["material_name"],
                    "first_vertex": vertex_offset,
                    "vertex_count": section_vertex_count,
                    "first_index": index_offset,
                    "index_count": section_index_count,
                }
            )

            vertex_offset += section_vertex_count
            index_offset += section_index_count
            section_index += 1

        if not merged_positions_parts:
            return None

        return (
            np.concatenate(merged_positions_parts, axis=0),
            np.concatenate(merged_normals_parts, axis=0),
            np.concatenate(merged_uv0_parts, axis=0),
            np.concatenate(merged_indices_parts, axis=0),
            material_slot_descriptors,
            section_descriptors,
        )

    def merge_preview_render_parts(
        self,
        render_parts,
        root_transform_matrix,
        convert_to_unreal: bool,
        extract_timings: dict[str, float] | None = None,
    ):
        ordered_slot_keys: list[tuple[str, str, str]] = []
        slot_metadata_by_key: dict[tuple[str, str, str], dict[str, object]] = {}
        slot_chunks: dict[tuple[str, str, str], list[tuple[np.ndarray, np.ndarray, np.ndarray]]] = {}
        slot_vertex_counts: dict[tuple[str, str, str], int] = {}

        for render_part in render_parts:
            preview_mesh_payload = render_part[0]
            transform_start_time = time.perf_counter()
            combined_transform = self.compose_transform_matrices(root_transform_matrix, render_part[1])
            positions, normals, uv0 = self.transform_render_buffers(
                preview_mesh_payload["positions"],
                preview_mesh_payload["normals"],
                preview_mesh_payload["uv0"],
                combined_transform,
                convert_to_unreal,
            )
            if extract_timings is not None:
                extract_timings["transform_ms"] += elapsed_ms(transform_start_time)
            if positions.size == 0:
                continue

            merge_part_start_time = time.perf_counter()
            for slot_range in preview_mesh_payload["slot_ranges"]:
                slot_id = str(slot_range["slot_id"])
                slot_name = str(slot_range["slot_name"])
                material_name = str(slot_range["material_name"])
                slot_key = (slot_id, slot_name, material_name)
                if slot_key not in slot_metadata_by_key:
                    ordered_slot_keys.append(slot_key)
                    slot_metadata_by_key[slot_key] = {
                        "slot_id": slot_id,
                        "slot_name": slot_name or slot_id,
                        "material_name": material_name or slot_name or slot_id,
                    }

                chunk_start = int(slot_range["first_vertex"])
                chunk_end = chunk_start + int(slot_range["vertex_count"])
                positions_chunk = positions[chunk_start:chunk_end]
                normals_chunk = normals[chunk_start:chunk_end]
                uv0_chunk = uv0[chunk_start:chunk_end]
                slot_chunks.setdefault(slot_key, []).append((positions_chunk, normals_chunk, uv0_chunk))
                slot_vertex_counts[slot_key] = slot_vertex_counts.get(slot_key, 0) + int(positions_chunk.shape[0])

            if extract_timings is not None:
                extract_timings["merge_ms"] += elapsed_ms(merge_part_start_time)

        if not ordered_slot_keys:
            return None

        merge_finalize_start_time = time.perf_counter()
        material_slot_descriptors: list[dict[str, object]] = []
        section_descriptors: list[dict[str, object]] = []

        total_vertex_count = sum(slot_vertex_counts.values())
        merged_positions = np.empty((total_vertex_count, 3), dtype=np.float32)
        merged_normals = np.empty((total_vertex_count, 3), dtype=np.float32)
        merged_uv0 = np.empty((total_vertex_count, 2), dtype=np.float32)
        merged_indices = np.empty(total_vertex_count, dtype=np.uint32)

        vertex_offset = 0
        index_offset = 0
        section_index = 0

        for slot_key in ordered_slot_keys:
            chunks = slot_chunks.get(slot_key)
            if not chunks:
                continue

            section_vertex_count = slot_vertex_counts.get(slot_key, 0)
            if section_vertex_count <= 0:
                continue

            section_write_offset = vertex_offset
            for positions_chunk, normals_chunk, uv0_chunk in chunks:
                next_write_offset = section_write_offset + positions_chunk.shape[0]
                merged_positions[section_write_offset:next_write_offset] = positions_chunk
                merged_normals[section_write_offset:next_write_offset] = normals_chunk
                merged_uv0[section_write_offset:next_write_offset] = uv0_chunk
                section_write_offset = next_write_offset

            section_index_count = section_vertex_count

            merged_indices[vertex_offset : vertex_offset + section_vertex_count] = np.arange(
                vertex_offset,
                vertex_offset + section_vertex_count,
                dtype=np.uint32,
            )

            slot_metadata = dict(slot_metadata_by_key[slot_key])
            slot_metadata["section_index"] = section_index
            material_slot_descriptors.append(slot_metadata)
            section_descriptors.append(
                {
                    "section_index": section_index,
                    "slot_id": slot_metadata["slot_id"],
                    "slot_name": slot_metadata["slot_name"],
                    "material_name": slot_metadata["material_name"],
                    "first_vertex": vertex_offset,
                    "vertex_count": section_vertex_count,
                    "first_index": index_offset,
                    "index_count": section_index_count,
                }
            )

            vertex_offset += section_vertex_count
            index_offset += section_index_count
            section_index += 1

        if extract_timings is not None:
            extract_timings["merge_ms"] += elapsed_ms(merge_finalize_start_time)

        if total_vertex_count <= 0:
            return None

        return (
            merged_positions,
            merged_normals,
            merged_uv0,
            merged_indices,
            material_slot_descriptors,
            section_descriptors,
        )

    def compute_instance_prototype_key(self, merged_buffers) -> str:
        prototype_hash = hashlib.md5()
        for array in merged_buffers[:4]:
            prototype_hash.update(np.ascontiguousarray(array).view(np.uint8).tobytes())
        prototype_hash.update(
            json.dumps(merged_buffers[4], sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode("utf-8")
        )
        prototype_hash.update(
            json.dumps(merged_buffers[5], sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode("utf-8")
        )
        return prototype_hash.hexdigest()

    def register_instance_prototype(self, render_part, prototype_lookup: dict[str, int], prototypes: list[dict[str, object]]) -> int | None:
        unreal_local_render_part = self.transform_render_part(render_part, None, convert_to_unreal=True)
        merged_buffers = self.merge_render_parts([unreal_local_render_part])
        if merged_buffers is None or merged_buffers[0].size == 0:
            return None

        prototype_key = self.compute_instance_prototype_key(merged_buffers)
        existing_index = prototype_lookup.get(prototype_key)
        if existing_index is not None:
            return existing_index

        positions = np.ascontiguousarray(merged_buffers[0], dtype=np.float32)
        normals = np.ascontiguousarray(merged_buffers[1], dtype=np.float32)
        uv0 = np.ascontiguousarray(merged_buffers[2], dtype=np.float32)
        indices = np.ascontiguousarray(merged_buffers[3], dtype=np.uint32)
        bounds_min = positions.min(axis=0)
        bounds_max = positions.max(axis=0)

        prototype_lookup[prototype_key] = len(prototypes)
        prototypes.append(
            {
                "prototype_type": PrototypeType.GENERATED_MESH,
                "prototype_key": prototype_key,
                "positions": positions,
                "normals": normals,
                "uv0": uv0,
                "indices": indices,
                "material_slots": [dict(slot) for slot in merged_buffers[4]],
                "sections": [dict(section) for section in merged_buffers[5]],
                "bounds_min": [float(bounds_min[0]), float(bounds_min[1]), float(bounds_min[2])],
                "bounds_max": [float(bounds_max[0]), float(bounds_max[1]), float(bounds_max[2])],
            }
        )
        return prototype_lookup[prototype_key]

    def build_instance_bake_payload(self, output: BridgeGeometryOutput):
        true_instance_count = output.true_instance_count
        if not true_instance_count:
            return None

        prototypes = []
        placements = []
        prototype_lookup = {}
        registered = {}
        for mesh_index, local in output.instances:
            prototype = output.meshes[mesh_index]
            transform = output.world if local is None else output.world @ local
            linear = transform.to_3x3()
            # FTransform cannot encode shear from a rotated child under non-uniform
            # scale. Only those placements need a transformed prototype variant.
            shear = None if linear.is_orthogonal_axis_vectors else linear.freeze()
            key = (mesh_index, shear)
            if key not in registered:
                if prototype.type == PrototypeType.UNREAL_ASSET_REFERENCE and shear is None:
                    asset_key = f"asset:{prototype.asset_id}"
                    if asset_key not in prototype_lookup:
                        prototype_lookup[asset_key] = len(prototypes)
                        prototypes.append({
                            "prototype_type": prototype.type,
                            "prototype_key": asset_key,
                            "asset_id": prototype.asset_id,
                        })
                    registered[key] = prototype_lookup[asset_key]
                else:
                    buffers = prototype.buffers
                    if shear is not None:
                        buffers = self.transform_render_part(buffers, shear.to_4x4(), convert_to_unreal=False)
                    registered[key] = self.register_instance_prototype(buffers, prototype_lookup, prototypes)

            prototype_index = registered[key]
            if prototype_index is not None:
                if shear is not None:
                    transform = Matrix.Translation(transform.translation)
                placements.append({
                    "prototype_index": prototype_index,
                    "is_direct_geometry": local is None,
                    "transform": self.convert_matrix_to_unreal_transform(transform),
                })

        if not placements:
            return None
        return {
            "prototypes": prototypes,
            "placements": placements,
            "true_instance_count": true_instance_count,
        }

    def serialize_instance_bake_payload(self, payload: dict[str, object]) -> bytes:
        prototypes = list(payload.get("prototypes", []) or [])
        placements = list(payload.get("placements", []) or [])

        string_table = bytearray()
        string_lookup: dict[bytes, tuple[int, int]] = {}

        def intern_string(value: object) -> tuple[int, int]:
            encoded = str(value or "").encode("utf-8")
            if encoded in string_lookup:
                return string_lookup[encoded]
            offset = len(string_table)
            string_table.extend(encoded)
            entry = (offset, len(encoded))
            string_lookup[encoded] = entry
            return entry

        prototype_records: list[BridgeInstanceBakePrototypeRecord] = []
        material_slot_records: list[BridgeInstanceBakeMaterialSlotRecord] = []
        section_records: list[BridgeInstanceBakeSectionRecord] = []
        placement_records: list[BridgeInstanceBakePlacementRecord] = []
        prototype_buffers: list[tuple[BridgeInstanceBakePrototypeRecord, bytes, bytes, bytes, bytes]] = []

        for prototype in prototypes:
            prototype_record = BridgeInstanceBakePrototypeRecord()
            prototype_record.prototype_type = PrototypeType(prototype["prototype_type"])
            prototype_record.prototype_key_offset, prototype_record.prototype_key_length = intern_string(
                prototype["prototype_key"]
            )
            if prototype_record.prototype_type == PrototypeType.UNREAL_ASSET_REFERENCE:
                prototype_record.asset_id_offset, prototype_record.asset_id_length = intern_string(prototype["asset_id"])
                prototype_records.append(prototype_record)
                continue

            positions = np.ascontiguousarray(prototype["positions"], dtype=np.float32)
            normals = np.ascontiguousarray(prototype["normals"], dtype=np.float32)
            uv0 = np.ascontiguousarray(prototype["uv0"], dtype=np.float32)
            indices = np.ascontiguousarray(prototype["indices"], dtype=np.uint32)
            material_slots = list(prototype.get("material_slots", []) or [])
            sections = list(prototype.get("sections", []) or [])

            prototype_record.first_material_slot_index = len(material_slot_records)
            prototype_record.material_slot_count = len(material_slots)
            prototype_record.first_section_index = len(section_records)
            prototype_record.section_count = len(sections)
            prototype_record.vertex_count = int(positions.shape[0])
            prototype_record.index_count = int(indices.shape[0])

            bounds_min = to_float_list(prototype.get("bounds_min", (0.0, 0.0, 0.0)), 3, 0.0)
            bounds_max = to_float_list(prototype.get("bounds_max", (0.0, 0.0, 0.0)), 3, 0.0)
            prototype_record.bounds_min[:] = bounds_min
            prototype_record.bounds_max[:] = bounds_max

            for slot in material_slots:
                slot_record = BridgeInstanceBakeMaterialSlotRecord()
                slot_record.slot_id_offset, slot_record.slot_id_length = intern_string(slot.get("slot_id", ""))
                slot_record.slot_name_offset, slot_record.slot_name_length = intern_string(slot.get("slot_name", ""))
                slot_record.material_name_offset, slot_record.material_name_length = intern_string(
                    slot.get("material_name", "")
                )
                slot_record.section_index = int(slot.get("section_index", -1))
                material_slot_records.append(slot_record)

            for section in sections:
                section_record = BridgeInstanceBakeSectionRecord()
                section_record.section_index = int(section.get("section_index", 0))
                section_record.first_vertex = int(section.get("first_vertex", 0))
                section_record.vertex_count = int(section.get("vertex_count", 0))
                section_record.first_index = int(section.get("first_index", 0))
                section_record.index_count = int(section.get("index_count", 0))
                section_record.slot_id_offset, section_record.slot_id_length = intern_string(section.get("slot_id", ""))
                section_record.slot_name_offset, section_record.slot_name_length = intern_string(section.get("slot_name", ""))
                section_record.material_name_offset, section_record.material_name_length = intern_string(
                    section.get("material_name", "")
                )
                section_records.append(section_record)

            prototype_records.append(prototype_record)
            prototype_buffers.append(
                (
                    prototype_record,
                    positions.tobytes(order="C"),
                    normals.tobytes(order="C"),
                    uv0.tobytes(order="C"),
                    indices.tobytes(order="C"),
                )
            )

        for placement in placements:
            transform = placement.get("transform", {})
            placement_record = BridgeInstanceBakePlacementRecord()
            placement_record.prototype_index = placement["prototype_index"]
            placement_record.is_direct_geometry = placement["is_direct_geometry"]
            placement_record.translation[:] = to_float_list(transform.get("translation", (0.0, 0.0, 0.0)), 3, 0.0)
            placement_record.rotation[:] = to_float_list(transform.get("rotation", (0.0, 0.0, 0.0, 1.0)), 4, 0.0)
            placement_record.scale3d[:] = to_float_list(transform.get("scale3d", (1.0, 1.0, 1.0)), 3, 1.0)
            placement_records.append(placement_record)

        header_size = ctypes.sizeof(BridgeInstanceBakePayloadHeader)
        prototype_records_offset = header_size
        material_slot_records_offset = prototype_records_offset + len(prototype_records) * ctypes.sizeof(
            BridgeInstanceBakePrototypeRecord
        )
        section_records_offset = material_slot_records_offset + len(material_slot_records) * ctypes.sizeof(
            BridgeInstanceBakeMaterialSlotRecord
        )
        placement_records_offset = section_records_offset + len(section_records) * ctypes.sizeof(
            BridgeInstanceBakeSectionRecord
        )
        string_table_offset = placement_records_offset + len(placement_records) * ctypes.sizeof(
            BridgeInstanceBakePlacementRecord
        )
        data_offset = string_table_offset + len(string_table)

        for prototype_record, positions_bytes, normals_bytes, uv0_bytes, indices_bytes in prototype_buffers:
            prototype_record.positions_offset = data_offset
            prototype_record.positions_bytes = len(positions_bytes)
            data_offset += len(positions_bytes)

            prototype_record.normals_offset = data_offset
            prototype_record.normals_bytes = len(normals_bytes)
            data_offset += len(normals_bytes)

            prototype_record.uv0_offset = data_offset
            prototype_record.uv0_bytes = len(uv0_bytes)
            data_offset += len(uv0_bytes)

            prototype_record.indices_offset = data_offset
            prototype_record.indices_bytes = len(indices_bytes)
            data_offset += len(indices_bytes)

        header = BridgeInstanceBakePayloadHeader()
        header.magic = 0x42424950
        header.version = 2
        header.prototype_count = len(prototype_records)
        header.material_slot_count = len(material_slot_records)
        header.section_count = len(section_records)
        header.placement_count = len(placement_records)
        header.prototype_records_offset = prototype_records_offset
        header.material_slot_records_offset = material_slot_records_offset
        header.section_records_offset = section_records_offset
        header.placement_records_offset = placement_records_offset
        header.string_table_offset = string_table_offset
        header.string_table_bytes = len(string_table)
        header.payload_bytes = data_offset

        payload_bytes = bytearray(data_offset)
        payload_bytes[0:header_size] = bytes(header)

        if prototype_records:
            start = prototype_records_offset
            payload_bytes[start : start + len(prototype_records) * ctypes.sizeof(BridgeInstanceBakePrototypeRecord)] = b"".join(
                bytes(record) for record in prototype_records
            )
        if material_slot_records:
            start = material_slot_records_offset
            payload_bytes[
                start : start + len(material_slot_records) * ctypes.sizeof(BridgeInstanceBakeMaterialSlotRecord)
            ] = b"".join(bytes(record) for record in material_slot_records)
        if section_records:
            start = section_records_offset
            payload_bytes[start : start + len(section_records) * ctypes.sizeof(BridgeInstanceBakeSectionRecord)] = b"".join(
                bytes(record) for record in section_records
            )
        if placement_records:
            start = placement_records_offset
            payload_bytes[
                start : start + len(placement_records) * ctypes.sizeof(BridgeInstanceBakePlacementRecord)
            ] = b"".join(bytes(record) for record in placement_records)
        if string_table:
            payload_bytes[string_table_offset : string_table_offset + len(string_table)] = string_table

        for prototype_record, positions_bytes, normals_bytes, uv0_bytes, indices_bytes in prototype_buffers:
            payload_bytes[
                prototype_record.positions_offset : prototype_record.positions_offset + prototype_record.positions_bytes
            ] = positions_bytes
            payload_bytes[
                prototype_record.normals_offset : prototype_record.normals_offset + prototype_record.normals_bytes
            ] = normals_bytes
            payload_bytes[prototype_record.uv0_offset : prototype_record.uv0_offset + prototype_record.uv0_bytes] = uv0_bytes
            payload_bytes[
                prototype_record.indices_offset : prototype_record.indices_offset + prototype_record.indices_bytes
            ] = indices_bytes

        return bytes(payload_bytes)

    def extract_geometry_output(
        self, target_object, depsgraph, name: str, timings: dict, *, mesh_fallback: bool = False,
        asset_references=None, requested=()
    ) -> BridgeGeometryOutput:
        start = time.perf_counter()
        evaluated = target_object.evaluated_get(depsgraph)
        geometry = evaluated.evaluated_geometry()
        output = BridgeGeometryOutput(name, evaluated.matrix_world.copy())
        timings["geometry_access_ms"] = elapsed_ms(start)

        start = time.perf_counter()
        if requested:
            collect_spatial(output, geometry, requested)
            if "mesh" not in requested and "instances" not in requested:
                timings["build_parts_ms"] = elapsed_ms(start)
                return output
        traversal = GeometryTraversal(
            depsgraph, lambda mesh: self.extract_local_render_buffers_for_mesh(mesh, timings), output, asset_references
        )
        output.instances = traversal.collect(geometry)
        if mesh_fallback and not output.instances:
            # Some convertible objects only supply triangles through to_mesh().
            # Detach their buffers before releasing the temporary Blender mesh.
            mesh = evaluated.to_mesh(preserve_all_data_layers=True, depsgraph=depsgraph)
            if mesh is not None:
                try:
                    buffers = self.extract_local_render_buffers_for_mesh(mesh, timings)
                    if buffers is not None:
                        output.instances.append(BridgeInstance(len(output.meshes), None))
                        output.meshes.append(BridgeMeshPrototype(buffers=buffers))
                finally:
                    evaluated.to_mesh_clear()
        timings["build_parts_ms"] = elapsed_ms(start)
        return output

    def build_preview_buffers(self, output: BridgeGeometryOutput, timings: dict):
        if not output.instances:
            return None
        start = time.perf_counter()
        meshes = {}
        for index, _ in output.instances:
            if index not in meshes:
                buffers = output.meshes[index].buffers
                if buffers is None:
                    raise ValueError("Missing proxy buffers for flattened geometry")
                meshes[index] = self.build_preview_mesh_payload(buffers)
        timings["build_parts_ms"] += elapsed_ms(start)
        return self.merge_preview_render_parts(
            ((meshes[index], local) for index, local in output.instances),
            output.world,
            convert_to_unreal=True,
            extract_timings=timings,
        )

    def write_mesh_to_shared_memory(
        self,
        positions: np.ndarray,
        normals: np.ndarray,
        uv0: np.ndarray,
        indices: np.ndarray,
        request_id: str = "",
        source_handle: str = "",
        target_id: str = "",
    ) -> int | None:
        if positions.dtype != np.float32 or not positions.flags.c_contiguous:
            positions = np.ascontiguousarray(positions, dtype=np.float32)
        if normals.dtype != np.float32 or not normals.flags.c_contiguous:
            normals = np.ascontiguousarray(normals, dtype=np.float32)
        if uv0.dtype != np.float32 or not uv0.flags.c_contiguous:
            uv0 = np.ascontiguousarray(uv0, dtype=np.float32)
        if indices.dtype != np.uint32 or not indices.flags.c_contiguous:
            indices = np.ascontiguousarray(indices, dtype=np.uint32)

        if positions.ndim != 2 or positions.shape[1] != 3:
            raise RuntimeError("Positions buffer must be shaped as [vertex_count, 3]")
        if normals.shape != positions.shape:
            raise RuntimeError("Normals buffer must match positions")
        if uv0.ndim != 2 or uv0.shape[0] != positions.shape[0] or uv0.shape[1] != 2:
            raise RuntimeError("UV0 buffer must be shaped as [vertex_count, 2]")
        if indices.ndim != 1:
            raise RuntimeError("Index buffer must be a flat array")

        header = BridgeSharedHeader.from_buffer(self.shared_memory)
        slot_index = 1 if header.active_slot == 0 else 0
        slot = header.slots[slot_index]

        positions_offset = 0
        normals_offset = positions_offset + positions.nbytes
        uv0_offset = normals_offset + normals.nbytes
        indices_offset = uv0_offset + uv0.nbytes
        required_bytes = indices_offset + indices.nbytes

        if required_bytes > header.slot_stride:
            self.send_for_request(
                "ResizeRequired",
                request_id=request_id,
                source_handle=source_handle,
                target_id=target_id,
                required_bytes=int(required_bytes),
            )
            return None

        slot.status = 0

        if self.shared_slot_buffers is None:
            self.shared_slot_buffers = [
                memoryview(self.shared_memory)[
                    header.header_bytes + index * header.slot_stride : header.header_bytes + (index + 1) * header.slot_stride
                ]
                for index in range(header.slot_count)
            ]

        slot_buffer = self.shared_slot_buffers[slot_index]
        slot_buffer[positions_offset : positions_offset + positions.nbytes] = memoryview(positions).cast("B")
        slot_buffer[normals_offset : normals_offset + normals.nbytes] = memoryview(normals).cast("B")
        slot_buffer[uv0_offset : uv0_offset + uv0.nbytes] = memoryview(uv0).cast("B")
        slot_buffer[indices_offset : indices_offset + indices.nbytes] = memoryview(indices).cast("B")

        slot.sequence += 1
        slot.slot_index = slot_index
        slot.vertex_count = positions.shape[0]
        slot.index_count = indices.shape[0]
        slot.positions_offset = positions_offset
        slot.positions_bytes = positions.nbytes
        slot.normals_offset = normals_offset
        slot.normals_bytes = normals.nbytes
        slot.uv0_offset = uv0_offset
        slot.uv0_bytes = uv0.nbytes
        slot.indices_offset = indices_offset
        slot.indices_bytes = indices.nbytes

        bounds_min = positions.min(axis=0)
        bounds_max = positions.max(axis=0)
        slot.bounds_min[:] = [float(bounds_min[0]), float(bounds_min[1]), float(bounds_min[2])]
        slot.bounds_max[:] = [float(bounds_max[0]), float(bounds_max[1]), float(bounds_max[2])]
        slot.status = 1

        header.active_slot = slot_index
        return int(slot_index)

    def write_instance_bake_to_shared_memory(
        self,
        payload_bytes: bytes,
        prototype_count: int,
        placement_count: int,
        true_instance_count: int,
        request_id: str = "",
        source_handle: str = "",
        target_id: str = "",
    ) -> int | None:
        payload_size = len(payload_bytes)
        header = BridgeInstanceBakeSharedHeader.from_buffer(self.instance_memory)
        slot_index = 1 if header.active_slot == 0 else 0
        slot = header.slots[slot_index]

        if payload_size > header.slot_stride:
            self.send_for_request(
                "ResizeRequired",
                request_id=request_id,
                source_handle=source_handle,
                target_id=target_id,
                required_bytes=int(payload_size),
            )
            return None

        slot.status = 0
        slot_buffer = memoryview(self.instance_memory)[
            header.header_bytes + slot_index * header.slot_stride : header.header_bytes + (slot_index + 1) * header.slot_stride
        ]
        slot_buffer[:payload_size] = payload_bytes

        slot.sequence += 1
        slot.slot_index = slot_index
        slot.payload_bytes = payload_size
        slot.prototype_count = prototype_count
        slot.placement_count = placement_count
        slot.true_instance_count = true_instance_count
        slot.status = 1
        header.active_slot = slot_index
        return int(slot_index)

    def evaluate_geometry_input(
        self, inputs: BridgeGeometryInput, *, mesh_fallback: bool = False, evaluation_id: str = ""
    ) -> tuple[BridgeGeometryOutput, dict, dict]:
        if bpy is None:
            raise RuntimeError("Geometry evaluation requires Blender's bpy module")

        start = time.perf_counter()
        source, descriptor, target, modifier = self.resolve_target(inputs.source_handle, inputs.target_id)
        supports_curve = self.build_target_capabilities(target, modifier)["supports_curve_owner"]
        # Standalone work never reads or registers an actor's mutable Blender copy.
        if evaluation_id:
            target, modifier = self.duplicate_target(source, descriptor, target, evaluation_id)
        elif supports_curve or inputs.bindings or (inputs.component_handle and inputs.values):
            target, modifier = self.resolve_component_target(source, descriptor, target, inputs.component_handle)
        try:
            return self.evaluate_working_target(
                inputs, target, modifier, descriptor, supports_curve, mesh_fallback, elapsed_ms(start)
            )
        finally:
            if evaluation_id:
                self.remove_working_target(target)

    def evaluate_working_target(self, inputs, target, modifier, descriptor, supports_curve, mesh_fallback, resolve_ms):
        start = time.perf_counter()
        point_source = None
        if inputs.input_points is not None:
            if inputs.owner_curve or any(b.get("source_kind") in {
                "static_mesh_component", "embedded_spline", "spline_component"
            } for b in inputs.bindings):
                raise ValueError("Point input and another owner geometry override cannot be combined")
            point_source = apply_input_points(target, inputs.input_points)
        if inputs.bindings:
            self.apply_geometry_binding_payloads(target, inputs.bindings)
        if supports_curve and inputs.owner_curve and not any(
            b.get("source_kind") in {"embedded_spline", "spline_component"} for b in inputs.bindings
        ):
            self.apply_curve_owner_payload(target, inputs.owner_curve)
        self.apply_geometry_nodes_inputs(target, modifier, inputs.values)
        with bind_asset_proxies(target, modifier, inputs) as references:
            inputs_ms = elapsed_ms(start)

            start = time.perf_counter()
            bpy.context.view_layer.update()
            depsgraph = bpy.context.evaluated_depsgraph_get()
            timings = {
                "timing_worker_resolve_ms": resolve_ms,
                "timing_worker_inputs_ms": inputs_ms,
                "timing_worker_eval_ms": elapsed_ms(start),
            }
            # Duplicated working objects have component-specific names. Keep the output
            # identity stable across preview, bake and copies of the same target.
            start = time.perf_counter()
            extract_timings = make_extract_timing_breakdown()
            output = self.extract_geometry_output(
                target, depsgraph, str(descriptor["object_name"]), extract_timings, mesh_fallback=mesh_fallback,
                asset_references=references, requested=inputs.outputs,
            )
            if "points" in inputs.outputs:
                resolve_point_origins(output, point_source)
            timings["timing_worker_extract_ms"] = elapsed_ms(start)
            return output, timings, extract_timings

    def cook_target(self, payload: dict) -> None:
        total_start_time = time.perf_counter()
        request_id = str(payload.get("request_id") or "")
        inputs = BridgeGeometryInput.from_payload(payload)
        output, timings, extract_timings = self.evaluate_geometry_input(inputs, mesh_fallback=True)
        procedural, native = output.split_preview()
        metadata = {}
        if procedural.instances or (not native.instances and not inputs.asset_proxies):
            metadata = self.publish_mesh(request_id, inputs, procedural, timings, extract_timings)
            if metadata is None:
                return  # ResizeRequired. Never publish a partial preview.
        if native.instances:
            placements = self.publish_instances(request_id, inputs, native, timings)
            if placements is None:
                return
            metadata["native_preview"] = placements
        elif not procedural.instances:
            # All placements filtered out by GN. Clear the previous preview on the actor.
            metadata["native_preview"] = {"instance_count": 0}

        self.send_for_request(
            "CookComplete", request_id=request_id, source_handle=inputs.source_handle, target_id=inputs.target_id,
            output_name=output.name, object_name=output.name, object_count=1,
            timing_worker_total_ms=elapsed_ms(total_start_time), **timings, **metadata,
        )

    def publish_mesh(self, request_id, inputs, output, timings, extract_timings):
        start = time.perf_counter()
        extracted_buffers = self.build_preview_buffers(output, extract_timings)
        timings["timing_worker_extract_ms"] += elapsed_ms(start)

        if extracted_buffers is None or extracted_buffers[0].size == 0:
            raise RuntimeError(f"Target '{inputs.target_id}' did not produce any triangles")

        merged_positions = extracted_buffers[0]
        merged_normals = extracted_buffers[1]
        merged_uv0 = extracted_buffers[2]
        merged_indices = extracted_buffers[3]
        material_slots = extracted_buffers[4]
        section_descriptors = extracted_buffers[5]

        shared_write_start_time = time.perf_counter()
        slot_index = self.write_mesh_to_shared_memory(
            merged_positions,
            merged_normals,
            merged_uv0,
            merged_indices,
            request_id=request_id,
            source_handle=inputs.source_handle,
            target_id=inputs.target_id,
        )
        shared_write_end_time = time.perf_counter()
        if slot_index is None:
            return

        return dict(
            slot=slot_index,
            sequence=int(BridgeSharedHeader.from_buffer(self.shared_memory).slots[slot_index].sequence),
            vertex_count=int(merged_positions.shape[0]),
            index_count=int(merged_indices.shape[0]),
            material_slots=material_slots,
            sections=section_descriptors,
            timing_worker_extract_geometry_access_ms=float(extract_timings["geometry_access_ms"]),
            timing_worker_extract_build_parts_ms=float(extract_timings["build_parts_ms"]),
            timing_worker_extract_mesh_prepare_ms=float(extract_timings["mesh_prepare_ms"]),
            timing_worker_extract_mesh_read_ms=float(extract_timings["mesh_read_ms"]),
            timing_worker_extract_mesh_expand_ms=float(extract_timings["mesh_expand_ms"]),
            timing_worker_extract_transform_ms=float(extract_timings["transform_ms"]),
            timing_worker_extract_merge_ms=float(extract_timings["merge_ms"]),
            timing_worker_shared_write_ms=elapsed_ms(shared_write_start_time, shared_write_end_time),
        )

    def request_instance_bake(self, payload: dict) -> None:
        total_start_time = time.perf_counter()
        request_id = str(payload.get("request_id") or "")
        inputs = BridgeGeometryInput.from_payload(payload)
        output, timings, _ = self.evaluate_geometry_input(inputs)
        metadata = self.publish_instances(request_id, inputs, output, timings)
        if metadata is not None:
            self.send_for_request(
                "InstanceBakeComplete", request_id=request_id, source_handle=inputs.source_handle,
                target_id=inputs.target_id, output_name=output.name,
                object_name=f"{output.name} ({output.true_instance_count} GN instances)",
                timing_worker_total_ms=elapsed_ms(total_start_time), **timings, **metadata,
            )

    def publish_instances(self, request_id, inputs, output, timings):
        start = time.perf_counter()
        instance_bake_payload = self.build_instance_bake_payload(output)
        timings["timing_worker_extract_ms"] += elapsed_ms(start)
        if instance_bake_payload is None:
            raise RuntimeError(f"Target '{inputs.target_id}' did not produce recoverable instances for instanced bake")

        serialize_start_time = time.perf_counter()
        serialized_payload = self.serialize_instance_bake_payload(instance_bake_payload)
        serialize_end_time = time.perf_counter()
        shared_write_start_time = time.perf_counter()
        slot_index = self.write_instance_bake_to_shared_memory(
            serialized_payload,
            prototype_count=len(instance_bake_payload["prototypes"]),
            placement_count=len(instance_bake_payload["placements"]),
            true_instance_count=int(instance_bake_payload["true_instance_count"]),
            request_id=request_id,
            source_handle=inputs.source_handle,
            target_id=inputs.target_id,
        )
        shared_write_end_time = time.perf_counter()
        if slot_index is None:
            return

        return dict(
            slot=slot_index,
            sequence=int(BridgeInstanceBakeSharedHeader.from_buffer(self.instance_memory).slots[slot_index].sequence),
            prototype_count=len(instance_bake_payload["prototypes"]),
            instance_count=len(instance_bake_payload["placements"]),
            true_instance_count=int(instance_bake_payload["true_instance_count"]),
            timing_worker_serialize_ms=elapsed_ms(serialize_start_time, serialize_end_time),
            timing_worker_shared_write_ms=elapsed_ms(shared_write_start_time, shared_write_end_time),
        )

    def evaluate_geometry(self, payload: dict) -> None:
        """One detached result, with no persistent actor state or bake side effects."""
        request_id = str(payload.get("request_id") or "")
        source_handle = str(payload.get("source_handle") or "").strip()
        blend_file = str(payload.get("blend_file") or "").strip()
        outputs = payload.get("outputs")
        if not request_id or not source_handle:
            raise ValueError("Evaluation requires a request ID and a source handle")
        if not isinstance(outputs, list) or not outputs or not set(outputs) <= {"mesh", "instances", "points", "curves"}:
            raise ValueError("Select at least one supported geometry output")

        source = self.loaded_sources.get(source_handle)
        if source is None:
            source = self.load_source_objects(blend_file, source_handle)
        elif blend_file and (
            os.path.normcase(os.path.abspath(blend_file)) != os.path.normcase(os.path.abspath(source.blend_file))
        ):
            raise ValueError("Source handle is already bound to another blend file")

        target_id = str(payload.get("target_id") or "").strip()
        if not target_id:
            if len(source.targets) != 1:
                raise ValueError(f"Specify a target ID. Available targets: {list(source.targets_by_id)}")
            target_id = source.targets[0]["id"]

        inputs = BridgeGeometryInput.from_payload({**payload, "component_handle": "", "target_id": target_id})
        if "seed" in payload:
            _, _, _, modifier = self.resolve_target(source_handle, target_id)
            seeds = [item.identifier for item in modifier.node_group.interface.items_tree
                     if item.item_type == "SOCKET" and item.in_out == "INPUT"
                     and item.name.casefold() == "seed" and get_supported_gn_socket_type(item.socket_type) == "integer"]
            if len(seeds) != 1:
                raise ValueError("An evaluation seed requires one integer input named Seed")
            inputs.values[seeds[0]] = int(payload["seed"])

        output, timings, extract_timings = self.evaluate_geometry_input(
            inputs, mesh_fallback="mesh" in outputs, evaluation_id=request_id
        )
        reply = {}
        if "points" in outputs:
            reply["points"] = pack_points(output)
        if "curves" in outputs:
            reply["curves"] = pack_curves(output)
        if "mesh" in outputs:
            reply["mesh"] = self.publish_mesh(request_id, inputs, output, timings, extract_timings)
            if reply["mesh"] is None:
                return  # The writer already sent ResizeRequired.
        if "instances" in outputs:
            if output.true_instance_count:
                reply["instances"] = self.publish_instances(request_id, inputs, output, timings)
                if reply["instances"] is None:
                    return
            else:
                reply["instances"] = {"instance_count": 0}

        self.send_for_request(
            "GeometryEvaluated", request_id=request_id, source_handle=source_handle,
            target_id=target_id, output_name=output.name, **reply,
        )

    def handle_message(self, message: dict) -> bool:
        message_type = str(message.get("message_type", ""))
        if message_type == "Hello":
            return True
        if message_type == "EnsureSourceLoaded":
            self.ensure_source_loaded(message)
            return True
        if message_type == "DescribeTarget":
            self.describe_target(message)
            return True
        if message_type == "EvaluateGeometry":
            self.evaluate_geometry(message)
            return True
        if message_type == "CookTarget":
            self.cook_target(message)
            return True
        if message_type == "RequestInstanceBake":
            self.request_instance_bake(message)
            return True
        if message_type == "ReleaseComponentState":
            self.release_component_state(
                str(message.get("component_handle") or "").strip(),
                str(message.get("source_handle") or "").strip(),
            )
            return True
        if message_type == "Shutdown":
            return False

        raise RuntimeError(f"Unsupported message_type: {message_type}")

    def run(self) -> int:
        with self.shared_memory, self.instance_memory, closing(self.pipe):
            self.pipe.connect()
            self.send("Hello", worker="Blender", mode="mesh_auto")
            try:
                return self._process_messages()
            finally:
                # Cached slot views keep the mesh mapping exported until released.
                if self.shared_slot_buffers is not None:
                    for view in self.shared_slot_buffers:
                        view.release()
                    self.shared_slot_buffers = None
                for source_handle in list(self.loaded_sources):
                    self.unload_source(source_handle)

    def _process_messages(self) -> int:
        try:
            while True:
                message = self.pipe.read_json()
                try:
                    should_continue = self.handle_message(message)
                except Exception as exc:  # pylint: disable=broad-except
                    self.send_for_request(
                        "Error",
                        request_id=str(message.get("request_id") or ""),
                        source_handle=str(message.get("source_handle") or ""),
                        target_id=str(message.get("target_id") or ""),
                        message=str(exc),
                    )
                    continue

                if not should_continue:
                    return 0
        except Exception as exc:  # pylint: disable=broad-except
            self.send("Error", message=str(exc))
            return 1


def parse_args(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser()
    parser.add_argument("--pipe-name", required=True)
    parser.add_argument("--shared-memory-name", required=True)
    parser.add_argument("--shared-memory-bytes", required=True, type=int)
    parser.add_argument("--instance-memory-name", required=True)
    parser.add_argument("--instance-memory-bytes", required=True, type=int)
    parser.add_argument("--blend-file", default="")
    return parser.parse_args(argv)


def extract_bridge_argv(argv: list[str]) -> list[str]:
    if "--" in argv:
        separator_index = argv.index("--")
        return argv[separator_index + 1 :]
    return argv


def main(argv: list[str]) -> int:
    args = parse_args(extract_bridge_argv(argv))
    worker = BridgeWorker(args)
    return worker.run()


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
