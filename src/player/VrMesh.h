#pragma once

#include "player/VrView.h"

#include <QByteArray>

/// How a VR picture is stored, where the file says it with a mesh (docs/vr.md,
/// "A mesh"): Google's "mshp" box in MP4 (YouTube calls it "ytmp"), Matroska's
/// projection type 3. A mesh may be any surface: points on it, each with its
/// place in the picture. The flat view draws none, but the ones YouTube writes
/// are often a plain layout that it does know, put into words as a mesh.
namespace vrview {

/// The layout that all points of the first mesh (the left eye's, or both
/// eyes') in `body` lie on, its stereo left at Mono: a half sphere with
/// Layout::fov, a whole sphere, or YouTube's cube map, upright or turned.
/// None for any other mesh, and for one that is damaged, cut short or larger
/// than kMostMeshBytes or kMostPackedMeshBytes. `body`: the box's, after its
/// size and name, which is also Matroska's ProjectionPrivate. It comes from
/// the file, so nothing in it is taken on trust.
Layout layoutOfMesh(const QByteArray &body);

/// The meshes of one file, unpacked, may be this large (YouTube's have 60 KB).
constexpr int kMostMeshBytes = 1 << 20;
/// And packed this large (YouTube's have 10 KB). A packed mesh can hold any
/// number of blocks with nothing in them, each of which takes time to read.
constexpr int kMostPackedMeshBytes = 256 * 1024;

/// `packed` as raw DEFLATE (RFC 1951) unpacks it; empty if it is damaged, cut
/// short or comes to more than `most` bytes.
QByteArray inflated(const QByteArray &packed, int most);

} // namespace vrview
