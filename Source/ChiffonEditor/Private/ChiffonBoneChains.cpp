#include "ChiffonBoneChains.h"
#include "ChiffonCookGeometry.h"
#include "ChiffonCooker.h"
#include "ChiffonDeformer.h"
#include "Engine/SkeletalMesh.h"
#include "Kismet/KismetSystemLibrary.h"
#include "ScopedTransaction.h"
#include "UObject/Package.h"

namespace ChiffonBoneChains
{
namespace
{
constexpr float MinWeight = 0.05f;
constexpr int32 MinVertices = 8;

bool ContainsAny(const FString& Name, std::initializer_list<const TCHAR*> Words)
{
	for (const TCHAR* Word : Words)
		if (Name.Contains(Word)) return true;
	return false;
}

bool IsAnatomy(const FString& Name)
{
	// Match limb names at the end so that e.g. HeadRibbon and LowerArmSleeve remain eligible.
	FString Stem = Name;
	for (const TCHAR* Suffix : {TEXT("_l"), TEXT("_r"), TEXT(".l"), TEXT(".r")})
		Stem.RemoveFromEnd(Suffix);
	while (!Stem.IsEmpty() && (FChar::IsDigit(Stem[Stem.Len()-1]) || Stem.EndsWith(TEXT("_")))) Stem.LeftChopInline(1);
	for (const TCHAR* End : {TEXT("hips"), TEXT("_hip"), TEXT("pelvis"), TEXT("spine"), TEXT("chest"), TEXT("neck"), TEXT("head"),
		TEXT("clavicle"), TEXT("shoulder"), TEXT("upperarm"), TEXT("lowerarm"), TEXT("forearm"), TEXT("hand"),
		TEXT("thigh"), TEXT("calf"), TEXT("shin"), TEXT("foot"), TEXT("ankle"), TEXT("wrist")})
		if (Stem.EndsWith(End)) return true;
	return false;
}

bool ExcludedSubtree(const FString& Name)
{
	return ContainsAny(Name, {TEXT("breast"), TEXT("bust"), TEXT("mune"), TEXT("oppai"), TEXT("nipple"),
		TEXT("eye"), TEXT("jaw"), TEXT("teeth"), TEXT("tongue"), TEXT("brow"), TEXT("lip"), TEXT("cheek"),
		TEXT("finger"), TEXT("thumb"), TEXT("index"), TEXT("middle"), TEXT("ringfinger"), TEXT("handring"), TEXT("pinky"), TEXT("little"),
		TEXT("toe"), TEXT("twist"), TEXT("_roll")}) || Name.StartsWith(TEXT("ik_")) || Name.StartsWith(TEXT("vb_"))
		|| Name.StartsWith(TEXT("col_")) || Name == TEXT("face") || Name == TEXT("ear");
}

struct FBranch
{
	int32 Parent = INDEX_NONE;
	TArray<int32> Bones;
	TArray<int32> Vertices;
	TArray<FName> Slots;
	FString Region;
	float Length = 0;
	int32 Depth = 0;
};

FString RegionName(const FString& Root, const FString& Parent, const FVector3f& Direction)
{
	if (Root.Contains(TEXT("hair")) || Parent.Contains(TEXT("hair")) || (Parent.EndsWith(TEXT("head")) && !ContainsAny(Root, {TEXT("ear"), TEXT("ribbon"), TEXT("hat"), TEXT("bow")})))
	{
		if (Root.Contains(TEXT("front"))) return TEXT("Hair Front");
		if (ContainsAny(Root, {TEXT("back"), TEXT("pony")})) return TEXT("Hair Back");
		if (ContainsAny(Root, {TEXT("top"), TEXT("ahoge")})) return TEXT("Hair Top");
		if (Root.Contains(TEXT("left"))) return TEXT("Hair Side L");
		if (Root.Contains(TEXT("right"))) return TEXT("Hair Side R");
		if (Direction.Z > Direction.Size2D()) return TEXT("Hair Top");
		if (FMath::Abs(Direction.Y) > FMath::Abs(Direction.X)) return Direction.Y < 0 ? TEXT("Hair Side L") : TEXT("Hair Side R");
		return Direction.X >= 0 ? TEXT("Hair Front") : TEXT("Hair Back");
	}
	for (const TCHAR* Part : {TEXT("Skirt"), TEXT("Cape"), TEXT("Ribbon"), TEXT("Sleeve"), TEXT("Tail"), TEXT("Coat")})
		if (Root.Contains(Part) || Parent.Contains(Part)) return Part;
	return Root;
}

bool ReadClaimed(UChiffonDeformer* Deformer, const FChiffonCookMesh& Mesh, TBitArray<>& Claimed, FString& Error)
{
	UChiffonCookCache* Inputs = NewObject<UChiffonCookCache>();
	Inputs->BodyMesh = Deformer->BodyMesh;
	Inputs->BodyLOD = Deformer->BodyLOD;
	Inputs->BodyToCloth = Deformer->BodyToCloth;
	FChiffonCookMesh Body;
	bool bBody = false;
	if (!FChiffonCooker::ReadBody(*Inputs, Body, bBody, Error)) return false;
	TArray<UChiffonSetting*> Settings;
	for (UChiffonSetting* Card : Deformer->Settings) Settings.Add(Card);
	FChiffonCookedData Data;
	if (!FChiffonCooker::Cook(Mesh, bBody ? &Body : nullptr, Settings, Deformer->WeldTolerance, Data, Error, true, nullptr, false)) return false;
	for (int32 V = 0; V < Data.RenderToParticle.Num(); ++V) Claimed[V] = Data.RenderToParticle[V] != INDEX_NONE;
	for (const auto& Follow : Data.Followers) Claimed[Follow.Vertices.X] = true;
	return true;
}
}

bool Detect(UChiffonDeformer* Deformer, EChiffonChainGrouping Grouping, bool bSkipClaimed, int32 Minimum,
	TArray<FSelection>& Out, FString& Error)
{
	Out.Reset();
	if (!IsValid(Deformer) || !Deformer->Mesh || Minimum < 1 || Grouping > EChiffonChainGrouping::PerChain)
	{
		Error = TEXT("Select a deformer with a mesh, a valid grouping and a positive minimum chain length.");
		return false;
	}
	for (UChiffonSetting* Card : Deformer->Settings)
		if (!IsValid(Card) || Card->GetOuter() != Deformer) { Error = TEXT("Invalid existing swing."); return false; }
	const int32* FirstLOD = Deformer->LODs.FindByPredicate([](int32 LOD) { return LOD >= 0; });
	FChiffonCookMesh Mesh;
	if (!FChiffonCooker::ReadMesh(Deformer->Mesh, FirstLOD ? *FirstLOD : 0, Mesh, Error)) return false;
	TBitArray<> Claimed(false, Mesh.Vertices.Num());
	if (bSkipClaimed && !Deformer->Settings.IsEmpty() && !ReadClaimed(Deformer, Mesh, Claimed, Error)) return false;

	const int32 N = Mesh.BoneNames.Num();
	TArray<int32> Children, WeightCount, Owner, Depth;
	TArray<float> Distance;
	Children.Init(0, N); WeightCount.Init(0, N); Owner.Init(INDEX_NONE, N); Depth.Init(0, N); Distance.Init(0, N);
	TBitArray<> Core(false, N), Blocked(false, N);
	for (const auto& Vertex : Mesh.Vertices)
		for (const auto& W : Vertex.Weights)
			if (W.Value > 0 && WeightCount.IsValidIndex(W.Key)) ++WeightCount[W.Key];
	for (int32 B = 0; B < N; ++B)
	{
		const int32 Parent = Mesh.BoneParents[B];
		if (Parent != INDEX_NONE) ++Children[Parent];
		const FString Name = Mesh.BoneNames[B].ToString();
		Blocked[B] = ExcludedSubtree(Name) || (Parent != INDEX_NONE && Blocked[Parent]);
		if (IsAnatomy(Name) || Parent == INDEX_NONE)
			for (int32 A = B; A != INDEX_NONE && !Core[A]; A = Mesh.BoneParents[A]) Core[A] = true;
	}

	// Pelvis/spine/chest attachment points along the same torso may share a continuous garment.
	TArray<int32> AttachmentFamily;
	AttachmentFamily.SetNum(N);
	auto IsTorso = [&](int32 Bone)
	{
		return Core[Bone] && ContainsAny(Mesh.BoneNames[Bone].ToString(), {TEXT("hips"), TEXT("pelvis"), TEXT("spine"), TEXT("chest")});
	};
	for (int32 B = 0; B < N; ++B)
	{
		const int32 P = Mesh.BoneParents[B];
		AttachmentFamily[B] = P != INDEX_NONE && IsTorso(B) && IsTorso(P) ? AttachmentFamily[P] : B;
	}

	TArray<FBranch> Branches;
	for (int32 B = 0; B < N; ++B)
	{
		if (Core[B] || Blocked[B]) continue;
		const int32 P = Mesh.BoneParents[B];
		// A weighted hair/skirt root still belongs to the attachment. Its child chains get independent pin fades.
		if (Owner[P] == INDEX_NONE && Children[B] > 1 && (!WeightCount[B] || Mesh.BoneNames[B].ToString().EndsWith(TEXT("root")))) continue;
		int32 Id = Owner[P];
		if (Id == INDEX_NONE)
		{
			Id = Branches.AddDefaulted();
			Branches[Id].Parent = P;
		}
		Owner[B] = Id;
		FBranch& Branch = Branches[Id];
		Branch.Bones.Add(B);
		Depth[B] = Owner[P] == Id ? Depth[P] + 1 : 1;
		Distance[B] = Owner[P] == Id ? Distance[P] + FVector3f::Distance(Mesh.BonePositions[B], Mesh.BonePositions[P]) : 0;
		Branch.Depth = FMath::Max(Branch.Depth, Depth[B]);
	}
	for (int32 V = 0; V < Mesh.Vertices.Num(); ++V)
	{
		const auto& Vertex = Mesh.Vertices[V];
		if (Claimed[V] || !Vertex.bEnabled) continue;
		TMap<int32, float, TInlineSetAllocator<8>> Weights;
		for (const auto& W : Vertex.Weights)
		{
			const int32 Id = Owner[W.Key];
			if (Id == INDEX_NONE) continue;
			Weights.FindOrAdd(Id) += W.Value;
			if (W.Value >= MinWeight)
				Branches[Id].Length = FMath::Max(Branches[Id].Length, Distance[W.Key] + FVector3f::Distance(Vertex.Position, Mesh.BonePositions[W.Key]));
		}
		for (const auto& W : Weights)
		{
			if (W.Value < MinWeight) continue;
			FBranch& Branch = Branches[W.Key];
			Branch.Vertices.Add(V);
			Branch.Slots.AddUnique(Vertex.MaterialSlot);
		}
	}
	Branches.RemoveAll([Minimum](const FBranch& B) { return B.Depth < Minimum || B.Vertices.Num() < MinVertices; });
	ChiffonCook::FUnionFind Groups(Branches.Num());
	TArray<int32> Weld;
	if (Grouping == EChiffonChainGrouping::ByRegionAndConnectivity && !FChiffonCooker::BuildWeldMap(Mesh, Deformer->WeldTolerance, Weld, Error)) return false;
	// Connect adjacent accessory vertices, never bridge through the unselected body surface.
	TMultiMap<int32, int32> AtWeld;
	for (int32 I = 0; I < Branches.Num(); ++I)
	{
		FBranch& B = Branches[I];
		const FString Root = Mesh.BoneNames[B.Bones[0]].ToString();
		FVector3f Center = FVector3f::ZeroVector;
		for (int32 V : B.Vertices)
		{
			Center += Mesh.Vertices[V].Position;
			if (!Weld.IsEmpty()) AtWeld.AddUnique(Weld[V], I);
		}
		B.Region = RegionName(Root, Mesh.BoneNames[B.Parent].ToString(), Center / float(B.Vertices.Num()) - Mesh.BonePositions[B.Parent]);
		B.Slots.Sort(FNameLexicalLess());
		for (int32 J = 0; J < I; ++J)
		{
			const FBranch& A = Branches[J];
			if (A.Parent != B.Parent) continue;
			if ((Grouping == EChiffonChainGrouping::ByParentAndMaterial && A.Slots == B.Slots)
				|| (Grouping == EChiffonChainGrouping::ByRegionAndConnectivity && A.Region == B.Region && B.Region.StartsWith(TEXT("Hair "))))
				Groups.Join(I, J);
		}
	}
	if (!Weld.IsEmpty())
	{
		for (const auto& Entry : AtWeld)
			for (auto Other = AtWeld.CreateConstKeyIterator(Entry.Key); Other; ++Other)
				if (AttachmentFamily[Branches[Entry.Value].Parent] == AttachmentFamily[Branches[Other.Value()].Parent])
					Groups.Join(Entry.Value, Other.Value());
		for (const FIntVector& Tri : Mesh.Triangles)
			for (int32 K = 0; K < 3; ++K)
				for (auto A = AtWeld.CreateConstKeyIterator(Weld[Tri[K]]); A; ++A)
					for (auto B = AtWeld.CreateConstKeyIterator(Weld[Tri[(K+1)%3]]); B; ++B)
						if (AttachmentFamily[Branches[A.Value()].Parent] == AttachmentFamily[Branches[B.Value()].Parent])
							Groups.Join(A.Value(), B.Value());
	}
	TMap<int32, int32> Rows;
	for (int32 I = 0; I < Branches.Num(); ++I)
	{
		const FBranch& B = Branches[I];
		const int32 Root = Groups.Find(I);
		if (!Rows.Contains(Root)) Rows.Add(Root, Out.AddDefaulted());
		FSelection& Row = Out[Rows[Root]];
		auto& C = Row.Card;
		if (C.ChainCount == 0)
		{
			C.SuggestedName = Grouping == EChiffonChainGrouping::PerChain ? Mesh.BoneNames[B.Bones[0]].ToString() : B.Region;
			C.AttachmentParentBone = Mesh.BoneNames[B.Parent];
			C.Grouping = Grouping;
			C.MinChainBones = Minimum;
			C.bSkipClaimedVertices = bSkipClaimed;
		}
		Row.PinBones.AddUnique(Mesh.BoneNames[B.Parent]);
		const int32 ParentOfAnchor = Mesh.BoneParents[B.Parent];
		if (ParentOfAnchor != INDEX_NONE && Core[ParentOfAnchor]) Row.PinBones.AddUnique(Mesh.BoneNames[ParentOfAnchor]);
		if (C.AttachmentParentBone != Mesh.BoneNames[B.Parent]) C.AttachmentParentBone = Mesh.BoneNames[AttachmentFamily[B.Parent]];
		++C.ChainCount;
		C.EstimatedLengthCm = FMath::Max(C.EstimatedLengthCm, B.Length);
		for (int32 Bone : B.Bones) C.ChainBones.Add(Mesh.BoneNames[Bone]);
		for (FName Slot : B.Slots) C.MaterialSlots.AddUnique(Slot);
	}
	// Match the cooker's summed selection weight after chains have been grouped.
	TArray<int32> BoneRow;
	BoneRow.Init(INDEX_NONE, N);
	for (int32 I = 0; I < Branches.Num(); ++I)
		for (int32 B : Branches[I].Bones) BoneRow[B] = Rows[Groups.Find(I)];
	for (int32 V = 0; V < Mesh.Vertices.Num(); ++V)
	{
		const auto& Vertex = Mesh.Vertices[V];
		if (Claimed[V] || !Vertex.bEnabled) continue;
		TMap<int32, float, TInlineSetAllocator<8>> Sums;
		for (const auto& W : Vertex.Weights)
			if (BoneRow[W.Key] != INDEX_NONE) Sums.FindOrAdd(BoneRow[W.Key]) += W.Value;
		for (const auto& W : Sums)
			if (W.Value >= MinWeight && Out[W.Key].Card.MaterialSlots.Contains(Vertex.MaterialSlot))
				Out[W.Key].Vertices.Add(V);
	}
	TMap<FString, int32> NameCounts;
	for (const FSelection& Row : Out) ++NameCounts.FindOrAdd(Row.Card.SuggestedName);
	for (FSelection& Row : Out)
	{
		auto& C = Row.Card;
		C.VertexCount = Row.Vertices.Num();
		C.SelectionId = FGuid(FCrc::StrCrc32(*Deformer->GetPathName()), FCrc::StrCrc32(*Deformer->Mesh->GetPathName()), Mesh.LOD,
			FCrc::MemCrc32(Row.Vertices.GetData(), Row.Vertices.Num() * sizeof(int32))).ToString();
		if (NameCounts[C.SuggestedName] > 1) C.SuggestedName = C.ChainBones[0].ToString();
	}
	return true;
}

bool Generate(UChiffonDeformer* Deformer, const TArray<FChiffonBoneChainCandidate>& Requested,
	TArray<UChiffonSetting*>& Added, FString& Error)
{
	Added.Reset();
	if (Requested.IsEmpty()) return true;
	const auto& Options = Requested[0];
	TArray<FSelection> Current;
	if (!Detect(Deformer, Options.Grouping, Options.bSkipClaimedVertices, Options.MinChainBones, Current, Error)) return false;
	TSet<int32> Seen;
	TArray<int32> SelectedRows;
	for (const auto& Request : Requested)
	{
		const int32 I = Current.IndexOfByPredicate([&](const FSelection& Row)
		{
			const auto& C = Row.Card;
			return C.SelectionId == Request.SelectionId && C.ChainBones == Request.ChainBones && C.AttachmentParentBone == Request.AttachmentParentBone
				&& C.MaterialSlots == Request.MaterialSlots && C.VertexCount == Request.VertexCount
				&& C.Grouping == Request.Grouping && C.MinChainBones == Request.MinChainBones && C.bSkipClaimedVertices == Request.bSkipClaimedVertices;
		});
		if (I == INDEX_NONE || Seen.Contains(I) || Request.SuggestedName.TrimStartAndEnd().IsEmpty())
		{
			Error = TEXT("A candidate changed, is repeated or has an empty name. Detect candidates again.");
			return false;
		}
		Seen.Add(I);
		SelectedRows.Add(I);
		Current[I].Card.SuggestedName = Request.SuggestedName.TrimStartAndEnd();
	}
	const bool bWasDirty = Deformer->GetOutermost()->IsDirty();
	FScopedTransaction Transaction(NSLOCTEXT("Chiffon", "CreateBoneChains", "Generate Chiffon Swings from Bone Chains"));
	Deformer->Modify();
	for (int32 Row : SelectedRows)
	{
		const auto& C = Current[Row].Card;
		UChiffonSetting* Swing = NewObject<UChiffonSetting>(Deformer, NAME_None, RF_Transactional);
		Swing->SwingName = C.SuggestedName;
		Swing->MaterialSlots = C.MaterialSlots;
		Swing->SelectionBones = C.ChainBones;
		Swing->MinSelectionWeight = MinWeight;
		for (const auto& Preset : UChiffonCookLibrary::GetBuiltInTuningPresets())
			if (Preset.Value.Name == TEXT("KeepShape1")) { UChiffonCookLibrary::ApplyTuningPreset(*Swing, Preset.Value); break; }
		Swing->MaxDistance = FMath::Clamp(0.8f * C.EstimatedLengthCm, 15.f, 80.f);
		Swing->MaskLayers.Reset();
		auto& Skin = Swing->MaskLayers.AddDefaulted_GetRef();
		Skin.Source = EChiffonMaskSource::SkinWeight;
		Skin.BoneNames = Current[Row].PinBones;
		Skin.WeightMin = 0.1f;
		Skin.WeightMax = 0.6f;
		Skin.bInvert = true;
		Skin.Blend = EChiffonMaskBlend::Override;
		auto& Fade = Swing->MaskLayers.AddDefaulted_GetRef();
		Fade.Source = EChiffonMaskSource::PieceRoot;
		Fade.PieceRoot = EChiffonPieceRoot::RootBone;
		Fade.RangeMin = 0.5f;
		Fade.RangeMax = FMath::Clamp(0.55f * C.EstimatedLengthCm, 3.f, 50.f);
		Deformer->Settings.Add(Swing);
		Added.Add(Swing);
	}
	// Build into fresh caches. A failure on a later LOD must preserve every previous cache.
	auto PreviousCaches = MoveTemp(Deformer->CookCaches);
	if (!UChiffonCookLibrary::BuildDeformer(Deformer, false, Error))
	{
		Deformer->CookCaches = MoveTemp(PreviousCaches);
		Deformer->Settings.SetNum(Deformer->Settings.Num() - Added.Num());
		Added.Reset();
		Transaction.Cancel();
		if (!bWasDirty) Deformer->GetOutermost()->SetDirtyFlag(false);
		return false;
	}
	UChiffonCookLibrary::InvalidateChecks();
	FPropertyChangedEvent Event(FindFProperty<FProperty>(UChiffonDeformer::StaticClass(), GET_MEMBER_NAME_CHECKED(UChiffonDeformer, Settings)));
	Deformer->PostEditChangeProperty(Event);
	UChiffonCookLibrary::RefreshComponents(Deformer);
	return true;
}
}

TArray<FChiffonBoneChainCandidate> UChiffonAutomationLibrary::DetectBoneChainCandidates(UChiffonDeformer* Deformer,
	EChiffonChainGrouping Grouping, bool bSkipClaimedVertices, int32 MinChainBones)
{
	TArray<ChiffonBoneChains::FSelection> Selections;
	FString Error;
	if (!ChiffonBoneChains::Detect(Deformer, Grouping, bSkipClaimedVertices, MinChainBones, Selections, Error))
		UKismetSystemLibrary::RaiseScriptError(Error);
	TArray<FChiffonBoneChainCandidate> Result;
	for (auto& Row : Selections) Result.Add(MoveTemp(Row.Card));
	return Result;
}

TArray<UChiffonSetting*> UChiffonAutomationLibrary::GenerateSwingsFromBoneChains(UChiffonDeformer* Deformer,
	const TArray<FChiffonBoneChainCandidate>& Candidates)
{
	TArray<UChiffonSetting*> Added;
	FString Error;
	if (!ChiffonBoneChains::Generate(Deformer, Candidates, Added, Error)) UKismetSystemLibrary::RaiseScriptError(Error);
	return Added;
}
