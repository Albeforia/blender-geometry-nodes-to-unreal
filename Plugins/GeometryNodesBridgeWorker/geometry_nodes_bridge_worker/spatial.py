"""Point and spline exchange. Wire coordinates are bridge-local UE centimeters."""

import base64
import numpy as np

from .geometry import BridgeCurve, BridgePointCloud

# Positive one-based IDs survive common operations such as Mesh to Points. Blender
# fills missing attributes with zero when generated geometry is joined to the input.
SOURCE_ID = "gnb_source_index"
UE_SCALE = np.array([100.0, -100.0, 100.0])


def _encode(array, dtype="<f8"):
    return base64.b64encode(np.ascontiguousarray(array, dtype=dtype)).decode("ascii")


def _positions(data):
    result = np.empty((len(data), 3), dtype=np.float32)
    data.foreach_get("vector", result.ravel())
    return result


def _transform(positions, matrix):
    return (positions @ np.asarray(matrix.to_3x3(), dtype=np.float64).T
            + np.asarray(matrix.translation, dtype=np.float64))


def apply_input_points(target, encoded):
    if target.type not in {"MESH", "POINTCLOUD"}:
        raise ValueError("Point input requires a Mesh or Point Cloud modifier owner")
    original = np.frombuffer(base64.b64decode(encoded, validate=True), dtype="<f8").reshape(-1, 3)
    local = _transform(original / UE_SCALE, target.matrix_world.inverted()).astype(np.float32)
    data = target.data
    if target.type == "MESH":
        data.clear_geometry()
        if len(local):
            data.vertices.add(len(local))
            data.vertices.foreach_set("co", local.ravel())
    else:
        data.resize(len(local))
        if len(local):
            data.attributes["position"].data.foreach_set("vector", local.ravel())

    if len(local):
        previous = data.attributes.get(SOURCE_ID)
        if previous is not None:
            data.attributes.remove(previous)
        attr = data.attributes.new(SOURCE_ID, "INT", "POINT")
        attr.data.foreach_set("value", np.arange(1, len(local) + 1, dtype=np.int32))
    if target.type == "MESH":
        data.update()
    target.update_tag()
    return original, local


def _collect_points(output, data):
    position = data.attributes.get("position")
    if position is None or not len(position.data):
        return
    points = _positions(position.data)
    indices = np.zeros(len(points), dtype=np.int32)
    ids = data.attributes.get(SOURCE_ID)
    if ids and ids.domain == "POINT" and ids.data_type == "INT":
        ids.data.foreach_get("value", indices)
    output.point_clouds.append(BridgePointCloud(points, indices))


def collect_spatial(output, geometry, requested):
    if "points" in requested:
        if geometry.pointcloud is not None:
            _collect_points(output, geometry.pointcloud)
        # Mesh owners pass point input through as loose vertices. Avoid accidentally
        # sampling a triangle mesh, which is a separate GN operation.
        if geometry.mesh is not None and not len(geometry.mesh.polygons):
            _collect_points(output, geometry.mesh)

    if "curves" not in requested or geometry.curves is None:
        return
    curves = geometry.curves
    positions = _positions(curves.position_data)
    types = curves.attributes.get("curve_type")
    cyclic = curves.attributes.get("cyclic")
    left = curves.attributes.get("handle_left")
    right = curves.attributes.get("handle_right")
    left = _positions(left.data) if left else None
    right = _positions(right.data) if right else None
    for index, spline in enumerate(curves.curves):
        if spline.points_length < 2:
            continue
        start = spline.first_point_index
        span = slice(start, start + spline.points_length)
        kind = types.data[index].value if types else 0
        if kind not in (0, 1, 2):
            raise ValueError("Use Resample Curve to convert NURBS to poly splines before export")
        curve = BridgeCurve(positions[span], bool(cyclic and cyclic.data[index].value))
        if kind == 2:
            if left is None or right is None:
                raise ValueError("Bezier output is missing its curve handles")
            # Blender stores absolute handles. UE uses cubic Hermite derivatives.
            curve.arrive = 3.0 * (curve.positions - left[span])
            curve.leave = 3.0 * (right[span] - curve.positions)
        elif kind == 0:
            curve.smooth = True
        output.curves.append(curve)


def resolve_point_origins(output, source):
    for cloud in output.point_clouds:
        positions = _transform(cloud.positions, output.world) * UE_SCALE
        ids = cloud.source_ids
        indices = np.full(len(ids), -1, dtype=np.int32)
        if source is not None:
            original, local = source
            valid = np.flatnonzero((ids > 0) & (ids <= len(original)))
            indices[valid] = ids[valid] - 1
            # Recover exact float64 positions when Blender's float32 copy was unchanged.
            same = valid[np.all(cloud.positions[valid] == local[indices[valid]], axis=1)]
            positions[same] = original[indices[same]]
        cloud.positions = positions
        cloud.source_ids = indices


def pack_points(output):
    return [{"positions": _encode(c.positions), "source_indices": _encode(c.source_ids, "<i4")}
            for c in output.point_clouds]


def pack_curves(output):
    result = []
    linear = np.asarray(output.world.to_3x3(), dtype=np.float64)
    for curve in output.curves:
        record = {
            "positions": _encode(_transform(curve.positions, output.world) * UE_SCALE),
            "closed": curve.closed,
            "type": "smooth" if curve.smooth else "linear",
        }
        if curve.arrive is not None:
            record.update(type="bezier", arrive=_encode((curve.arrive @ linear.T) * UE_SCALE),
                          leave=_encode((curve.leave @ linear.T) * UE_SCALE))
        result.append(record)
    return result
