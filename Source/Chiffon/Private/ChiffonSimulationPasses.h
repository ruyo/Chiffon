#pragma once

#include "ChiffonSimulation.h"

/** Solver passes: the CJ_PASS value used by ChiffonSimulation.usf and the GPU stat name. */
#define CHIFFON_PASS_STATS(X) \
	X(0, Targets) X(1, Verlet) X(2, Jacobi) X(3, Gather) X(4, Colored) X(5, PinAndCapsule) X(6, Output) X(7, StoreTargets) \
	X(8, ResetLambda) X(9, Tangents) X(10, Hash) X(11, TriangleContact) X(12, LODTransfer) X(13, BodySkin) X(14, SnapshotOffsets) X(15, StoreFrameTargets) \
	X(16, StoreFrameSkin) X(17, InertiaShift) X(18, StrainLimit) X(19, RefreshFaces) X(20, ShapeColored) X(21, ShapePose) X(22, ContactBuild) X(23, ContactSolve) \
	X(24, ContactApply) X(25, ContactClamp) X(26, EdgeJacobi) X(27, EdgeContactBuild) X(28, EdgeContactSolve) X(29, EdgeCandidates) X(30, EdgeNarrowPhase) X(31, EdgeBounds) \
	X(32, EdgeBoundsRefit) X(33, StrainParticle) X(34, ShapeDistance) X(35, ShapeGather) X(36, VerletReset) X(37, ParticleFinish) X(38, CapsulePushOut) X(39, CoarseStretchDelta) \
	X(40, ProlongStretch) X(41, TipVariation) X(42, SoftPrepare) X(43, SoftIntegrate) X(44, SoftElastic) X(45, SoftInertiaShift) X(46, SoftVolumeBounds) X(47, SoftVolumeLimit) \
	X(48, SoftJacobi) X(49, SoftGather) X(50, GroupBounds) X(51, SoftViscosity) X(52, SoftViscosityApply) \
	X(53, SoftLump) X(54, SoftLumpShift) X(55, SkinNormals) X(56, SkinContact) X(57, LocalStrainConstraints) X(58, LocalStrainGather)
namespace ChiffonPass
{
	enum : int32
	{
#define CHIFFON_PASS_ID(Index, Name) Name = Index,
		CHIFFON_PASS_STATS(CHIFFON_PASS_ID)
#undef CHIFFON_PASS_ID
	};
}
static_assert(ChiffonPass::LocalStrainGather + 1 == ChiffonPassCount, "Update ChiffonPassCount with the pass list");
