"""Per-evaluation traversal shared by the preview and instanced bake paths."""

from __future__ import annotations

from dataclasses import dataclass, field, replace
from enum import IntEnum
from typing import NamedTuple

from .common import MAX_GEOMETRYSET_RECURSION_DEPTH, SUPPORTED_OBJECT_TYPES, Matrix, bpy, np


@dataclass(frozen=True, slots=True)
class BridgeGeometryInput:
    source_handle: str
    target_id: str
    component_handle: str
    values: dict[str, object]
    owner_curve: dict[str, object]
    bindings: list[dict[str, object]]
    asset_proxies: dict[str, dict] = field(default_factory=dict)
    input_points: str | None = None
    outputs: tuple[str, ...] = ()

    @classmethod
    def from_payload(cls, payload: dict) -> BridgeGeometryInput:
        values = payload.get("values", {})
        curve = payload.get("owner_curve", {})
        bindings = payload.get("geometry_bindings", [])
        proxies = payload.get("asset_proxies", {})
        if not isinstance(proxies, dict):
            raise ValueError("Expected an object for asset_proxies")
        if not isinstance(values, dict) or not isinstance(curve, dict):
            raise ValueError("Expected objects for values and owner_curve")
        if not isinstance(bindings, list) or not all(isinstance(item, dict) for item in bindings):
            raise ValueError("Expected an array of geometry bindings")
        return cls(
            str(payload.get("source_handle") or "").strip(),
            str(payload.get("target_id") or "").strip(),
            str(payload.get("component_handle") or "").strip(),
            dict(values), curve, bindings, proxies,
            payload.get("input_points"), tuple(payload.get("outputs", ())),
        )


class PrototypeType(IntEnum):
    GENERATED_MESH = 0
    UNREAL_ASSET_REFERENCE = 1


@dataclass(frozen=True, slots=True)
class BridgeMeshPrototype:
    buffers: tuple | None = None
    asset_id: str = ""

    def __post_init__(self):
        # Native references keep proxy buffers for flattened bakes and shear fallback.
        if self.buffers is None and not self.asset_id:
            raise ValueError("A prototype requires mesh buffers or an Unreal asset ID")

    @property
    def type(self) -> PrototypeType:
        return PrototypeType.UNREAL_ASSET_REFERENCE if self.asset_id else PrototypeType.GENERATED_MESH


class BridgeInstance(NamedTuple):
    prototype_index: int
    transform: Matrix | None  # None marks direct root geometry, including in a mixed output.


@dataclass(slots=True)
class BridgeCurve:
    positions: np.ndarray
    closed: bool
    smooth: bool = False
    arrive: np.ndarray | None = None
    leave: np.ndarray | None = None


@dataclass(slots=True)
class BridgePointCloud:
    positions: np.ndarray
    source_ids: np.ndarray


@dataclass(slots=True)
class BridgeAttribute:
    name: str
    owner: str
    owner_index: int
    domain: str
    values: np.ndarray


@dataclass(slots=True)
class BridgeGeometryOutput:
    """An evaluation snapshot in Blender local space. No evaluated RNA objects escape traversal."""

    name: str
    world: Matrix
    meshes: list[BridgeMeshPrototype] = field(default_factory=list)
    instances: list[BridgeInstance] = field(default_factory=list)
    curves: list[BridgeCurve] = field(default_factory=list)
    point_clouds: list[BridgePointCloud] = field(default_factory=list)
    attributes: list[BridgeAttribute] = field(default_factory=list)

    @property
    def true_instance_count(self) -> int:
        return sum(instance.transform is not None for instance in self.instances)

    def split_preview(self) -> tuple[BridgeGeometryOutput, BridgeGeometryOutput]:
        """Partition placements only. Full evaluations and both bake paths keep the original output."""
        procedural, native = [], []
        for instance in self.instances:
            index, local = instance
            # A rotated child under non-uniform scale may have shear, which FTransform cannot store.
            if (local is not None and self.meshes[index].asset_id
                    and (self.world @ local).to_3x3().is_orthogonal_axis_vectors):
                native.append(instance)
            else:
                procedural.append(instance)
        return replace(self, instances=procedural), replace(self, instances=native)


class GeometryTraversal:
    """Keep each mesh in local space and return (mesh index, local transform) placements."""

    def __init__(self, depsgraph, extract_mesh, output: BridgeGeometryOutput, asset_references=None):
        self.asset_references = asset_references or {}
        self.depsgraph = depsgraph
        self.extract_mesh = extract_mesh
        self.output = output
        # GeometrySet wrappers have no as_pointer(). Keep the actual references alive
        # as keys, only for this evaluation. Never cache evaluated data across cooks.
        self._references = {}

    @staticmethod
    def _check_depth(depth):
        if depth > MAX_GEOMETRYSET_RECURSION_DEPTH:
            raise RuntimeError("Geometry Nodes instance recursion exceeded the supported depth")

    @staticmethod
    def _place(parts, children, transform):
        for mesh_index, local in children:
            parts.append(BridgeInstance(mesh_index, transform if local is None else transform @ local))

    def _collection_members(self, collection, depth, offset, parts):
        self._check_depth(depth)
        # Child collections are organizational. Only an actual instance applies
        # its collection's origin offset. A multiply-linked object can occur twice.
        for child in collection.children:
            self._collection_members(child, depth + 1, offset, parts)
        for obj in collection.objects:
            children = self._reference_parts(obj, depth + 1)
            if children:
                self._place(parts, children, offset @ obj.matrix_world)

    def _reference_parts(self, ref, depth):
        self._check_depth(depth)
        if ref is None:
            return []
        if ref in self._references:
            return self._references[ref]

        parts = []
        if isinstance(ref, bpy.types.GeometrySet):
            parts = self.collect(ref, depth)
        elif isinstance(ref, bpy.types.Collection):
            offset = Matrix.Translation(-ref.instance_offset)
            self._collection_members(ref, depth, offset, parts)
        elif isinstance(ref, bpy.types.Object):
            obj = ref if ref.is_evaluated else ref.evaluated_get(self.depsgraph)
            # Only a surviving object reference is eligible. Never infer identity from a
            # mesh name, geometry hash or material on realized or modified geometry.
            asset_id = self.asset_references.get(obj.original)
            if asset_id:
                # The unmodified proxy owns its mesh until the evaluation scope ends.
                buffers = self.extract_mesh(obj.original.data)
                parts.append(BridgeInstance(len(self.output.meshes), None))
                self.output.meshes.append(BridgeMeshPrototype(buffers=buffers, asset_id=asset_id))
            elif obj.type == "EMPTY" and obj.instance_type == "COLLECTION":
                parts = self._reference_parts(obj.instance_collection, depth + 1)
            elif obj.type in SUPPORTED_OBJECT_TYPES:
                parts = self.collect(obj.evaluated_geometry(), depth)

        self._references[ref] = parts
        return parts

    def collect(self, geometry, depth=0):
        self._check_depth(depth)
        parts = []
        mesh = geometry.mesh
        if mesh is not None and len(mesh.polygons):
            buffers = self.extract_mesh(mesh)
            if buffers is not None:
                parts.append(BridgeInstance(len(self.output.meshes), None))
                self.output.meshes.append(BridgeMeshPrototype(buffers=buffers))

        points = geometry.instances_pointcloud()
        if points is None or not points.points:
            return parts

        # Read each table once. Blender's flat matrix attributes are column-major.
        references = geometry.instance_references()
        count = len(points.points)
        indices = np.empty(count, dtype=np.int32)
        matrices = np.empty((count, 4, 4), dtype=np.float32)
        points.attributes[".reference_index"].data.foreach_get("value", indices)
        points.attributes["instance_transform"].data.foreach_get("value", matrices.ravel())

        # Reference indices are local to this GeometrySet. Resolve lazily so unused
        # entries cannot add prototypes, and retain Blender's placement order.
        resolved = [None] * len(references)
        for index, rows in zip(indices.tolist(), matrices.transpose(0, 2, 1)):
            if not 0 <= index < len(references):
                continue
            children = resolved[index]
            if children is None:
                children = self._reference_parts(references[index], depth + 1)
                resolved[index] = children
            if children:
                self._place(parts, children, Matrix(rows.tolist()))
        return parts
