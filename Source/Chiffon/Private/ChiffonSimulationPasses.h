#pragma once

#include "ChiffonSimulation.h"

/** Solver passes: the CJ_PASS value used by ChiffonSimulation.usf and the GPU stat name. */
#define CHIFFON_PASS_STATS(X) \
	X(0, Targets) X(1, Verlet) X(2, Jacobi) X(3, Gather) X(4, Colored) X(5, PinAndCapsule) \
	X(6, Output) X(7, StoreTargets) X(8, ResetLambda) X(9, Tangents) X(10, Hash) \
	X(11, TriangleContact) X(12, LODTransfer) X(13, BodySkin) X(14, SnapshotOffsets) X(15, StoreFrameTargets) X(16, StoreFrameSkin) X(17, InertiaShift) X(18, StrainLimit) X(19, RefreshFaces) X(20, EdgeContact) X(21, ShapeJacobi) X(22, ShapeColored) X(23, ShapePose) X(24, ContactBuild) X(25, ContactSolve) X(26, ContactApply) X(27, ContactClamp) X(28, EdgeJacobi) X(29, StrainJacobi) X(30, StrainGather) X(31, EdgeContactBuild) X(32, EdgeContactSolve) X(33, EdgeCandidates) X(34, EdgeNarrowPhase) X(35, EdgeBounds) X(36, EdgeBoundsRefit) X(37, StrainParticle) X(38, ShapeDistance) X(39, ShapeGather) X(40, ContactCacheCheck) X(41, ContactCacheSnapshot) X(42, RegionBounds) X(43, RegionPairs) X(44, ValidateRegions) X(45, RegionFaceBounds) X(46, VerletReset) X(47, ParticleFinish) X(48, CapsulePushOut) X(49, CoarseStretchDelta) X(50, ProlongStretch) X(51, TipVariation) X(52, SoftPrepare) X(53, SoftIntegrate) X(54, SoftElastic) X(55, SoftInertiaShift) X(56, SoftVolumeBounds) X(57, SoftVolumeLimit) X(58, SoftJacobi) X(59, SoftGather) X(60, GroupBounds) X(61, SoftViscosity) X(62, SoftViscosityApply)
namespace ChiffonPass
{
	enum : int32
	{
#define CHIFFON_PASS_ID(Index, Name) Name = Index,
		CHIFFON_PASS_STATS(CHIFFON_PASS_ID)
#undef CHIFFON_PASS_ID
	};
}
static_assert(ChiffonPass::SoftViscosityApply + 1 == ChiffonPassCount, "Update ChiffonPassCount with the pass list");
