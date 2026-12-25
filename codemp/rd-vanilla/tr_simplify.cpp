/*
	tr_simplify.cpp -- simple versions of heavy ghoul2 models (r_potato)

	The whole body is simplified as one mesh, so edges shared by two surfaces move together.
	Only drawing uses the result. Hit tests, bolts and wounds keep using the levels in the file.
*/

#include "tr_local.h"
#include "meshoptimizer/meshoptimizer.h"
#include <algorithm>
#include <array>
#include <cfloat>
#include <numeric>
#include <vector>

#define SIMPLIFY_MIN_TRIANGLES	1200
#define SIMPLIFY_TARGET			900		// triangles
#define SIMPLIFY_ERROR			0.5f	// units a surface may move; layers of clothes can show through each other
#define SIMPLIFY_FULL_SIZE		64.0f	// units, smaller models get smaller limits
#define SIMPLIFY_SEAM_DISTANCE	0.1f
#define SIMPLIFY_MAX_SURFACES	1024

struct body_t {
	std::vector<std::array<float, 3>>	xyz;
	std::vector<int>					surfaceNums;	// [vertex]
	std::vector<int>					firstVerts;		// [surface], -1 = not part of the body
	std::vector<unsigned int>			indexes;
};

static const mdxmVertex_t *R_SurfaceVerts( const mdxmSurface_t *surface ) {
	return (const mdxmVertex_t *)( (const byte *)surface + surface->ofsVerts );
}

static const mdxmSurfHierarchy_t *R_SurfaceInfo( const mdxmHeader_t *mdxm, int surfaceNum ) {
	const mdxmHierarchyOffsets_t *offsets = (const mdxmHierarchyOffsets_t *)( (const byte *)mdxm + sizeof( mdxmHeader_t ) );
	return (const mdxmSurfHierarchy_t *)( (const byte *)offsets + offsets->offsets[surfaceNum] );
}

static bool R_IsBodySurface( const mdxmHeader_t *mdxm, int surfaceNum ) {
	return !( R_SurfaceInfo( mdxm, surfaceNum )->flags & ( G2SURFACEFLAG_ISBOLT | G2SURFACEFLAG_OFF ) );
}

static int R_CountVerts( const model_t *mod, int lod ) {
	int numVerts = 0;

	for ( int i = 0; i < mod->mdxm->numSurfaces; i++ ) {
		if ( R_IsBodySurface( mod->mdxm, i ) ) {
			numVerts += ( (const mdxmSurface_t *)G2_FindSurface( (void *)mod, i, lod ) )->numVerts;
		}
	}
	return numVerts;
}

// open edges of two surfaces that almost touch are moved together, or a gap would open between them
static void R_JoinSeams( body_t &body ) {
	const int			numVerts = (int)body.xyz.size();
	std::vector<int>	order( numVerts ), point( numVerts ), firstVerts;

	std::iota( order.begin(), order.end(), 0 );
	std::sort( order.begin(), order.end(), [&]( int a, int b ) { return body.xyz[a] < body.xyz[b]; } );
	for ( int i = 0; i < numVerts; i++ ) {
		if ( !i || body.xyz[order[i]] != body.xyz[order[i - 1]] ) {
			firstVerts.push_back( i );
		}
		point[order[i]] = (int)firstVerts.size() - 1;
	}
	const int numPoints = (int)firstVerts.size();
	firstVerts.push_back( numVerts );

	std::vector<std::pair<int, int>> edges;
	edges.reserve( body.indexes.size() );
	for ( size_t i = 0; i < body.indexes.size(); i += 3 ) {
		for ( int j = 0; j < 3; j++ ) {
			edges.push_back( std::minmax( { point[body.indexes[i + j]], point[body.indexes[i + ( j + 1 ) % 3]] } ) );
		}
	}
	std::sort( edges.begin(), edges.end() );

	std::vector<bool> open( numPoints );
	for ( size_t i = 0, next; i < edges.size(); i = next ) {
		for ( next = i + 1; next < edges.size() && edges[next] == edges[i]; next++ ) {
		}
		if ( next == i + 1 ) {
			open[edges[i].first] = open[edges[i].second] = true;
		}
	}

	const auto shareSurface = [&]( int a, int b ) {
		for ( int i = firstVerts[a]; i < firstVerts[a + 1]; i++ ) {
			for ( int j = firstVerts[b]; j < firstVerts[b + 1]; j++ ) {
				if ( body.surfaceNums[order[i]] == body.surfaceNums[order[j]] ) {
					return true;
				}
			}
		}
		return false;
	};

	const auto			original = body.xyz;
	std::vector<bool>	moved( numPoints );
	for ( int i = 0; i < numPoints; i++ ) {	// sorted along x
		const auto	&a = original[order[firstVerts[i]]];
		float		closest = Square( SIMPLIFY_SEAM_DISTANCE );
		int			best = -1;

		for ( int j = i - 1; open[i] && j >= 0; j-- ) {
			const auto &b = original[order[firstVerts[j]]];
			if ( a[0] - b[0] >= SIMPLIFY_SEAM_DISTANCE ) {
				break;
			}
			const float distance = DistanceSquared( a.data(), b.data() );
			if ( distance < closest && open[j] && !moved[j] && !shareSurface( i, j ) ) {
				closest = distance;
				best = j;
			}
		}
		if ( best >= 0 ) {
			moved[i] = true;
			for ( int j = firstVerts[i]; j < firstVerts[i + 1]; j++ ) {
				body.xyz[order[j]] = original[order[firstVerts[best]]];
			}
		}
	}
}

static std::vector<std::array<float, 3>> R_FaceNormals( const mdxmVertex_t *verts, int numVerts, const int *indexes, size_t numIndexes ) {
	std::vector<std::array<float, 3>> normals( numVerts );

	for ( size_t i = 0; i < numIndexes; i += 3 ) {
		const int	*tri = indexes + i;
		vec3_t		ab, ac, normal;

		VectorSubtract( verts[tri[1]].vertCoords, verts[tri[0]].vertCoords, ab );
		VectorSubtract( verts[tri[2]].vertCoords, verts[tri[0]].vertCoords, ac );
		CrossProduct( ac, ab, normal );	// clockwise front faces
		for ( int j = 0; j < 3; j++ ) {
			VectorAdd( normals[tri[j]].data(), normal, normals[tri[j]].data() );
		}
	}
	return normals;
}

static mdxmSurface_t *R_BuildSurface( const mdxmSurface_t *in, const std::vector<int> &indexes ) {
	const mdxmVertex_t			*verts = R_SurfaceVerts( in );
	const mdxmVertexTexCoord_t	*texCoords = (const mdxmVertexTexCoord_t *)&verts[in->numVerts];
	std::vector<int>			remap( in->numVerts, -1 ), used;

	for ( int index : indexes ) {
		if ( remap[index] < 0 ) {
			remap[index] = (int)used.size();
			used.push_back( index );
		}
	}

	mdxmSurface_t out = *in;
	out.ofsHeader = 0;	// not inside a model file
	out.numVerts = (int)used.size();
	out.numTriangles = (int)indexes.size() / 3;
	out.ofsTriangles = sizeof( mdxmSurface_t );
	out.ofsBoneReferences = out.ofsTriangles + out.numTriangles * sizeof( mdxmTriangle_t );
	out.ofsVerts = out.ofsBoneReferences + out.numBoneReferences * sizeof( int );
	out.ofsEnd = out.ofsVerts + out.numVerts * ( sizeof( mdxmVertex_t ) + sizeof( mdxmVertexTexCoord_t ) );

	mdxmSurface_t *surface = (mdxmSurface_t *)Hunk_Alloc( out.ofsEnd, h_low );
	*surface = out;

	int *outIndexes = (int *)( (byte *)surface + out.ofsTriangles );
	for ( int index : indexes ) {
		*outIndexes++ = remap[index];
	}

	memcpy( (byte *)surface + out.ofsBoneReferences, (const byte *)in + in->ofsBoneReferences, out.numBoneReferences * sizeof( int ) );

	mdxmVertex_t			*outVerts = (mdxmVertex_t *)( (byte *)surface + out.ofsVerts );
	mdxmVertexTexCoord_t	*outTexCoords = (mdxmVertexTexCoord_t *)&outVerts[out.numVerts];
	for ( int i = 0; i < out.numVerts; i++ ) {
		outVerts[i] = verts[used[i]];
		outTexCoords[i] = texCoords[used[i]];
	}

	// copies along a texture seam, which get the same light, but not those along a hard edge
	const auto sameCorner = [&]( int a, int b ) {
		return a == b || ( VectorCompare( verts[used[a]].vertCoords, verts[used[b]].vertCoords ) && DotProduct( verts[used[a]].normal, verts[used[b]].normal ) > 0.99f );
	};

	// each vertex is lit like the average of those it stands in for
	std::vector<std::array<float, 3>> normals( out.numVerts );
	for ( int i = 0; i < in->numVerts; i++ ) {
		float	closest = FLT_MAX, bestFacing = -1.0f;
		int		best = -1;

		for ( int j = 0; j < out.numVerts; j++ ) {
			const float distance = DistanceSquared( verts[i].vertCoords, outVerts[j].vertCoords );
			const float facing = DotProduct( verts[i].normal, outVerts[j].normal );

			if ( facing > -0.3f && ( distance < closest || ( distance == closest && facing > bestFacing ) ) ) {	// not the other side of a sheet
				closest = distance;
				bestFacing = facing;
				best = j;
			}
		}
		for ( int j = 0; best >= 0 && j < out.numVerts; j++ ) {
			if ( sameCorner( best, j ) ) {
				VectorAdd( normals[j].data(), verts[i].normal, normals[j].data() );
			}
		}
	}

	const auto oldFaceNormals = R_FaceNormals( verts, in->numVerts, (const int *)( (const byte *)in + in->ofsTriangles ), in->numTriangles * 3 );
	const auto faceNormals = R_FaceNormals( outVerts, out.numVerts, (const int *)( (const byte *)surface + out.ofsTriangles ), indexes.size() );

	for ( int i = 0; i < out.numVerts; i++ ) {
		vec3_t normal = { normals[i][0], normals[i][1], normals[i][2] };
		vec3_t faceNormal = {}, oldFaceNormal = {};

		for ( int j = 0; j < out.numVerts; j++ ) {
			if ( sameCorner( i, j ) ) {
				VectorAdd( faceNormal, faceNormals[j].data(), faceNormal );
				VectorAdd( oldFaceNormal, oldFaceNormals[used[j]].data(), oldFaceNormal );
			}
		}

		if ( VectorNormalize( normal ) <= 0.0f ) {
			VectorCopy( outVerts[i].normal, normal );
		}
		VectorNormalize( oldFaceNormal );
		if ( VectorNormalize( faceNormal ) > 0.0f && DotProduct( normal, faceNormal ) < 0.3f
			&& DotProduct( verts[used[i]].normal, oldFaceNormal ) >= 0.3f ) {	// from a narrow side that is gone
			VectorCopy( faceNormal, normal );
		}
		VectorCopy( normal, outVerts[i].normal );
	}
	return surface;
}

void R_SimplifyModel( model_t *mod ) {
	const mdxmHeader_t	*mdxm = mod->mdxm;
	body_t				body;
	vec3_t				mins, maxs;

	if ( !r_potato->integer || mod->type != MOD_MDXM || mod->simpleTried || mdxm->numLODs < 1 || mdxm->numSurfaces > SIMPLIFY_MAX_SURFACES ) {
		return;
	}
	mod->simpleTried = qtrue;

	const int source = std::min( 1, mdxm->numLODs - 1 );	// the full level isn't drawn when there are others

	ClearBounds( mins, maxs );
	body.firstVerts.resize( mdxm->numSurfaces, -1 );
	for ( int i = 0; i < mdxm->numSurfaces; i++ ) {
		const mdxmSurface_t	*surface = (const mdxmSurface_t *)G2_FindSurface( mod, i, source );
		const mdxmVertex_t	*verts = R_SurfaceVerts( surface );
		const int			*triangles = (const int *)( (const byte *)surface + surface->ofsTriangles );

		if ( !surface->numTriangles || !R_IsBodySurface( mdxm, i ) ) {
			continue;
		}
		if ( surface->numVerts < 0 || (unsigned)surface->numBoneReferences > 32 ) {
			return;	// broken file
		}
		body.firstVerts[i] = (int)body.surfaceNums.size();
		for ( int j = 0; j < surface->numVerts; j++ ) {
			if ( Q_isnan( verts[j].vertCoords[0] + verts[j].vertCoords[1] + verts[j].vertCoords[2] ) ) {
				return;
			}
			body.xyz.push_back( { verts[j].vertCoords[0], verts[j].vertCoords[1], verts[j].vertCoords[2] } );
			body.surfaceNums.push_back( i );
			AddPointToBounds( verts[j].vertCoords, mins, maxs );
		}
		for ( int j = 0; j < surface->numTriangles * 3; j++ ) {
			if ( (unsigned)triangles[j] >= (unsigned)surface->numVerts ) {
				return;
			}
			body.indexes.push_back( body.firstVerts[i] + triangles[j] );
		}
	}
	if ( body.indexes.size() < SIMPLIFY_MIN_TRIANGLES * 3 ) {
		return;
	}

	const int	numVerts = (int)body.surfaceNums.size();
	const float	size = std::max( { maxs[0] - mins[0], maxs[1] - mins[1], maxs[2] - mins[2] } );
	const float	maxError = SIMPLIFY_ERROR * std::min( 1.0f, size / SIMPLIFY_FULL_SIZE );

	R_JoinSeams( body );

	std::vector<unsigned int> simple( body.indexes.size() );
	simple.resize( meshopt_simplify( simple.data(), body.indexes.data(), body.indexes.size(), body.xyz[0].data(), numVerts, sizeof( body.xyz[0] ),
		SIMPLIFY_TARGET * 3, maxError, meshopt_SimplifyErrorAbsolute, nullptr ) );

	std::vector<std::vector<int>>	indexes( mdxm->numSurfaces );
	std::vector<bool>				used( numVerts );
	for ( unsigned int index : simple ) {
		const int surfaceNum = body.surfaceNums[index];
		indexes[surfaceNum].push_back( index - body.firstVerts[surfaceNum] );
		used[index] = true;
	}

	// it stands in for the levels it is clearly lighter than
	const int numSimpleVerts = (int)std::count( used.begin(), used.end(), true );
	while ( mod->numSimpleLods < mdxm->numLODs && numSimpleVerts * 5 < R_CountVerts( mod, mod->numSimpleLods ) * 4 ) {
		mod->numSimpleLods++;
	}
	if ( mod->numSimpleLods <= source ) {
		mod->numSimpleLods = 0;
		return;
	}

	mod->simpleSurfaces = (mdxmSurface_t **)Hunk_Alloc( mdxm->numSurfaces * sizeof( mdxmSurface_t * ), h_low );
	for ( int i = 0; i < mdxm->numSurfaces; i++ ) {
		if ( !indexes[i].empty() ) {
			mod->simpleSurfaces[i] = R_BuildSurface( (const mdxmSurface_t *)G2_FindSurface( mod, i, source ), indexes[i] );
		}
	}
}
