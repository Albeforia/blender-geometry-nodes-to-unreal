"""Per-evaluation traversal shared by the preview and instanced bake paths."""

from .common import MAX_GEOMETRYSET_RECURSION_DEPTH, SUPPORTED_OBJECT_TYPES, Matrix, bpy, np


class GeometryTraversal:
    """Keep each mesh in local space and return (mesh index, local transform) placements."""

    def __init__(self, depsgraph, extract_mesh):
        self.depsgraph = depsgraph
        self.extract_mesh = extract_mesh
        self.meshes = []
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
            parts.append((mesh_index, transform if local is None else transform @ local))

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
            # A GN object reference already has its placement in instance_transform.
            if obj.type == "EMPTY" and obj.instance_type == "COLLECTION":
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
                parts.append((len(self.meshes), None))
                self.meshes.append(buffers)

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
