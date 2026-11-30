#include "AtomInstancer.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "StaticMeshResources.h"
#include "Materials/MaterialInterface.h"
#include "UObject/ConstructorHelpers.h"
#include "UObject/UObjectIterator.h"
#include "HAL/IConsoleManager.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Engine/World.h"
#include "Components/SplineMeshComponent.h"
#include "GameFramework/Actor.h"
#include "EngineUtils.h"
#include "Components/LightComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "DatasetLoader.h"
#include "MolLegendWidget.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "GameFramework/PlayerController.h"

// Baseline A/B toggle via console (survives Live Coding, needs no Details checkbox):
//   unrealvis.SphereBaseline 1  -> atoms as sphere meshes (naive baseline)
//   unrealvis.SphereBaseline 0  -> atoms as impostor quads (default)
// Set it, then reload the molecule (re-select the dataset) so the instancer re-registers.
static TAutoConsoleVariable<int32> CVarSphereMesh(
	TEXT("unrealvis.SphereMesh"),
	0,
	TEXT("Mesh of the sphere baseline: 0 = /Engine/EditorMeshes/EditorSphere, 1 = /Engine/BasicShapes/Sphere. Read at the next build."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarSphereMaterial(
	TEXT("unrealvis.SphereMaterial"),
	0,
	TEXT("Material of the sphere baseline: 0 = M_Atom, 1 = the engine's BasicShapeMaterial. Read at the next build."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarSphereBaseline(
	TEXT("unrealvis.SphereBaseline"),
	0,
	TEXT("1 = render atoms as sphere meshes (baseline); 0 = impostor quads. Reload the molecule to apply."),
	ECVF_Default);

// Lighting-cost optimization toggle (the S7/R1.1 finding: dense molecular scenes are lighting-bound,
// not geometry-bound). `stat GPU` on 8B0X (93k atoms) decomposed an 86.37 ms frame into ~71 ms of
// Lumen (diffuse indirect + reflections + screen-probe gather) + ~11 ms of volumetric fog lit by
// Lumen; the atoms themselves (Basepass) cost 0.15 ms. Disabling real-time GI + volumetric fog took
// the frame to 3.26 ms (26x, ~12 -> ~250 fps) with the only fidelity loss being soft ambient GI a
// molecule does not need. This CVar packages that as one toggleable optimization, applied live:
//   unrealvis.LumenGI 1  -> real-time GI (Lumen) + volumetric fog ON  (default, full fidelity)
//   unrealvis.LumenGI 0  -> GI method None + reflections None + fog OFF (lighting-cheap)
// It drives the project-level method CVars (not r.Lumen.* internals) so "off" means the same as
// choosing GI Method = None in Project Settings, which is the honest baseline to compare against.
static void ApplyLumenGI(bool bEnabled)
{
	IConsoleManager& CM = IConsoleManager::Get();
	auto SetInt = [&CM](const TCHAR* Name, int32 Value)
	{
		if (IConsoleVariable* CV = CM.FindConsoleVariable(Name))
		{
			CV->Set(Value, ECVF_SetByConsole);
		}
	};
	// 1 = Lumen, 0 = None (both are runtime-settable scalability CVars).
	SetInt(TEXT("r.DynamicGlobalIlluminationMethod"), bEnabled ? 1 : 0);
	SetInt(TEXT("r.ReflectionMethod"), bEnabled ? 1 : 0);
	SetInt(TEXT("r.VolumetricFog"), bEnabled ? 1 : 0);
	UE_LOG(LogTemp, Display, TEXT("[UnrealVis] LumenGI %s (GI method + reflections + volumetric fog)"),
		bEnabled ? TEXT("ON") : TEXT("OFF"));
}

static void OnLumenGIChanged(IConsoleVariable* Var)
{
	ApplyLumenGI(Var->GetInt() != 0);
}

static TAutoConsoleVariable<int32> CVarLumenGI(
	TEXT("unrealvis.LumenGI"),
	1,
	TEXT("1 = real-time GI (Lumen) + volumetric fog ON (default); 0 = OFF -> lighting-cheap. ")
	TEXT("Measured 8B0X 93k: 86.37 -> 3.26 ms (26x). Applies live, no molecule reload needed."),
	FConsoleVariableDelegate::CreateStatic(&OnLumenGIChanged),
	ECVF_Default);

// Distance-culling optimization (the SetCullDistances knob, wired to console for ablation).
// The zoom A/B on 8B0X showed Lumen cost scales with on-screen molecular surface, not memory-resident
// instance count: showing the whole assembly cost 86 ms, a zoomed subset 40 ms. Frustum culling
// exploits that automatically, but culling the overview defeats the overview. Per-instance DISTANCE
// culling instead drops far context while keeping the near region full-fidelity -- exactly the
// expert "inspect a binding interface" workflow (keep the near residues lit, cull the distant bulk).
// This isolates that knob so it can be measured at a fixed camera (no zoom confound):
//   unrealvis.CullDistance 0    -> culling OFF (default; SetCullDistances(0,0) = never cull)
//   unrealvis.CullDistance N    -> cull atoms/bonds beyond N Unreal units from the camera
// Applies live to every live UAtomInstancer; no molecule reload needed.
static void ApplyCullDistance(int32 Distance)
{
	const int32 Clamped = FMath::Max(0, Distance);
	int32 NumApplied = 0;
	for (TObjectIterator<UAtomInstancer> It; It; ++It)
	{
		UAtomInstancer* Instancer = *It;
		// Skip the class-default object and any instancer not in a live world (editor preview / GC).
		if (!Instancer || Instancer->IsTemplate() || !IsValid(Instancer) || !Instancer->GetWorld())
		{
			continue;
		}
		Instancer->SetCullDistance(Clamped, Clamped);
		++NumApplied;
	}
	UE_LOG(LogTemp, Display, TEXT("[UnrealVis] CullDistance %s (%d units) applied to %d instancer(s)"),
		Clamped > 0 ? TEXT("ON") : TEXT("OFF"), Clamped, NumApplied);
}

static void OnCullDistanceChanged(IConsoleVariable* Var)
{
	ApplyCullDistance(Var->GetInt());
}

static TAutoConsoleVariable<int32> CVarCullDistance(
	TEXT("unrealvis.CullDistance"),
	0,
	TEXT("0 = distance culling OFF (default). N > 0 = cull atoms/bonds beyond N Unreal units from ")
	TEXT("the camera. Applies live to every UAtomInstancer; use at a fixed camera to isolate the ")
	TEXT("distance-cull delta from the zoom/frustum confound."),
	FConsoleVariableDelegate::CreateStatic(&OnCullDistanceChanged),
	ECVF_Default);

UAtomInstancer::UAtomInstancer()
{
	PrimaryComponentTick.bCanEverTick = false;

	// Defaults (overridable in the Blueprint details).
	// Base mesh is the engine Plane: 2 tris, clean UV0 in 0..1 (the impostor WPO
	// reads TexCoord[0] to place the billboard corners, so the UV layout must be a
	// single 0..1 quad — a Cube's per-face/atlas UVs break that). Plane bounds are a
	// sphere of radius ~70, non-degenerate, so frustum culling is fine.
	static ConstructorHelpers::FObjectFinder<UStaticMesh> QuadFinder(TEXT("/Engine/BasicShapes/Plane.Plane"));
	if (QuadFinder.Succeeded())
	{
		QuadMesh = QuadFinder.Object;
	}
	static ConstructorHelpers::FObjectFinder<UMaterialInterface> AtomMatFinder(TEXT("/Game/Assets/Materials/M_AtomImpostor.M_AtomImpostor"));
	if (AtomMatFinder.Succeeded())
	{
		AtomMaterial = AtomMatFinder.Object;
	}
	// Baseline A/B assets: the naive sphere mesh + its standard material. Same instancing path,
	// swapped in when bBaselineSphereMode is on, so the sphere-vs-impostor comparison is apples-to-apples.
	static ConstructorHelpers::FObjectFinder<UStaticMesh> SphereFinder(TEXT("/Engine/EditorMeshes/EditorSphere.EditorSphere"));
	if (SphereFinder.Succeeded())
	{
		SphereMesh = SphereFinder.Object;
	}
	static ConstructorHelpers::FObjectFinder<UMaterialInterface> SphereMatFinder(TEXT("/Game/Assets/Materials/M_Atom.M_Atom"));
	if (SphereMatFinder.Succeeded())
	{
		SphereMaterial = SphereMatFinder.Object;
	}
	// M_BondImpostor may not exist yet — guard so the constructor stays quiet.
	static ConstructorHelpers::FObjectFinder<UMaterialInterface> BondMatFinder(TEXT("/Game/Assets/Materials/M_BondImpostor.M_BondImpostor"));
	if (BondMatFinder.Succeeded())
	{
		BondMaterial = BondMatFinder.Object;
	}

	AtomISM = CreateDefaultSubobject<UHierarchicalInstancedStaticMeshComponent>(TEXT("AtomISM"));
	AtomISM->SetupAttachment(this);
	AtomISM->SetMobility(EComponentMobility::Movable);
	// Impostors are visual only: the Plane base mesh ships with simple collision, so
	// 1894 instances would form an invisible shell the pawn cannot enter. Disable it.
	AtomISM->SetCollisionProfileName(TEXT("NoCollision"));
	AtomISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	// 7 floats: [0]=radius, [1..3]=RGB, [4..6]=world-space centre.
	// The impostor material reads the centre from custom data (identical value in
	// the vertex AND pixel shader) rather than Object Position, which for an ISM
	// returns the whole component's origin -> all billboards would collapse to one.
	AtomISM->NumCustomDataFloats = 7;
	if (QuadMesh)
	{
		AtomISM->SetStaticMesh(QuadMesh);
	}
	if (AtomMaterial)
	{
		AtomISM->SetMaterial(0, AtomMaterial);
	}

	BondISM = CreateDefaultSubobject<UHierarchicalInstancedStaticMeshComponent>(TEXT("BondISM"));
	BondISM->SetupAttachment(this);
	BondISM->SetMobility(EComponentMobility::Movable);
	BondISM->SetCollisionProfileName(TEXT("NoCollision"));
	BondISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	BondISM->NumCustomDataFloats = 10;
	if (QuadMesh)
	{
		BondISM->SetStaticMesh(QuadMesh);
	}
	if (BondMaterial)
	{
		BondISM->SetMaterial(0, BondMaterial);
	}
}

void UAtomInstancer::OnRegister()
{
	Super::OnRegister();
	// Runs before BeginPlay / before the Blueprint adds atoms, so the HISM has the right mesh
	// (sphere baseline vs impostor quad) in place before any instance is created.
	ApplyRepresentation();
}

void UAtomInstancer::ApplyRepresentation()
{
	if (!AtomISM)
	{
		return;
	}
	// The CVar is the sole authority (the bBaselineSphereMode bool is ignored — Live Coding never
	// exposed it in Details and it got stuck serialized true; the CVar sidesteps all of that).
	bSphereActive = (CVarSphereBaseline.GetValueOnGameThread() != 0);
	if (bSphereActive)
	{
		// 30 Nov 2026: EditorSphere is editor content and, in a -game session, the instances built from it
		// drew nothing at all (scale and position checked, BasicShapeMaterial too). Mesh 1 is the engine's
		// BasicShapes/Sphere, which ships with the game content. The log states the triangles of LOD0, the
		// number the impostor cell reports.
		if (CVarSphereMesh.GetValueOnGameThread() == 1)
		{
			if (UStaticMesh* Basic = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere")))
			{
				SphereMesh = Basic;
			}
		}
		if (SphereMesh)
		{
			AtomISM->SetStaticMesh(SphereMesh);
			const FStaticMeshRenderData* RD = SphereMesh->GetRenderData();
			UE_LOG(LogTemp, Display, TEXT("[AtomInstancer] sphere mesh %s: %d LOD(s), LOD0 %d triangles"),
				*SphereMesh->GetName(), RD ? RD->LODResources.Num() : 0,
				(RD && RD->LODResources.Num() > 0) ? RD->LODResources[0].GetNumTriangles() : 0);
		}
		// Diagnosis of 30 Nov 2026: with M_Atom the sphere baseline drew no atom at all. Material 1 is the
		// engine's BasicShapeMaterial, which reads no custom data, so it tells the material apart from the
		// mesh, the scale and the culling.
		UMaterialInterface* Mat = SphereMaterial;
		if (CVarSphereMaterial.GetValueOnGameThread() == 1)
		{
			Mat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
		}
		if (Mat) { AtomISM->SetMaterial(0, Mat); }
		UE_LOG(LogTemp, Display, TEXT("[AtomInstancer] Baseline SPHERE mode (mesh=%s, material=%s)"),
			SphereMesh ? *SphereMesh->GetName() : TEXT("<none>"), Mat ? *Mat->GetName() : TEXT("<none>"));
	}
	else
	{
		if (QuadMesh)     { AtomISM->SetStaticMesh(QuadMesh); }
		if (AtomMaterial) { AtomISM->SetMaterial(0, AtomMaterial); }
		UE_LOG(LogTemp, Display, TEXT("[AtomInstancer] Impostor QUAD mode"));
	}
}

void UAtomInstancer::ResetInstances()
{
	if (AtomISM)
	{
		AtomISM->ClearInstances();
	}
	if (BondISM)
	{
		BondISM->ClearInstances();
	}

	// Everything the band caches is indexed by instance, so it MUST die with the instances.
	// Surviving arrays would silently re-align the scalar onto a different molecule -- the band
	// would still draw, still look plausible, and be coloured by the previous structure.
	AtomScalars.Reset();
	SortedScalars.Reset();
	bSortedScalarsDirty = true;
	bScalarFromSpawner = false;
	AtomRadii.Reset();
	AtomCentres.Reset();
	BondRadii.Reset();
	BondEndpointA.Reset();
	BondEndpointB.Reset();
	bBondMapBuilt = false;
	LegacyBonds.Reset();
	LegacyBondA.Reset();
	LegacyBondB.Reset();
	bLegacyBondMapBuilt = false;
	bBandActive = false;
	ScalarSourceInfo.Reset();
}

/**
 * Radius of a sphere MESH, in mesh units.
 *
 * Deliberately NOT FBoxSphereBounds::SphereRadius. That field is normally built from the vertex cloud
 * (StaticMeshBuilder.cpp:1093, max |v - centre|), which for a sphere IS the radius -- but as soon as the
 * asset carries a positive or negative bounds extension the engine recomputes it as |BoxExtent|
 * (StaticMesh.cpp:5505), i.e. sqrt(3) x the radius, and every baseline sphere would come out 1.73x too
 * small with nothing in the log to say so. The box half-extent is the radius under both paths, so the
 * A/B against the impostor keeps comparing equal screen area, which is the only thing that makes it an A/B.
 */
static float SphereMeshRadius(const UStaticMesh* Mesh)
{
	return Mesh ? (float)Mesh->GetBounds().BoxExtent.GetMax() : 0.f;
}

int32 UAtomInstancer::AddAtom(const FVector& WorldPosition, float Radius, const FLinearColor& Color, float Scalar)
{
	if (!AtomISM)
	{
		return INDEX_NONE;
	}

	// Re-read the representation at the start of a fresh build so `unrealvis.SphereBaseline`
	// set from the console takes effect on the next spawn, without needing a level reload.
	if (AtomISM->GetInstanceCount() == 0)
	{
		ApplyRepresentation();
	}

	FTransform T;
	T.SetLocation(WorldPosition);
	if (bSphereActive && SphereMesh)
	{
		// Scale the sphere so its world radius equals the atom radius (== the impostor billboard
		// radius), so the two modes cover the same screen area -> the A/B compares like with like.
		const float MeshRadius = SphereMeshRadius(SphereMesh);
		const float Scale = (MeshRadius > KINDA_SMALL_NUMBER) ? (Radius / MeshRadius) : Radius;
		T.SetScale3D(FVector(Scale));
		if (AtomISM->GetInstanceCount() == 0)
		{
			UE_LOG(LogTemp, Display, TEXT("[AtomInstancer] sphere baseline, first atom: mesh radius %.3f, atom radius %.3f, "
				"scale %.5f, mesh bounds %s, at %s"), MeshRadius, Radius, Scale, *SphereMesh->GetBounds().ToString(),
				*WorldPosition.ToString());
		}
	}
	const int32 Idx = AtomISM->AddInstance(T, /*bWorldSpace=*/true);

	AtomISM->SetCustomDataValue(Idx, 0, Radius, false);
	AtomISM->SetCustomDataValue(Idx, 1, Color.R, false);
	AtomISM->SetCustomDataValue(Idx, 2, Color.G, false);
	AtomISM->SetCustomDataValue(Idx, 3, Color.B, false);
	AtomISM->SetCustomDataValue(Idx, 4, WorldPosition.X, false);
	AtomISM->SetCustomDataValue(Idx, 5, WorldPosition.Y, false);
	AtomISM->SetCustomDataValue(Idx, 6, WorldPosition.Z, /*bMarkRenderStateDirty=*/true);

	// Cached so the band can hide an atom by zeroing its radius and put the exact authored value
	// back afterwards. Reading it off the HISM instead would work, but not once the band has
	// already overwritten it -- the cache is what makes hiding reversible rather than destructive.
	check(Idx == AtomRadii.Num());
	AtomRadii.Add(Radius);
	AtomCentres.Add(WorldPosition);
	AtomScalars.Add(Scalar);
	bSortedScalarsDirty = true;
	// The spawner is authoritative the moment it passes anything non-zero: it knows exactly which
	// records it turned into instances, which no after-the-fact re-read of the file can recover.
	bScalarFromSpawner |= (Scalar != 0.f);
	bBondMapBuilt = false;
	return Idx;
}

int32 UAtomInstancer::AddBond(const FVector& Start, const FVector& End, float Radius, const FLinearColor& Color)
{
	if (!BondISM)
	{
		return INDEX_NONE;
	}

	FTransform T;
	T.SetLocation((Start + End) * 0.5f);
	const int32 Idx = BondISM->AddInstance(T, /*bWorldSpace=*/true);

	BondISM->SetCustomDataValue(Idx, 0, Radius, false);
	BondISM->SetCustomDataValue(Idx, 1, Color.R, false);
	BondISM->SetCustomDataValue(Idx, 2, Color.G, false);
	BondISM->SetCustomDataValue(Idx, 3, Color.B, false);
	BondISM->SetCustomDataValue(Idx, 4, Start.X, false);
	BondISM->SetCustomDataValue(Idx, 5, Start.Y, false);
	BondISM->SetCustomDataValue(Idx, 6, Start.Z, false);
	BondISM->SetCustomDataValue(Idx, 7, End.X, false);
	BondISM->SetCustomDataValue(Idx, 8, End.Y, false);
	BondISM->SetCustomDataValue(Idx, 9, End.Z, /*bMarkRenderStateDirty=*/true);

	check(Idx == BondRadii.Num());
	BondRadii.Add(Radius);
	bBondMapBuilt = false;
	return Idx;
}

void UAtomInstancer::SetCullDistance(int32 StartCull, int32 EndCull)
{
	if (AtomISM)
	{
		AtomISM->SetCullDistances(StartCull, EndCull);
	}
	if (BondISM)
	{
		BondISM->SetCullDistances(StartCull, EndCull);
	}
}

// =================================================================================================
// PER-ATOM SCALAR + BAND
// =================================================================================================

namespace UnrealVisPdb
{
	/**
	 * Which records a spawner might have turned into atoms. We do not know which one the Blueprint
	 * used -- it never told us -- so the loader tries them all and accepts the one that reproduces
	 * the instance count exactly. Order matters only for reporting.
	 */
	enum class EFilter : uint8
	{
		AtomHetatm,
		AtomOnly,
		AtomHetatmNoH,
		AtomOnlyNoH,
		AtomHetatmNoWater,
		Count
	};

	const TCHAR* Label(EFilter F)
	{
		switch (F)
		{
		case EFilter::AtomHetatm:			return TEXT("ATOM+HETATM");
		case EFilter::AtomOnly:				return TEXT("ATOM only");
		case EFilter::AtomHetatmNoH:		return TEXT("ATOM+HETATM, no H");
		case EFilter::AtomOnlyNoH:			return TEXT("ATOM only, no H");
		case EFilter::AtomHetatmNoWater:	return TEXT("ATOM+HETATM, no water");
		default:							return TEXT("?");
		}
	}

	// PDB v3.3 fixed-column layout, converted to 0-based [start, len).
	// Getting these wrong does not throw: it silently yields a column of zeros, which is exactly what
	// a degenerate B-factor field also looks like. Hence the explicit constants.
	constexpr int32 RecordStart = 0,  RecordLen = 6;
	constexpr int32 ResNameStart = 17, ResNameLen = 3;
	constexpr int32 OccStart = 54,     OccLen = 6;
	constexpr int32 BetaStart = 60,    BetaLen = 6;
	constexpr int32 ElementStart = 76, ElementLen = 2;

	FString Field(const FString& Line, int32 Start, int32 Len)
	{
		if (Line.Len() <= Start)
		{
			return FString();
		}
		return Line.Mid(Start, FMath::Min(Len, Line.Len() - Start)).TrimStartAndEnd();
	}

	bool Passes(const FString& Line, EFilter F)
	{
		const FString Record = Field(Line, RecordStart, RecordLen);
		const bool bIsAtom = Record == TEXT("ATOM");
		const bool bIsHet  = Record == TEXT("HETATM");
		if (!bIsAtom && !bIsHet)
		{
			return false;
		}

		const FString Element = Field(Line, ElementStart, ElementLen).ToUpper();
		const FString ResName = Field(Line, ResNameStart, ResNameLen).ToUpper();
		const bool bHydrogen = Element == TEXT("H") || Element == TEXT("D");
		const bool bWater    = ResName == TEXT("HOH") || ResName == TEXT("WAT") || ResName == TEXT("DOD");

		switch (F)
		{
		case EFilter::AtomHetatm:			return true;
		case EFilter::AtomOnly:				return bIsAtom;
		case EFilter::AtomHetatmNoH:		return !bHydrogen;
		case EFilter::AtomOnlyNoH:			return bIsAtom && !bHydrogen;
		case EFilter::AtomHetatmNoWater:	return !bWater;
		default:							return false;
		}
	}

	/** Collects the scalar in file order. Unparsable values become 0 but still occupy a slot, so a
	 *  malformed line can never shift every atom after it onto the wrong scalar. */
	void Collect(const TArray<FString>& Lines, EFilter F, bool bOccupancy, TArray<float>& Out)
	{
		Out.Reset();
		const int32 Start = bOccupancy ? OccStart : BetaStart;
		const int32 Len   = bOccupancy ? OccLen   : BetaLen;
		for (const FString& Line : Lines)
		{
			if (!Passes(Line, F))
			{
				continue;
			}
			const FString Raw = Field(Line, Start, Len);
			Out.Add(Raw.IsEmpty() ? 0.f : FCString::Atof(*Raw));
		}
	}
}

void UAtomInstancer::EnsureSortedScalars() const
{
	if (!bSortedScalarsDirty)
	{
		return;
	}
	SortedScalars = AtomScalars;
	SortedScalars.Sort();
	bSortedScalarsDirty = false;
}

bool UAtomInstancer::HasPerAtomScalar() const
{
	if (!AtomISM || AtomScalars.Num() == 0 || AtomScalars.Num() != AtomISM->GetInstanceCount())
	{
		return false;
	}
	// A constant field is not a usable scalar: every atom lands on the same side of every band.
	// 3J3Q ships B-factors that are all zero (pseudo-atomic model), and an all-zero array is also
	// what an un-wired spawner produces -- both must read as "no scalar", not as "band kept nothing".
	EnsureSortedScalars();
	return !FMath::IsNearlyEqual(SortedScalars[0], SortedScalars.Last());
}

FString UAtomInstancer::GetScalarSource() const
{
	if (bScalarFromSpawner)
	{
		return TEXT("spawner (exact, per-instance)");
	}
	return ScalarSourceInfo.IsEmpty() ? TEXT("none") : ScalarSourceInfo;
}

bool UAtomInstancer::LoadPerAtomScalarFromPdb(const FString& PdbPath, bool bOccupancy, FString& OutInfo)
{
	const int32 Want = AtomISM ? AtomISM->GetInstanceCount() : 0;
	if (Want <= 0)
	{
		OutInfo = TEXT("no atoms instanced -- load a molecule first");
		return false;
	}

	TArray<FString> Lines;
	if (!FFileHelper::LoadFileToStringArray(Lines, *PdbPath))
	{
		OutInfo = FString::Printf(TEXT("cannot read %s"), *PdbPath);
		return false;
	}

	TArray<float> Candidate;
	FString Seen;
	for (uint8 i = 0; i < (uint8)UnrealVisPdb::EFilter::Count; ++i)
	{
		const UnrealVisPdb::EFilter F = (UnrealVisPdb::EFilter)i;
		UnrealVisPdb::Collect(Lines, F, bOccupancy, Candidate);
		Seen += FString::Printf(TEXT("%s%s=%d"), Seen.IsEmpty() ? TEXT("") : TEXT(", "),
			UnrealVisPdb::Label(F), Candidate.Num());

		if (Candidate.Num() == Want)
		{
			AtomScalars = MoveTemp(Candidate);
			bScalarFromSpawner = false;
			bSortedScalarsDirty = true;
			EnsureSortedScalars();

			// A degenerate field is the documented failure of this whole idea (3J3Q ships B-factors
			// that are all zero, being a pseudo-atomic model). Say it here rather than let the user
			// discover it by dragging a handle that does nothing.
			const bool bDegenerate = SortedScalars.Num() > 0
				&& FMath::IsNearlyEqual(SortedScalars[0], SortedScalars.Last());

			ScalarSourceInfo = FString::Printf(TEXT("%s | %s | %s | %d values, range [%.2f, %.2f]%s"),
				*FPaths::GetCleanFilename(PdbPath),
				bOccupancy ? TEXT("occupancy") : TEXT("B-factor"),
				UnrealVisPdb::Label(F),
				AtomScalars.Num(),
				SortedScalars.Num() ? SortedScalars[0] : 0.f,
				SortedScalars.Num() ? SortedScalars.Last() : 0.f,
				bDegenerate ? TEXT(" -- DEGENERATE (constant): the band cannot separate anything here") : TEXT(""));

			OutInfo = ScalarSourceInfo;
			UE_LOG(LogTemp, Display, TEXT("[AtomInstancer] scalar loaded: %s"), *ScalarSourceInfo);
			return !bDegenerate;
		}
	}

	// Refused, with both sides of the mismatch printed. Accepting a near-miss would align the scalar
	// onto the wrong atoms and still render perfectly plausibly -- the one failure nobody would catch.
	OutInfo = FString::Printf(TEXT("%s: no record filter matches %d instances (%s)"),
		*FPaths::GetCleanFilename(PdbPath), Want, *Seen);
	UE_LOG(LogTemp, Warning, TEXT("[AtomInstancer] %s"), *OutInfo);
	return false;
}

bool UAtomInstancer::AutoLoadPerAtomScalar(bool bOccupancy, FString& OutInfo)
{
	const FString Dir = FPaths::ProjectDir() / TEXT("Data/Molecular");
	TArray<FString> Files;
	IFileManager::Get().FindFiles(Files, *(Dir / TEXT("*.pdb")), true, false);
	if (Files.Num() == 0)
	{
		OutInfo = FString::Printf(TEXT("no .pdb under %s"), *Dir);
		return false;
	}

	FString Report;
	for (const FString& File : Files)
	{
		FString Info;
		if (LoadPerAtomScalarFromPdb(Dir / File, bOccupancy, Info))
		{
			OutInfo = Info;
			return true;
		}
		Report += FString::Printf(TEXT("\n  %s"), *Info);
	}

	OutInfo = FString::Printf(TEXT("no .pdb in Data/Molecular matches the loaded molecule:%s"), *Report);
	return false;
}

void UAtomInstancer::BuildBondEndpointMap()
{
	if (bBondMapBuilt || !BondISM || !AtomISM)
	{
		return;
	}

	BondEndpointA.Init(INDEX_NONE, BondRadii.Num());
	BondEndpointB.Init(INDEX_NONE, BondRadii.Num());

	// Bond endpoints were passed to AddBond as the atom centres themselves, so they are bit-identical
	// to the cached centres; quantising at 1/100 uu is only insurance against a float round-trip.
	auto Key = [](const FVector& P)
	{
		return FIntVector(FMath::RoundToInt(P.X * 100.0), FMath::RoundToInt(P.Y * 100.0), FMath::RoundToInt(P.Z * 100.0));
	};

	TMap<FIntVector, int32> Lookup;
	Lookup.Reserve(AtomCentres.Num());
	for (int32 i = 0; i < AtomCentres.Num(); ++i)
	{
		Lookup.Add(Key(AtomCentres[i]), i);
	}

	const int32 Stride = BondISM->NumCustomDataFloats;
	const TArray<float>& Data = BondISM->PerInstanceSMCustomData;
	for (int32 b = 0; b < BondRadii.Num(); ++b)
	{
		const int32 Base = b * Stride;
		if (Base + 9 >= Data.Num())
		{
			break;
		}
		const FVector P0(Data[Base + 4], Data[Base + 5], Data[Base + 6]);
		const FVector P1(Data[Base + 7], Data[Base + 8], Data[Base + 9]);
		if (const int32* A = Lookup.Find(Key(P0))) { BondEndpointA[b] = *A; }
		if (const int32* B = Lookup.Find(Key(P1))) { BondEndpointB[b] = *B; }
	}

	bBondMapBuilt = true;
}

void UAtomInstancer::BuildLegacyBondMap()
{
	if (bLegacyBondMapBuilt)
	{
		return;
	}
	// One attempt only. A molecule with no legacy bonds must not re-scan the actor on every band move.
	bLegacyBondMapBuilt = true;
	LegacyBonds.Reset();
	LegacyBondA.Reset();
	LegacyBondB.Reset();

	AActor* Owner = GetOwner();
	if (!Owner || AtomCentres.Num() == 0)
	{
		return;
	}

	TArray<USplineMeshComponent*> Splines;
	Owner->GetComponents<USplineMeshComponent>(Splines);
	if (Splines.Num() == 0)
	{
		return;
	}

	// Nearest atom by brute force: 2460 bonds x 1894 atoms x 2 ends is ~9 M distance tests, once.
	// A hash on the exact position is NOT usable here (unlike the instanced path): these endpoints
	// went through a component transform, so they are no longer bit-identical to the atom centres.
	auto Nearest = [this](const FVector& P, double& OutDist) -> int32
	{
		int32 Best = INDEX_NONE;
		double BestSq = TNumericLimits<double>::Max();
		for (int32 i = 0; i < AtomCentres.Num(); ++i)
		{
			const double D = FVector::DistSquared(P, AtomCentres[i]);
			if (D < BestSq) { BestSq = D; Best = i; }
		}
		OutDist = FMath::Sqrt(BestSq);
		return Best;
	};

	double Worst = 0.0;
	for (USplineMeshComponent* S : Splines)
	{
		const FTransform& X = S->GetComponentTransform();
		const FVector P0 = X.TransformPosition(FVector(S->GetStartPosition()));
		const FVector P1 = X.TransformPosition(FVector(S->GetEndPosition()));
		double DA = 0.0, DB = 0.0;
		LegacyBonds.Add(S);
		LegacyBondA.Add(Nearest(P0, DA));
		LegacyBondB.Add(Nearest(P1, DB));
		Worst = FMath::Max3(Worst, DA, DB);
	}

	// The worst endpoint distance is the honesty check on the match: bonds really connect atom
	// centres, so it should be a rounding error. A large value means these spline meshes are not
	// bonds, or not this molecule's -- and the band would then hide arbitrary geometry.
	UE_LOG(LogTemp, Display,
		TEXT("[AtomInstancer] legacy bonds: %d spline meshes mapped to atoms, worst endpoint distance %.3f uu"),
		LegacyBonds.Num(), Worst);
}

float UAtomInstancer::ScalarQuantile(float Q) const
{
	EnsureSortedScalars();
	if (SortedScalars.Num() == 0)
	{
		return 0.f;
	}
	const float Clamped = FMath::Clamp(Q, 0.f, 1.f);
	const int32 Idx = FMath::Clamp(FMath::RoundToInt(Clamped * (SortedScalars.Num() - 1)), 0, SortedScalars.Num() - 1);
	return SortedScalars[Idx];
}

int32 UAtomInstancer::ApplyScalarBand(float NormMin, float NormMax, bool bPercentile, bool bInvert,
	float& OutAbsMin, float& OutAbsMax)
{
	OutAbsMin = OutAbsMax = 0.f;
	if (!HasPerAtomScalar() || !AtomISM)
	{
		return 0;
	}

	const float Lo = FMath::Min(NormMin, NormMax);
	const float Hi = FMath::Max(NormMin, NormMax);

	if (bPercentile)
	{
		OutAbsMin = ScalarQuantile(Lo);
		OutAbsMax = ScalarQuantile(Hi);
	}
	else
	{
		EnsureSortedScalars();
		const float Min = SortedScalars[0];
		const float Max = SortedScalars.Last();
		OutAbsMin = FMath::Lerp(Min, Max, Lo);
		OutAbsMax = FMath::Lerp(Min, Max, Hi);
	}

	const int32 Count = AtomScalars.Num();
	TBitArray<> Keep(false, Count);
	int32 Kept = 0;

	for (int32 i = 0; i < Count; ++i)
	{
		const float S = AtomScalars[i];
		bool bInside = (S >= OutAbsMin && S <= OutAbsMax);
		if (bInvert)
		{
			bInside = !bInside;
		}
		Keep[i] = bInside;
		Kept += bInside ? 1 : 0;

		if (bSphereActive)
		{
			// Sphere baseline puts the radius in the transform, so the radius custom data is not
			// what the renderer reads: zero the scale instead, or the band would appear to do nothing.
			FTransform T;
			AtomISM->GetInstanceTransform(i, T, /*bWorldSpace=*/true);
			const float MeshRadius = SphereMesh ? SphereMeshRadius(SphereMesh) : 1.f;
			const float Scale = (MeshRadius > KINDA_SMALL_NUMBER) ? (AtomRadii[i] / MeshRadius) : AtomRadii[i];
			T.SetScale3D(FVector(bInside ? Scale : 0.f));
			AtomISM->UpdateInstanceTransform(i, T, /*bWorldSpace=*/true, /*bMarkRenderStateDirty=*/false, /*bTeleport=*/true);
		}
		else
		{
			// Impostor: the material builds the billboard from custom data [0] in WPO, so zero
			// collapses the quad and nothing rasterises. The transform stays authored -> exact restore.
			AtomISM->SetCustomDataValue(i, 0, bInside ? AtomRadii[i] : 0.f, /*bMarkRenderStateDirty=*/false);
		}
	}
	AtomISM->MarkRenderStateDirty();

	// A bond survives only if both of its atoms did: an isolated region hanging off sticks that lead
	// into hidden data reads as broken geometry, not as a selection.
	if (BondISM && BondRadii.Num() > 0)
	{
		BuildBondEndpointMap();
		for (int32 b = 0; b < BondRadii.Num(); ++b)
		{
			const int32 A = BondEndpointA.IsValidIndex(b) ? BondEndpointA[b] : INDEX_NONE;
			const int32 B = BondEndpointB.IsValidIndex(b) ? BondEndpointB[b] : INDEX_NONE;
			const bool bKeep = Keep.IsValidIndex(A) && Keep.IsValidIndex(B) && Keep[A] && Keep[B];
			BondISM->SetCustomDataValue(b, 0, bKeep ? BondRadii[b] : 0.f, /*bMarkRenderStateDirty=*/false);
		}
		BondISM->MarkRenderStateDirty();
	}

	// Same rule, other drawing path: bonds the Blueprint still spawns as loose spline meshes.
	BuildLegacyBondMap();
	int32 LegacyAsked = 0, LegacyConfirmed = 0;
	for (int32 b = 0; b < LegacyBonds.Num(); ++b)
	{
		USplineMeshComponent* S = LegacyBonds[b].Get();
		if (!S)
		{
			continue;
		}
		const int32 A = LegacyBondA[b];
		const int32 B = LegacyBondB[b];
		const bool bKeep = Keep.IsValidIndex(A) && Keep.IsValidIndex(B) && Keep[A] && Keep[B];
		S->SetVisibility(bKeep, /*bPropagateToChildren=*/false);
		if (!bKeep)
		{
			++LegacyAsked;
			// Read the flag back IMMEDIATELY. "Asked to hide" and "is hidden" are different facts, and
			// separating them splits the two remaining causes without another round trip: if Confirmed
			// lags Asked the call itself does not take, if they match and the components are visible
			// again a moment later then something re-shows them every tick.
			if (!S->IsVisible()) { ++LegacyConfirmed; }
		}
	}
	// Only when the count moves: dragging the slider re-applies the band several times a second and
	// an unconditional line here buries every other message in the log.
	if (LegacyBonds.Num() > 0 && LegacyAsked != LastLegacyAskedLogged)
	{
		LastLegacyAskedLogged = LegacyAsked;
		UE_LOG(LogTemp, Display,
			TEXT("[AtomInstancer] legacy bonds: %d total, asked to hide %d, confirmed hidden %d"),
			LegacyBonds.Num(), LegacyAsked, LegacyConfirmed);
	}

	bBandActive = true;
	return Kept;
}

void UAtomInstancer::ClearScalarBand()
{
	if (!bBandActive)
	{
		return;
	}

	if (AtomISM)
	{
		for (int32 i = 0; i < AtomRadii.Num(); ++i)
		{
			if (bSphereActive)
			{
				FTransform T;
				AtomISM->GetInstanceTransform(i, T, /*bWorldSpace=*/true);
				const float MeshRadius = SphereMesh ? SphereMeshRadius(SphereMesh) : 1.f;
				const float Scale = (MeshRadius > KINDA_SMALL_NUMBER) ? (AtomRadii[i] / MeshRadius) : AtomRadii[i];
				T.SetScale3D(FVector(Scale));
				AtomISM->UpdateInstanceTransform(i, T, true, false, true);
			}
			else
			{
				AtomISM->SetCustomDataValue(i, 0, AtomRadii[i], false);
			}
		}
		AtomISM->MarkRenderStateDirty();
	}

	if (BondISM)
	{
		for (int32 b = 0; b < BondRadii.Num(); ++b)
		{
			BondISM->SetCustomDataValue(b, 0, BondRadii[b], false);
		}
		BondISM->MarkRenderStateDirty();
	}

	for (const TWeakObjectPtr<USplineMeshComponent>& W : LegacyBonds)
	{
		if (USplineMeshComponent* S = W.Get())
		{
			S->SetVisibility(true, /*bPropagateToChildren=*/false);
		}
	}

	bBandActive = false;
}

namespace UnrealVisElements
{
	/** Jmol/CPK colours, the convention every molecular viewer uses. Bytes = sRGB, converted below. */
	FColor Cpk(const FString& E)
	{
		static const TMap<FString, FColor> Table =
		{
			{TEXT("H"),  FColor(255,255,255)}, {TEXT("C"),  FColor(144,144,144)},
			{TEXT("N"),  FColor( 48, 80,248)}, {TEXT("O"),  FColor(255, 13, 13)},
			{TEXT("S"),  FColor(255,255, 48)}, {TEXT("P"),  FColor(255,128,  0)},
			{TEXT("F"),  FColor(144,224, 80)}, {TEXT("CL"), FColor( 31,240, 31)},
			{TEXT("BR"), FColor(166, 41, 41)}, {TEXT("I"),  FColor(148,  0,148)},
			{TEXT("NA"), FColor(171, 92,242)}, {TEXT("MG"), FColor(138,255,  0)},
			{TEXT("K"),  FColor(143, 64,212)}, {TEXT("CA"), FColor( 61,255,  0)},
			{TEXT("FE"), FColor(224,102, 51)}, {TEXT("ZN"), FColor(125,128,176)},
			{TEXT("CU"), FColor(200,128, 51)}, {TEXT("MN"), FColor(156,122,199)},
			{TEXT("SE"), FColor(255,161,  0)},
		};
		const FColor* Found = Table.Find(E);
		// Deep pink is the viewers' "unknown element" colour: it is meant to be noticed, not to blend in.
		return Found ? *Found : FColor(255, 20, 147);
	}

	/** Van der Waals radii in Angstrom (Bondi 1964 + common metals). */
	float VdW(const FString& E)
	{
		static const TMap<FString, float> Table =
		{
			{TEXT("H"),  1.20f}, {TEXT("C"),  1.70f}, {TEXT("N"),  1.55f}, {TEXT("O"),  1.52f},
			{TEXT("S"),  1.80f}, {TEXT("P"),  1.80f}, {TEXT("F"),  1.47f}, {TEXT("CL"), 1.75f},
			{TEXT("BR"), 1.85f}, {TEXT("I"),  1.98f}, {TEXT("NA"), 2.27f}, {TEXT("MG"), 1.73f},
			{TEXT("K"),  2.75f}, {TEXT("CA"), 2.31f}, {TEXT("FE"), 2.00f}, {TEXT("ZN"), 1.39f},
			{TEXT("CU"), 1.40f}, {TEXT("MN"), 2.05f}, {TEXT("SE"), 1.90f},
		};
		const float* Found = Table.Find(E);
		return Found ? *Found : 1.70f;
	}

	constexpr float CarbonVdW = 1.70f;
}

// -------------------------------------------------------------------------------------------------
// POSITION-BASED RECORD MATCHING.
//
// The previous alignment keyed on the B-factor alone, greedily taking the first record within 0.005.
// On 8B0X that is degenerate: 93,535 records share far fewer distinct B-factors, so the first match is
// almost always a homonym and the matches pile up at the head of the file. Measured consequence -- all
// 55,604 matched records fell in chain 'a' while the file carries 26 chains, and the recovered element
// proportions (C 61.7 %, O 58.4 %, N 68.1 %) matched no chemical filter. The elements, colours, radii
// and chains it produced were wrong, and looked entirely plausible on screen.
//
// Position does not have that problem: atoms are >= ~1.2 A apart, so within a fraction of an Angstrom
// each instance has exactly ONE candidate record. The match is unambiguous BY CONSTRUCTION where the
// B-factor is degenerate.
//
// The transform is unknown, so it is recovered rather than assumed:
//   scale       from the radius of gyration ratio, which needs no pairing at all;
//   axis map    searched over the 48 signed axis permutations, because a spawner mapping PDB's
//               right-handed frame into UE's left-handed one may well flip or swap axes, and assuming
//               identity here would silently fail on a file that is merely mirrored;
//   translation from the centroids, then refined from the matched pairs (two ICP-style passes).
// Then it VERIFIES: match fraction and one-to-one-ness. Below threshold it fails and says why.
// -------------------------------------------------------------------------------------------------

namespace
{
	struct FAxisMap
	{
		int32 P[3];		// out[i] = S[i] * in[P[i]]
		float S[3];
	};

	FVector AxisInverse(const FAxisMap& M, const FVector& V)
	{
		FVector R(0.f);
		R[M.P[0]] = V.X / M.S[0];
		R[M.P[1]] = V.Y / M.S[1];
		R[M.P[2]] = V.Z / M.S[2];
		return R;
	}

	FVector Centroid(const TArray<FVector>& V)
	{
		FVector C(0.f);
		for (const FVector& P : V) { C += P; }
		return V.Num() > 0 ? C / (double)V.Num() : C;
	}

	double RadiusOfGyration(const TArray<FVector>& V, const FVector& C)
	{
		double Sum = 0.0;
		for (const FVector& P : V) { Sum += FVector::DistSquared(P, C); }
		return V.Num() > 0 ? FMath::Sqrt(Sum / (double)V.Num()) : 0.0;
	}

	/** Uniform grid over the .pdb positions. Cell = 2 A, so a 0.35 A query touches one ring of cells. */
	struct FPointGrid
	{
		static constexpr double Cell = 2.0;
		TMap<uint64, TArray<int32>> Bins;

		static uint64 Key(int32 X, int32 Y, int32 Z)
		{
			return ((uint64)(uint32)X * 73856093ull) ^ ((uint64)(uint32)Y * 19349663ull) ^ ((uint64)(uint32)Z * 83492791ull);
		}

		void Build(const TArray<FVector>& Points)
		{
			Bins.Reserve(Points.Num());
			for (int32 i = 0; i < Points.Num(); ++i)
			{
				const FVector& P = Points[i];
				Bins.FindOrAdd(Key(FMath::FloorToInt(P.X / Cell), FMath::FloorToInt(P.Y / Cell), FMath::FloorToInt(P.Z / Cell))).Add(i);
			}
		}

		int32 Nearest(const TArray<FVector>& Points, const FVector& Q, double MaxDist, double& OutDist,
			int32 Exclude = INDEX_NONE) const
		{
			const int32 CX = FMath::FloorToInt(Q.X / Cell), CY = FMath::FloorToInt(Q.Y / Cell), CZ = FMath::FloorToInt(Q.Z / Cell);
			const int32 Ring = FMath::Max(1, FMath::CeilToInt(MaxDist / Cell));
			int32 Best = INDEX_NONE;
			double BestD = MaxDist;
			for (int32 dx = -Ring; dx <= Ring; ++dx)
			for (int32 dy = -Ring; dy <= Ring; ++dy)
			for (int32 dz = -Ring; dz <= Ring; ++dz)
			{
				if (const TArray<int32>* Bin = Bins.Find(Key(CX + dx, CY + dy, CZ + dz)))
				{
					for (int32 i : *Bin)
					{
						if (i == Exclude) { continue; }
						const double D = FVector::Dist(Points[i], Q);
						if (D < BestD) { BestD = D; Best = i; }
					}
				}
			}
			OutDist = BestD;
			return Best;
		}
	};

	/**
	 * Median distance to the nearest OTHER point. A LOCAL statistic, which is the whole reason it is
	 * used: the radius of gyration compares the overall SHAPE of the two sets, and the instance set is
	 * a biased subset (8B0X drops every P, MG and K), so its shape differs and the Rg ratio came out
	 * 0.9411 against a true scale of 1.0 -- a 6 % error, i.e. ~9 A at the rim of a ribosome, which put
	 * all but 0.76 % of atoms outside the search tolerance. Interatomic spacing does not care which
	 * subset you took: a bond is a bond.
	 */
	double MedianNearestNeighbour(const TArray<FVector>& Points, int32 SampleCount)
	{
		if (Points.Num() < 2)
		{
			return 0.0;
		}
		FPointGrid Grid;
		Grid.Build(Points);

		TArray<double> Distances;
		const int32 Stride = FMath::Max(1, Points.Num() / FMath::Max(1, SampleCount));
		for (int32 i = 0; i < Points.Num(); i += Stride)
		{
			double D = 0.0;
			if (Grid.Nearest(Points, Points[i], 8.0, D, /*Exclude=*/i) != INDEX_NONE)
			{
				Distances.Add(D);
			}
		}
		if (Distances.Num() == 0)
		{
			return 0.0;
		}
		Distances.Sort();
		return Distances[Distances.Num() / 2];
	}

	/**
	 * @return true only when the match is verified: >= 99 % of instances matched, and one-to-one.
	 *         OutRecordForInstance is INDEX_NONE where unmatched.
	 */
	bool MatchInstancesToRecordsByPosition(
		const TArray<FVector>& Instances, const TArray<FVector>& Records,
		TArray<int32>& OutRecordForInstance, double& OutScale, FString& OutNote)
	{
		OutRecordForInstance.Reset();
		if (Instances.Num() < 2 || Records.Num() < Instances.Num())
		{
			OutNote = TEXT("too few instances or fewer records than instances");
			return false;
		}

		const FVector Cw = Centroid(Instances);
		const FVector Cp = Centroid(Records);
		const double RgW = RadiusOfGyration(Instances, Cw);
		const double RgP = RadiusOfGyration(Records, Cp);
		if (RgP <= KINDA_SMALL_NUMBER)
		{
			OutNote = TEXT("degenerate .pdb coordinates");
			return false;
		}
		// Three scale candidates, scored against each other instead of trusting one:
		//   1.0        the natural PDB->UE import (1 world unit = 1 Angstrom), and what the distance
		//              fit independently reported;
		//   NN ratio   local, subset-robust (see MedianNearestNeighbour);
		//   Rg ratio   global shape; kept only because it is free and occasionally right.
		// The first attempt used the Rg ratio alone and it was 6 % off, which is what made the search
		// fail. Scoring candidates costs three sampled passes and removes the single point of failure.
		TArray<double> ScaleCandidates;
		ScaleCandidates.Add(1.0);
		const double NnW = MedianNearestNeighbour(Instances, 2000);
		const double NnP = MedianNearestNeighbour(Records, 2000);
		if (NnP > KINDA_SMALL_NUMBER && NnW > KINDA_SMALL_NUMBER) { ScaleCandidates.Add(NnW / NnP); }
		ScaleCandidates.Add(RgW / RgP);

		FPointGrid Grid;
		Grid.Build(Records);

		// Build the 48 signed axis permutations.
		TArray<FAxisMap> Maps;
		const int32 Perms[6][3] = {{0,1,2},{0,2,1},{1,0,2},{1,2,0},{2,0,1},{2,1,0}};
		for (int32 p = 0; p < 6; ++p)
		{
			for (int32 s = 0; s < 8; ++s)
			{
				FAxisMap M;
				for (int32 a = 0; a < 3; ++a)
				{
					M.P[a] = Perms[p][a];
					M.S[a] = (s & (1 << a)) ? -1.f : 1.f;
				}
				Maps.Add(M);
			}
		}

		// Stage 1: score every (scale, axis map) pair on a sample. The centroid of a biased subset sits
		// a few Angstrom off, so the seeding tolerance is loose on purpose -- it only has to rank
		// candidates, not to be right.
		// 200, not more: seeding costs (candidates x 48 maps x samples x ~343 cells) grid probes, and it
		// only has to RANK candidates. The full pass below is what has to be accurate.
		// Two ANCHORINGS, and the identity has to be one of them. Measured 28 Jul: the instances sit on
		// the .pdb coordinates verbatim (instance[0] == record[0] to four decimals), so the true
		// transform is the identity -- and recentring on the centroids INTRODUCED a 7.4 A error, because
		// the instance set is a subset that is missing peripheral atoms and its centroid is therefore
		// not the molecule's. Every global estimator (centroid, radius of gyration, bounding box) is
		// biased the same way; only local statistics survived, which is why the NN ratio read 0.998
		// while the Rg ratio read 0.94. Searching 48 axis maps and 3 scales while never trying "no
		// transform at all" is how a correct answer stayed out of reach.
		struct FAnchoring { FVector Anchor; FVector Offset; const TCHAR* Label; };
		const FAnchoring Anchorings[] =
		{
			{ FVector::ZeroVector, FVector::ZeroVector, TEXT("identity") },
			{ Cw,                  Cp,                  TEXT("centroid")  },
		};

		const int32 SampleCount = FMath::Min(200, Instances.Num());
		const int32 Stride = FMath::Max(1, Instances.Num() / SampleCount);
		int32 BestMap = INDEX_NONE, BestHits = -1, BestAnchoring = 0;
		double Scale = 1.0;
		for (double Candidate : ScaleCandidates)
		{
			if (Candidate <= KINDA_SMALL_NUMBER) { continue; }
			for (int32 a = 0; a < UE_ARRAY_COUNT(Anchorings); ++a)
			{
				for (int32 m = 0; m < Maps.Num(); ++m)
				{
					int32 Hits = 0;
					for (int32 i = 0; i < Instances.Num(); i += Stride)
					{
						const FVector Pred = AxisInverse(Maps[m], (Instances[i] - Anchorings[a].Anchor) / Candidate) + Anchorings[a].Offset;
						double D = 0.0;
						if (Grid.Nearest(Records, Pred, 5.0, D) != INDEX_NONE) { ++Hits; }
					}
					if (Hits > BestHits) { BestHits = Hits; BestMap = m; Scale = Candidate; BestAnchoring = a; }
				}
			}
		}
		if (BestMap == INDEX_NONE)
		{
			OutNote = TEXT("no (scale, anchoring, axis mapping) candidate produced any match");
			return false;
		}
		const TCHAR* AnchoringLabel = Anchorings[BestAnchoring].Label;

		// Stage 2: refine the TRANSLATION ONLY, tightening the tolerance each pass. The scale stays at
		// the candidate that won: re-deriving it from pairs that are still partly wrong is what pushed
		// the first attempt further off instead of converging. The offset uses the per-axis MEDIAN of
		// the residuals rather than the centroid difference, so a minority of wrong pairs cannot drag it.
		const FAxisMap& M = Maps[BestMap];
		FVector Offset = Anchorings[BestAnchoring].Offset;
		const FVector Anchor = Anchorings[BestAnchoring].Anchor;
		TArray<int32> Match;
		const double Tolerances[] = { 5.0, 2.0, 0.8, 0.35 };
		for (double Tolerance : Tolerances)
		{
			Match.Init(INDEX_NONE, Instances.Num());
			TArray<double> DX, DY, DZ;
			for (int32 i = 0; i < Instances.Num(); ++i)
			{
				const FVector Pred = AxisInverse(M, (Instances[i] - Anchor) / Scale) + Offset;
				double D = 0.0;
				const int32 R = Grid.Nearest(Records, Pred, Tolerance, D);
				if (R != INDEX_NONE)
				{
					Match[i] = R;
					const FVector Residual = Records[R] - Pred;
					DX.Add(Residual.X); DY.Add(Residual.Y); DZ.Add(Residual.Z);
				}
			}
			if (DX.Num() < 8)
			{
				OutNote = FString::Printf(
					TEXT("anchoring '%s', axis map [%d%c%d%c%d%c], scale %.4f (NN %.4f [%.3f/%.3f], Rg %.4f): only %d pairs at tolerance %.2f"),
					AnchoringLabel,
					M.P[0], M.S[0] < 0 ? '-' : '+', M.P[1], M.S[1] < 0 ? '-' : '+', M.P[2], M.S[2] < 0 ? '-' : '+',
					Scale, (NnP > 0.0 ? NnW / NnP : 0.0), NnW, NnP, (RgP > 0.0 ? RgW / RgP : 0.0),
					DX.Num(), Tolerance);
				return false;
			}
			DX.Sort(); DY.Sort(); DZ.Sort();
			Offset += FVector(DX[DX.Num() / 2], DY[DY.Num() / 2], DZ[DZ.Num() / 2]);
		}

		// Stage 3: verify. A match that is not one-to-one means two instances claimed the same atom,
		// which is the signature of a transform that is close but not right.
		int32 Matched = 0, Duplicates = 0;
		TSet<int32> Used;
		Used.Reserve(Match.Num());
		for (int32 R : Match)
		{
			if (R == INDEX_NONE) { continue; }
			++Matched;
			bool bAlready = false;
			Used.Add(R, &bAlready);
			if (bAlready) { ++Duplicates; }
		}
		const float Fraction = (float)Matched / (float)Instances.Num();

		OutScale = Scale;
		OutRecordForInstance = MoveTemp(Match);
		// The scale candidates are printed too: when this fails, knowing WHICH estimator was chosen and
		// what the other two said is the difference between a diagnosis and another guess.
		OutNote = FString::Printf(
			TEXT("anchoring '%s', axis map [%d%c%d%c%d%c], scale %.4f (candidates: 1.0000, NN %.4f [%.3f/%.3f], Rg %.4f), matched %d/%d (%.2f %%), %d duplicate(s)"),
			AnchoringLabel,
			M.P[0], M.S[0] < 0 ? '-' : '+', M.P[1], M.S[1] < 0 ? '-' : '+', M.P[2], M.S[2] < 0 ? '-' : '+',
			Scale, (NnP > 0.0 ? NnW / NnP : 0.0), NnW, NnP, (RgP > 0.0 ? RgW / RgP : 0.0),
			Matched, Instances.Num(), Fraction * 100.f, Duplicates);

		return Fraction >= 0.99f && Duplicates == 0;
	}
}

bool UAtomInstancer::ApplyElementsFromPdb(const FString& PdbPath, float RadiusScale, FString& OutInfo)
{
	using namespace UnrealVisPdb;

	// The scalar is no longer involved: the match is positional, so neither "a scalar exists" nor "it
	// came from the spawner" is a precondition any more. Both guards were there to protect a B-factor
	// alignment that has since been removed for being unreliable, and keeping them would refuse files
	// this function can now handle correctly.
	if (!AtomISM || AtomCentres.Num() == 0)
	{
		OutInfo = TEXT("no atoms instanced");
		return false;
	}

	TArray<FString> Lines;
	if (!FFileHelper::LoadFileToStringArray(Lines, *PdbPath))
	{
		OutInfo = FString::Printf(TEXT("cannot read %s"), *PdbPath);
		return false;
	}

	// Every atom-bearing record, in file order, with what we need from it.
	// Position and chain are captured too: the position gives the MEASURED world-units-per-Angstrom
	// (space-filling is meaningless without it) and the chain gives the assembly-scale colour encoding.
	struct FRec { float Beta; FString Element; FString ResName; bool bAtom; FVector Pos; FString Chain; };
	TArray<FRec> Recs;
	Recs.Reserve(Lines.Num());
	// PDB fixed-column format: x/y/z are cols 31-38/39-46/47-54, chain id is col 22 (1-based).
	constexpr int32 XStart = 30, YStart = 38, ZStart = 46, CoordLen = 8;
	constexpr int32 ChainStart = 21, ChainLen = 1;
	for (const FString& L : Lines)
	{
		const FString Record = Field(L, RecordStart, RecordLen);
		const bool bAtom = (Record == TEXT("ATOM"));
		if (!bAtom && Record != TEXT("HETATM"))
		{
			continue;
		}
		FString Element = Field(L, ElementStart, ElementLen).ToUpper();
		if (Element.IsEmpty())
		{
			// Pre-v3 files leave columns 77-78 blank; the element is then the leading alphabetic
			// part of the atom name (cols 13-16), which for "CA" is ambiguous but for the rest is not.
			const FString Name = Field(L, 12, 4);
			for (TCHAR Ch : Name)
			{
				if (FChar::IsAlpha(Ch)) { Element = FString::Chr(FChar::ToUpper(Ch)); break; }
			}
		}
		const FVector Pos(
			FCString::Atod(*Field(L, XStart, CoordLen)),
			FCString::Atod(*Field(L, YStart, CoordLen)),
			FCString::Atod(*Field(L, ZStart, CoordLen)));
		FString Chain = Field(L, ChainStart, ChainLen);
		if (Chain.IsEmpty()) { Chain = TEXT("-"); }
		Recs.Add({FCString::Atof(*Field(L, BetaStart, BetaLen)), Element,
			Field(L, ResNameStart, ResNameLen).ToUpper(), bAtom, Pos, Chain});
	}

	// Order-preserving greedy alignment. The spawner walked the file once and kept a subset, so the
	// scalars it handed us must appear in the records in the same order. Tolerance is half of the
	// .pdb's own precision (2 decimals), so a match is a match and not a rounding coincidence.
	// Matched by POSITION, not by B-factor. See the block above MatchInstancesToRecordsByPosition for
	// why: the B-factor is degenerate at this scale and the greedy subsequence match produced a
	// confident, wrong answer (all of 8B0X's 55,604 matches landed in 1 of its 26 chains).
	TArray<FVector> RecordPositions;
	RecordPositions.Reserve(Recs.Num());
	for (const FRec& R : Recs) { RecordPositions.Add(R.Pos); }

	TArray<int32> RecordForInstance;
	double MatchScale = 1.0;
	FString MatchNote;
	bool bMatched = MatchInstancesToRecordsByPosition(AtomCentres, RecordPositions, RecordForInstance, MatchScale, MatchNote);

	if (!bMatched)
	{
		// AtomCentres are WORLD positions, so they carry the owning actor's transform. If that transform
		// has a rotation, no combination of uniform scale and axis permutation can undo it and the
		// search above is looking for something that is not there. Component-local space removes it,
		// leaving whatever mapping the spawner itself applied to the .pdb coordinates -- which is the
		// thing we are actually trying to recover.
		const FTransform ToLocal = GetComponentTransform().Inverse();
		TArray<FVector> LocalCentres;
		LocalCentres.Reserve(AtomCentres.Num());
		for (const FVector& W : AtomCentres) { LocalCentres.Add(ToLocal.TransformPosition(W)); }

		FString LocalNote;
		if (MatchInstancesToRecordsByPosition(LocalCentres, RecordPositions, RecordForInstance, MatchScale, LocalNote))
		{
			bMatched = true;
			MatchNote = FString::Printf(TEXT("component-local space: %s"), *LocalNote);
		}
		else
		{
			MatchNote = FString::Printf(TEXT("world: %s || local: %s"), *MatchNote, *LocalNote);
		}
	}

	if (!bMatched)
	{
		// Refused rather than approximated. Wrong elements produce wrong CPK colours and wrong van der
		// Waals radii that look completely reasonable in a figure, which is the one failure mode this
		// module exists to avoid.
		OutInfo = FString::Printf(TEXT("position match FAILED on %s -- %s. Elements not recovered."),
			*FPaths::GetCleanFilename(PdbPath), *MatchNote);
		return false;
	}

	TArray<FString> Recovered;
	Recovered.Reserve(AtomCentres.Num());
	TArray<FString> RecoveredChains;
	RecoveredChains.Reserve(AtomCentres.Num());
	TArray<FVector> RecoveredPos;
	RecoveredPos.Reserve(AtomCentres.Num());

	TSet<int32> MatchedRecords;
	MatchedRecords.Reserve(RecordForInstance.Num());
	for (int32 i = 0; i < RecordForInstance.Num(); ++i)
	{
		const int32 R = RecordForInstance[i];
		if (R == INDEX_NONE)
		{
			// Verified above at >= 99 %, so this is the sub-1 % tail. Keep the arrays aligned with the
			// instances and leave the element blank rather than shifting every index after it.
			Recovered.Add(FString());
			RecoveredChains.Add(TEXT("?"));
			RecoveredPos.Add(AtomCentres.IsValidIndex(i) ? AtomCentres[i] : FVector::ZeroVector);
			continue;
		}
		Recovered.Add(Recs[R].Element);
		RecoveredChains.Add(Recs[R].Chain);
		RecoveredPos.Add(Recs[R].Pos);
		MatchedRecords.Add(R);
	}

	TArray<int32> SkippedIdx;
	SkippedIdx.Reserve(Recs.Num() - MatchedRecords.Num());
	for (int32 k = 0; k < Recs.Num(); ++k)
	{
		if (!MatchedRecords.Contains(k)) { SkippedIdx.Add(k); }
	}

	// What the spawner threw away. This is the answer to a question that had stayed open: no standard
	// record filter reproduced 1894 out of 4488, so the skipped set is worth naming exactly.
	TMap<FString, int32> SkippedByElement;
	int32 SkippedHetatm = 0, SkippedWater = 0;
	for (int32 k : SkippedIdx)
	{
		SkippedByElement.FindOrAdd(Recs[k].Element.IsEmpty() ? TEXT("?") : Recs[k].Element)++;
		if (!Recs[k].bAtom) { ++SkippedHetatm; }
		if (Recs[k].ResName == TEXT("HOH") || Recs[k].ResName == TEXT("WAT")) { ++SkippedWater; }
	}
	SkippedByElement.ValueSort([](int32 L, int32 R) { return L > R; });
	FString SkippedStr;
	int32 Shown = 0;
	for (const TPair<FString, int32>& KV : SkippedByElement)
	{
		if (Shown++ >= 6) { break; }
		SkippedStr += FString::Printf(TEXT(" %s x%d"), *KV.Key, KV.Value);
	}

	AtomElements = MoveTemp(Recovered);
	AtomChains = MoveTemp(RecoveredChains);

	// --- MEASURE world units per Angstrom -----------------------------------------------------
	// We now hold both coordinates for the same atoms: the .pdb position in Angstrom and the world
	// centre the spawner produced. If the spawner applied a uniform scale (plus any rotation and
	// translation, which distances are invariant to), then |dWorld| = s * |dPdb| for every pair, and
	// s is a one-parameter least-squares fit: s = sum(dW*dP) / sum(dP*dP).
	//
	// Consecutive pairs are used because they are short, numerous, and spread over the whole molecule.
	// The RELATIVE RMS residual is kept and reported: it is what distinguishes a real uniform scale
	// from a transform that merely looks like one, and without it this number would be an assumption
	// wearing four decimal places.
	MeasuredUuPerAngstrom = 0.f;
	MeasuredScaleResidual = 0.f;
	if (RecoveredPos.Num() >= 2 && AtomCentres.Num() >= RecoveredPos.Num())
	{
		double Num = 0.0, Den = 0.0;
		int32 Pairs = 0;
		for (int32 i = 1; i < RecoveredPos.Num(); ++i)
		{
			// Unmatched instances carry their own world position as a placeholder, which would make
			// dW == dP and drag the fit towards 1.0 by construction. Excluded, or the residual would
			// be measuring the placeholder rather than the data.
			if (RecordForInstance[i - 1] == INDEX_NONE || RecordForInstance[i] == INDEX_NONE) { continue; }
			const double DP = FVector::Dist(RecoveredPos[i - 1], RecoveredPos[i]);
			if (DP < 1e-3) { continue; }                      // duplicate/alternate location records
			const double DW = FVector::Dist(AtomCentres[i - 1], AtomCentres[i]);
			Num += DW * DP;
			Den += DP * DP;
			++Pairs;
		}
		if (Den > 0.0 && Pairs > 0)
		{
			MeasuredUuPerAngstrom = (float)(Num / Den);
			double SqErr = 0.0, SqRef = 0.0;
			for (int32 i = 1; i < RecoveredPos.Num(); ++i)
			{
				const double DP = FVector::Dist(RecoveredPos[i - 1], RecoveredPos[i]);
				if (DP < 1e-3) { continue; }
				const double DW = FVector::Dist(AtomCentres[i - 1], AtomCentres[i]);
				const double E = DW - MeasuredUuPerAngstrom * DP;
				SqErr += E * E;
				SqRef += DW * DW;
			}
			MeasuredScaleResidual = SqRef > 0.0 ? (float)FMath::Sqrt(SqErr / SqRef) : 0.f;
		}
	}

	// Write CPK colour + van der Waals radius. Scale 0 anchors carbon to whatever size it has now, so
	// the molecule does not jump in size -- only the RELATIVE radii change, which is the point.
	// (SetRepresentation is what uses the MEASURED scale; this default is deliberately conservative
	// so that calling MolElements alone never resizes the molecule under an existing measurement.)
	const float Scale = (RadiusScale > 0.f)
		? RadiusScale
		: ((AtomRadii.Num() > 0 ? AtomRadii[0] : 0.32f) / UnrealVisElements::CarbonVdW);

	TMap<FString, int32> Composition;
	for (int32 i = 0; i < AtomElements.Num(); ++i)
	{
		const FString& E = AtomElements[i];
		Composition.FindOrAdd(E.IsEmpty() ? TEXT("?") : E)++;
		const FLinearColor C(UnrealVisElements::Cpk(E));   // FColor -> FLinearColor applies sRGB -> linear
		const float R = UnrealVisElements::VdW(E) * Scale;
		if (AtomRadii.IsValidIndex(i)) { AtomRadii[i] = R; }
		AtomISM->SetCustomDataValue(i, 0, R,   false);
		AtomISM->SetCustomDataValue(i, 1, C.R, false);
		AtomISM->SetCustomDataValue(i, 2, C.G, false);
		AtomISM->SetCustomDataValue(i, 3, C.B, false);
	}
	AtomISM->MarkRenderStateDirty();

	Composition.ValueSort([](int32 L, int32 R) { return L > R; });
	FString CompStr;
	Shown = 0;
	for (const TPair<FString, int32>& KV : Composition)
	{
		if (Shown++ >= 8) { break; }
		CompStr += FString::Printf(TEXT(" %s x%d"), *KV.Key, KV.Value);
	}

	// Two counts, not one, because they fail for different reasons and looked identical from the log:
	// ALL = distinct chains in the file as this code parsed it (wrong column => 1), MATCHED = distinct
	// chains among the records the alignment actually chose (alignment stuck in one chain => 1).
	// Reporting only the second made a parse bug and a matching bug indistinguishable.
	TSet<FString> ChainSet;
	for (const FString& C : AtomChains) { ChainSet.Add(C); }
	TSet<FString> AllChainSet;
	for (const FRec& R : Recs) { AllChainSet.Add(R.Chain); }
	FString ChainSample;
	{
		int32 ChainsShown = 0;
		for (const FString& C : AllChainSet)
		{
			if (ChainsShown++ >= 8) { break; }
			ChainSample += FString::Printf(TEXT(" '%s'"), *C);
		}
	}

	OutInfo = FString::Printf(
		TEXT("%s: matched %d instances by POSITION against %d records [%s] (%d unmatched records: %d HETATM, %d water,%s) | composition:%s | chains: %d used / %d in file (%s) | authored radius scale %.4f uu/A | MEASURED world scale %.4f uu/A (residual %.2f %%)"),
		*FPaths::GetCleanFilename(PdbPath), AtomElements.Num(), Recs.Num(), *MatchNote, SkippedIdx.Num(),
		SkippedHetatm, SkippedWater, *SkippedStr, *CompStr, ChainSet.Num(), AllChainSet.Num(), *ChainSample,
		Scale, MeasuredUuPerAngstrom, MeasuredScaleResidual * 100.f);
	UE_LOG(LogTemp, Display, TEXT("[AtomInstancer] %s"), *OutInfo);
	return true;
}

// -------------------------------------------------------------------------------------------------
// REPRESENTATION. Not an optimization -- the separate column of the taxonomy. The frame-time change
// that comes with hiding 2460 spline-mesh bonds is a CONSEQUENCE of choosing an idiom, and reporting
// it as an optimization the system applied would be exactly the kind of claim R1.25 punished.
// -------------------------------------------------------------------------------------------------

bool UAtomInstancer::SetRepresentation(EMolRepresentation Representation, float VdwFraction, FString& OutInfo)
{
	if (!AtomISM || AtomElements.Num() == 0)
	{
		OutInfo = TEXT("no elements recovered: run unrealvis.MolElements first (the vdW radius and the measured scale both come from there)");
		return false;
	}
	if (MeasuredUuPerAngstrom <= 0.f)
	{
		// Refuse rather than fall back to the authored size: a space-filling surface at an unknown
		// scale is indistinguishable on screen from one at the right scale, and would be wrong.
		OutInfo = TEXT("world scale was not measured (need >= 2 aligned atoms with distinct positions)");
		return false;
	}

	const bool bSpaceFill = (Representation == EMolRepresentation::SpaceFilling);
	// 1.0 = spheres at true van der Waals radius, so neighbours interpenetrate and read as one
	// surface. 0.3 is the conventional ball-and-stick ball, small enough to leave the sticks visible.
	const float Fraction = (VdwFraction > 0.f) ? VdwFraction : (bSpaceFill ? 1.0f : 0.3f);
	const float Scale = MeasuredUuPerAngstrom * Fraction;

	for (int32 i = 0; i < AtomElements.Num(); ++i)
	{
		const float R = UnrealVisElements::VdW(AtomElements[i]) * Scale;
		if (AtomRadii.IsValidIndex(i)) { AtomRadii[i] = R; }
		AtomISM->SetCustomDataValue(i, 0, R, false);
	}
	AtomISM->MarkRenderStateDirty();

	// Space-filling hides the bonds: at van der Waals radius the spheres swallow them anyway, and at
	// assembly scale the sticks carry no information. SetBondsVisible reaches the legacy loose spline
	// meshes as well as the bond ISM, which is where the 2460 draw calls actually live.
	SetBondsVisible(!bSpaceFill);

	if (MeasuredScaleResidual > 0.05f)
	{
		OutInfo = FString::Printf(
			TEXT("WARNING: scale fit residual %.1f %% -- the spawner's transform is not a uniform scale, so this radius is approximate. "),
			MeasuredScaleResidual * 100.f);
	}
	OutInfo += FString::Printf(
		TEXT("%s: %d atoms at %.2f x vdW (%.4f uu/A measured), bonds %s. Representation change -- any series measured with the bonds present is no longer comparable."),
		bSpaceFill ? TEXT("space-filling") : TEXT("ball-and-stick"),
		AtomElements.Num(), Fraction, MeasuredUuPerAngstrom, bSpaceFill ? TEXT("hidden") : TEXT("shown"));
	UE_LOG(LogTemp, Display, TEXT("[AtomInstancer] %s"), *OutInfo);
	return true;
}

namespace
{
	/**
	 * Okabe-Ito, extended and cycled. Chosen over a hue ramp because it stays separable under the
	 * common forms of colour-vision deficiency; an assembly figure whose subunits merge for ~8 % of
	 * readers is a failed figure regardless of how it looks to the author.
	 */
	FLinearColor ChainColour(int32 Index)
	{
		static const FColor Palette[] =
		{
			FColor(  0,114,178), FColor(230,159,  0), FColor(  0,158,115), FColor(204,121,167),
			FColor( 86,180,233), FColor(213, 94,  0), FColor(240,228, 66), FColor(120,120,120),
		};
		constexpr int32 Count = UE_ARRAY_COUNT(Palette);
		return FLinearColor(Palette[((Index % Count) + Count) % Count]);
	}
}

bool UAtomInstancer::ColourByChain(FString& OutInfo)
{
	if (!AtomISM || AtomChains.Num() == 0)
	{
		OutInfo = TEXT("no chain ids: run unrealvis.MolElements first");
		return false;
	}

	// First appearance order, so the colours follow the file's own chain order rather than a hash.
	TMap<FString, int32> ChainIndex;
	for (const FString& C : AtomChains)
	{
		if (!ChainIndex.Contains(C)) { ChainIndex.Add(C, ChainIndex.Num()); }
	}

	for (int32 i = 0; i < AtomChains.Num(); ++i)
	{
		const FLinearColor C = ChainColour(ChainIndex[AtomChains[i]]);
		AtomISM->SetCustomDataValue(i, 1, C.R, false);
		AtomISM->SetCustomDataValue(i, 2, C.G, false);
		AtomISM->SetCustomDataValue(i, 3, C.B, false);
	}
	AtomISM->MarkRenderStateDirty();

	// ---- colour key ----
	// The palette holds 8 colours and is CYCLED, so a key is truthful only while the chains fit in
	// it. Past that the same blue names chains A, I and Q at once and the reader is being told
	// something false with the authority of a printed legend; the encoding stays usable as a
	// "different colours mean different chains" cue, which is what the note says instead.
	ColourLegend.Reset();
	ColourLegendTitle = TEXT("Chain");
	constexpr int32 PaletteSize = 8;
	if (ChainIndex.Num() <= PaletteSize)
	{
		TArray<int32> AtomsPerChain;
		AtomsPerChain.SetNumZeroed(ChainIndex.Num());
		for (const FString& C : AtomChains)
		{
			AtomsPerChain[ChainIndex[C]] += 1;
		}
		for (const TPair<FString, int32>& Pair : ChainIndex)
		{
			FMolLegendEntry Entry;
			Entry.Label = FString::Printf(TEXT("Chain %s"), *Pair.Key);
			Entry.Colour = ChainColour(Pair.Value);
			Entry.AtomCount = AtomsPerChain[Pair.Value];
			Entry.Fraction = (float)Entry.AtomCount / FMath::Max(AtomChains.Num(), 1);
			ColourLegend.Add(Entry);
		}
		ColourLegend.Sort([](const FMolLegendEntry& A, const FMolLegendEntry& B) { return A.Label < B.Label; });
		ColourLegendNote = FString::Printf(
			TEXT("%d chains against an 8-colour palette (Okabe-Ito): no colour is reused, so this key is exact."),
			ChainIndex.Num());
	}
	else
	{
		ColourLegendNote = FString::Printf(
			TEXT("%d chains cycled over an 8-colour palette: each colour names %d different chains, so no "
				 "colour-to-chain key is possible. Colour separates neighbouring chains, it does not identify "
				 "them -- use Subunit for an enumerable encoding."),
			ChainIndex.Num(), FMath::DivideAndRoundUp(ChainIndex.Num(), PaletteSize));
	}

	if (ChainIndex.Num() == 1)
	{
		// Worth saying out loud: a single chain means this encoding shows nothing, and the figure
		// should stay on CPK. Silently painting everything one colour would look like a bug.
		OutInfo = TEXT("only 1 chain in this structure -- chain colouring carries no information here, stay on element colours");
		UE_LOG(LogTemp, Warning, TEXT("[AtomInstancer] %s"), *OutInfo);
		return true;
	}

	OutInfo = FString::Printf(TEXT("coloured %d atoms by chain: %d chains (Okabe-Ito, cycled)"),
		AtomChains.Num(), ChainIndex.Num());
	UE_LOG(LogTemp, Display, TEXT("[AtomInstancer] %s"), *OutInfo);
	return true;
}

// -------------------------------------------------------------------------------------------------
// SUBUNIT COLOURING. Chain colouring cannot carry a legend on this structure: 53 chains against an
// 8-colour palette means every colour returns six or seven times, so a "colour -> chain" key would be
// false. The encoding a structural biologist actually reads on a ribosome is the one with two values --
// the small and large subunit and the interface between them -- and two values are enumerable.
//
// The split is DERIVED FROM THE GEOMETRY, not from chain names or an external annotation: the two
// subunits are two spatially separated lobes, so a 2-means over the chain centroids finds them. Names
// would not work here anyway, because a multi-file pdb bundle relabels chains per file (that is why
// MolLoad prefixes them). Deriving it also makes it checkable, which an annotation would not be: the
// separation between the two lobes is measured and reported, and a structure that does not separate is
// REFUSED rather than painted in two arbitrary colours.
// -------------------------------------------------------------------------------------------------

bool UAtomInstancer::ColourBySubunit(FString& OutInfo)
{
	if (!AtomISM || AtomChains.Num() == 0 || AtomCentres.Num() != AtomChains.Num())
	{
		OutInfo = TEXT("no chain ids: run unrealvis.MolLoad or unrealvis.MolElements first");
		return false;
	}

	// ---- chain centroids (a chain belongs to one subunit as a whole, never split across the two) ----
	TMap<FString, int32> ChainIndex;
	TArray<FVector> ChainSum;
	TArray<int32> ChainCount;
	for (int32 i = 0; i < AtomChains.Num(); ++i)
	{
		int32* Found = ChainIndex.Find(AtomChains[i]);
		if (!Found)
		{
			Found = &ChainIndex.Add(AtomChains[i], ChainSum.Num());
			ChainSum.Add(FVector::ZeroVector);
			ChainCount.Add(0);
		}
		ChainSum[*Found] += AtomCentres[i];
		ChainCount[*Found] += 1;
	}

	const int32 NumChains = ChainSum.Num();
	if (NumChains < 2)
	{
		OutInfo = TEXT("only 1 chain: there is no subunit split to show, stay on element colours");
		UE_LOG(LogTemp, Warning, TEXT("[AtomInstancer] %s"), *OutInfo);
		return false;
	}

	TArray<FVector> Centroid;
	Centroid.Reserve(NumChains);
	for (int32 c = 0; c < NumChains; ++c)
	{
		Centroid.Add(ChainSum[c] / FMath::Max(ChainCount[c], 1));
	}

	// ---- 2-means, seeded with the two most distant chain centroids ----
	// Deterministic seeding on purpose: a random start would make the figure irreproducible, and on two
	// well-separated lobes the extreme pair is in different lobes by construction.
	int32 SeedA = 0, SeedB = 1;
	double BestSq = -1.0;
	for (int32 a = 0; a < NumChains; ++a)
	{
		for (int32 b = a + 1; b < NumChains; ++b)
		{
			const double D = FVector::DistSquared(Centroid[a], Centroid[b]);
			if (D > BestSq) { BestSq = D; SeedA = a; SeedB = b; }
		}
	}

	FVector Mean[2] = { Centroid[SeedA], Centroid[SeedB] };
	TArray<int32> Assign;
	Assign.Init(0, NumChains);

	for (int32 Iter = 0; Iter < 64; ++Iter)
	{
		bool bMoved = false;
		for (int32 c = 0; c < NumChains; ++c)
		{
			const int32 Nearest = (FVector::DistSquared(Centroid[c], Mean[0]) <= FVector::DistSquared(Centroid[c], Mean[1])) ? 0 : 1;
			if (Assign[c] != Nearest) { Assign[c] = Nearest; bMoved = true; }
		}

		// Atom-weighted means: a 2,900-nucleotide rRNA and a 60-residue protein are both "one chain",
		// and an unweighted mean would let the small proteins drag the lobe centres towards each other.
		FVector Sum[2] = { FVector::ZeroVector, FVector::ZeroVector };
		int32 Weight[2] = { 0, 0 };
		for (int32 c = 0; c < NumChains; ++c)
		{
			Sum[Assign[c]] += Centroid[c] * ChainCount[c];
			Weight[Assign[c]] += ChainCount[c];
		}
		for (int32 k = 0; k < 2; ++k)
		{
			if (Weight[k] > 0) { Mean[k] = Sum[k] / Weight[k]; }
		}

		if (!bMoved) { break; }
	}

	// ---- is this actually two lobes? ----
	int32 Atoms[2] = { 0, 0 }, Chains[2] = { 0, 0 };
	double SpreadSum[2] = { 0.0, 0.0 };
	for (int32 c = 0; c < NumChains; ++c)
	{
		const int32 K = Assign[c];
		Atoms[K] += ChainCount[c];
		Chains[K] += 1;
		SpreadSum[K] += FVector::Dist(Centroid[c], Mean[K]) * ChainCount[c];
	}

	if (Atoms[0] == 0 || Atoms[1] == 0)
	{
		OutInfo = TEXT("the chains do not split into two groups: this structure is a single lobe");
		UE_LOG(LogTemp, Warning, TEXT("[AtomInstancer] %s"), *OutInfo);
		return false;
	}

	const float Separation = (float)FVector::Dist(Mean[0], Mean[1]);
	const float Spread = (float)((SpreadSum[0] + SpreadSum[1]) / FMath::Max(Atoms[0] + Atoms[1], 1));
	// The number that says whether the split is real. Two touching lobes of a ribosome sit well above 1;
	// one blob arbitrarily cut in half sits below it, and then the colouring would be an invention.
	const float SeparationRatio = (Spread > KINDA_SMALL_NUMBER) ? (Separation / Spread) : 0.f;

	// Large subunit = the one with more atoms. On a 70S ribosome the 50S carries roughly twice the mass
	// of the 30S, so the ratio is also a check: far from ~2:1 and the split is probably not the subunits.
	const int32 Large = (Atoms[0] >= Atoms[1]) ? 0 : 1;
	const float MassRatio = (float)Atoms[Large] / FMath::Max((float)Atoms[1 - Large], 1.f);

	// Okabe-Ito blue / orange: the canonical pair, maximally separable under every common form of
	// colour-vision deficiency, which matters more here than usual because the whole figure is two colours.
	const FLinearColor LargeColour(FColor(0, 114, 178));
	const FLinearColor SmallColour(FColor(230, 159, 0));

	for (int32 i = 0; i < AtomChains.Num(); ++i)
	{
		const int32 K = Assign[ChainIndex[AtomChains[i]]];
		const FLinearColor C = (K == Large) ? LargeColour : SmallColour;
		AtomISM->SetCustomDataValue(i, 1, C.R, false);
		AtomISM->SetCustomDataValue(i, 2, C.G, false);
		AtomISM->SetCustomDataValue(i, 3, C.B, false);
	}
	AtomISM->MarkRenderStateDirty();

	// ---- colour key ----
	// Two rows, and each carries the count the split produced rather than a name someone chose: this
	// is the one molecular encoding on this structure that a legend can enumerate without lying, and
	// the numbers are what let a reader check the 2:1 mass ratio a 70S ribosome is supposed to show.
	// The rows are labelled "larger/smaller lobe", not "50S/30S": the split is derived from geometry,
	// and naming the biological subunits would smuggle in an identification the method never made.
	{
		const int32 TotalAtoms = Atoms[0] + Atoms[1];
		ColourLegend.Reset();
		ColourLegendTitle = TEXT("Subunit (geometry-derived, 2-means)");

		FMolLegendEntry LargeRow;
		LargeRow.Label = FString::Printf(TEXT("Larger lobe (%d chains)"), Chains[Large]);
		LargeRow.Colour = LargeColour;
		LargeRow.AtomCount = Atoms[Large];
		LargeRow.Fraction = (float)Atoms[Large] / FMath::Max(TotalAtoms, 1);
		ColourLegend.Add(LargeRow);

		FMolLegendEntry SmallRow;
		SmallRow.Label = FString::Printf(TEXT("Smaller lobe (%d chains)"), Chains[1 - Large]);
		SmallRow.Colour = SmallColour;
		SmallRow.AtomCount = Atoms[1 - Large];
		SmallRow.Fraction = (float)Atoms[1 - Large] / FMath::Max(TotalAtoms, 1);
		ColourLegend.Add(SmallRow);

		// The caption carries the check, not just the claim. Below 1 the split is not two lobes and
		// the key says so where it will be read -- next to the figure it would otherwise legitimise.
		ColourLegendNote = FString::Printf(
			TEXT("2-means over %d chain centroids, atom-weighted. Mass ratio %.2f:1, lobe separation %.2f x "
				 "the within-lobe spread. %s"),
			NumChains, MassRatio, SeparationRatio,
			SeparationRatio < 1.f
				? TEXT("BELOW 1: these may not be two lobes -- do not caption this as a subunit split.")
				: TEXT("Above 1: the two lobes are separated, so the two-entry key is honest."));
	}

	OutInfo = FString::Printf(
		TEXT("coloured by subunit (geometry-derived, 2-means over %d chain centroids)\n")
		TEXT("    large / blue  : %6d atoms in %2d chains\n")
		TEXT("    small / orange: %6d atoms in %2d chains\n")
		TEXT("    mass ratio %.2f : 1  |  lobe separation %.1f uu against a mean spread of %.1f uu = %.2f\n")
		TEXT("    %s"),
		NumChains,
		Atoms[Large], Chains[Large], Atoms[1 - Large], Chains[1 - Large],
		MassRatio, Separation, Spread, SeparationRatio,
		SeparationRatio < 1.f
			? TEXT("WARNING: separation below the spread -- these may not be two lobes. Do not use this figure.")
			: TEXT("the two lobes are separated: the encoding is enumerable and a two-entry legend is honest."));

	UE_LOG(LogTemp, Display, TEXT("[AtomInstancer] %s"), *OutInfo);
	return true;
}

bool UAtomInstancer::ColourByElement(FString& OutInfo)
{
	if (!AtomISM || AtomElements.Num() == 0)
	{
		OutInfo = TEXT("no elements recovered: run unrealvis.MolElements first");
		return false;
	}
	for (int32 i = 0; i < AtomElements.Num(); ++i)
	{
		const FLinearColor C(UnrealVisElements::Cpk(AtomElements[i]));
		AtomISM->SetCustomDataValue(i, 1, C.R, false);
		AtomISM->SetCustomDataValue(i, 2, C.G, false);
		AtomISM->SetCustomDataValue(i, 3, C.B, false);
	}
	AtomISM->MarkRenderStateDirty();

	// ---- colour key ----
	// Built from the elements the FILE contains, never from the 19-entry table: printing rows for
	// elements that are absent would key a figure of a different molecule. Ordered by abundance so
	// the rows a reader needs first are first, and so the long tail of ions is visibly a tail.
	{
		TMap<FString, int32> Histogram;
		for (const FString& E : AtomElements)
		{
			Histogram.FindOrAdd(E) += 1;
		}

		ColourLegend.Reset();
		ColourLegend.Reserve(Histogram.Num());
		for (const TPair<FString, int32>& Pair : Histogram)
		{
			FMolLegendEntry Entry;
			Entry.Label = Pair.Key;
			Entry.Colour = FLinearColor(UnrealVisElements::Cpk(Pair.Key));
			Entry.AtomCount = Pair.Value;
			Entry.Fraction = (float)Pair.Value / FMath::Max(AtomElements.Num(), 1);
			ColourLegend.Add(Entry);
		}
		ColourLegend.Sort([](const FMolLegendEntry& A, const FMolLegendEntry& B) { return A.AtomCount > B.AtomCount; });

		ColourLegendTitle = TEXT("Element (CPK / Jmol)");
		ColourLegendNote = FString::Printf(
			TEXT("%d elements over %d atoms, Jmol convention. At assembly scale this encoding averages to "
				 "grey -- it is the close-up key, not the overview one."),
			ColourLegend.Num(), AtomElements.Num());
	}

	OutInfo = FString::Printf(TEXT("coloured %d atoms by element (CPK)"), AtomElements.Num());
	UE_LOG(LogTemp, Display, TEXT("[AtomInstancer] %s"), *OutInfo);
	return true;
}

bool UAtomInstancer::LoadFromPdb(const FString& PdbPath, FString& OutInfo, float VdwFraction,
	float UuPerAngstrom, bool bIncludeWater, bool bIncludeHetatm, bool bAppend)
{
	using namespace UnrealVisPdb;

	TArray<FString> Lines;
	if (!FFileHelper::LoadFileToStringArray(Lines, *PdbPath))
	{
		OutInfo = FString::Printf(TEXT("cannot read %s"), *PdbPath);
		return false;
	}

	// 1.0 is not a guess: the spawner's own placement measures at exactly 1 uu per Angstrom
	// (instance[i] == record[i] to four decimals, match verified at 100 %), so loading at this scale
	// puts atoms where the existing camera framing, bounds and measurements already expect them.
	const float Scale = (UuPerAngstrom > 0.f) ? UuPerAngstrom : 1.f;
	const float Fraction = FMath::Max(VdwFraction, 0.001f);

	if (!bAppend)
	{
		ResetInstances();
		AtomElements.Reset();
		AtomChains.Reset();
	}

	constexpr int32 XStart = 30, YStart = 38, ZStart = 46, CoordLen = 8;
	constexpr int32 ChainStart = 21, ChainLen = 1;
	constexpr int32 AltLocStart = 16, AltLocLen = 1;

	// The pdb-bundle format re-labels chains per file, so 'a' in bundle 1 and 'a' in bundle 2 are
	// DIFFERENT chains. Merging them under one label would make the chain colouring assert a quaternary
	// structure that does not exist. Prefixing with the bundle number keeps them distinct; the prefix
	// is derived from the filename rather than from load order, so the same file always yields the same
	// labels whatever order it was loaded in.
	FString ChainPrefix;
	{
		const FString Base = FPaths::GetBaseFilename(PdbPath).ToLower();
		int32 At = INDEX_NONE;
		if (Base.FindLastChar('e', At))   // ...bundl'e'<N>
		{
			const FString Tail = Base.Mid(At + 1);
			if (!Tail.IsEmpty() && FChar::IsDigit(Tail[0]) && Base.Contains(TEXT("bundle")))
			{
				ChainPrefix = Tail + TEXT(":");
			}
		}
	}

	int32 Added = 0, SkippedWater = 0, SkippedHetatm = 0, SkippedAltLoc = 0;
	TMap<FString, int32> Composition;
	TSet<FString> Chains;

	for (const FString& L : Lines)
	{
		const FString Record = Field(L, RecordStart, RecordLen);
		const bool bAtom = (Record == TEXT("ATOM"));
		const bool bHet = (Record == TEXT("HETATM"));
		if (!bAtom && !bHet)
		{
			continue;
		}
		if (bHet && !bIncludeHetatm)
		{
			++SkippedHetatm;
			continue;
		}

		const FString ResName = Field(L, ResNameStart, ResNameLen).ToUpper();
		if (!bIncludeWater && (ResName == TEXT("HOH") || ResName == TEXT("WAT")))
		{
			++SkippedWater;
			continue;
		}

		// Alternate conformations: keep the first only. Two atoms at one site are invisible on screen
		// and silently double the local density, which would corrupt any density-based reading.
		const FString AltLoc = Field(L, AltLocStart, AltLocLen);
		if (!AltLoc.IsEmpty() && AltLoc != TEXT("A"))
		{
			++SkippedAltLoc;
			continue;
		}

		FString Element = Field(L, ElementStart, ElementLen).ToUpper();
		if (Element.IsEmpty())
		{
			const FString Name = Field(L, 12, 4);
			for (TCHAR Ch : Name)
			{
				if (FChar::IsAlpha(Ch)) { Element = FString::Chr(FChar::ToUpper(Ch)); break; }
			}
		}

		const FVector Position(
			FCString::Atod(*Field(L, XStart, CoordLen)) * Scale,
			FCString::Atod(*Field(L, YStart, CoordLen)) * Scale,
			FCString::Atod(*Field(L, ZStart, CoordLen)) * Scale);

		FString Chain = Field(L, ChainStart, ChainLen);
		if (Chain.IsEmpty()) { Chain = TEXT("-"); }
		Chain = ChainPrefix + Chain;

		const float Radius = UnrealVisElements::VdW(Element) * Scale * Fraction;
		const FLinearColor Colour(UnrealVisElements::Cpk(Element));
		const float Beta = FCString::Atof(*Field(L, BetaStart, BetaLen));

		// Element, chain and B-factor are known HERE, at spawn. That is the whole advantage over the
		// recovery path: nothing has to be matched back to the file afterwards, so nothing can be
		// matched back wrongly.
		AddAtom(Position, Radius, Colour, Beta);
		AtomElements.Add(Element);
		AtomChains.Add(Chain);

		Composition.FindOrAdd(Element.IsEmpty() ? TEXT("?") : Element)++;
		Chains.Add(Chain);
		++Added;
	}

	if (Added == 0)
	{
		OutInfo = FString::Printf(TEXT("%s: no usable records"), *FPaths::GetCleanFilename(PdbPath));
		return false;
	}

	// Exact by construction here, not fitted: we placed these atoms ourselves at this scale.
	MeasuredUuPerAngstrom = Scale;
	MeasuredScaleResidual = 0.f;
	bScalarFromSpawner = true;
	ScalarSourceInfo = FString::Printf(TEXT("%s (loaded directly, B-factor exact per atom)"),
		*FPaths::GetCleanFilename(PdbPath));
	bSortedScalarsDirty = true;
	// The Blueprint's loose spline-mesh bonds belong to the OLD atom set and now point at nothing that
	// exists. Leaving them visible would draw 28,911 sticks through a molecule they no longer connect.
	SetBondsVisible(false);

	Composition.ValueSort([](int32 L, int32 R) { return L > R; });
	FString CompStr;
	int32 Shown = 0;
	for (const TPair<FString, int32>& KV : Composition)
	{
		if (Shown++ >= 8) { break; }
		CompStr += FString::Printf(TEXT(" %s x%d"), *KV.Key, KV.Value);
	}

	OutInfo = FString::Printf(
		TEXT("%s: loaded %d atoms (%d total) | %d chain(s) | skipped %d water, %d HETATM, %d altLoc | %.2f x vdW at %.4f uu/A | composition:%s"),
		*FPaths::GetCleanFilename(PdbPath), Added, AtomCentres.Num(), Chains.Num(),
		SkippedWater, SkippedHetatm, SkippedAltLoc, Fraction, Scale, *CompStr);
	UE_LOG(LogTemp, Display, TEXT("[AtomInstancer] %s"), *OutInfo);
	return true;
}

bool UAtomInstancer::AutoApplyElements(float RadiusScale, FString& OutInfo)
{
	const FString Dir = FPaths::ProjectDir() / TEXT("Data/Molecular");
	TArray<FString> Files;
	IFileManager::Get().FindFiles(Files, *(Dir / TEXT("*.pdb")), true, false);
	FString Report;
	for (const FString& File : Files)
	{
		FString Info;
		if (ApplyElementsFromPdb(Dir / File, RadiusScale, Info))
		{
			OutInfo = Info;
			return true;
		}
		Report += FString::Printf(TEXT("\n  %s"), *Info);
	}
	OutInfo = FString::Printf(TEXT("no .pdb in %s aligns with this molecule:%s"), *Dir, *Report);
	UE_LOG(LogTemp, Warning, TEXT("[AtomInstancer] %s"), *OutInfo);
	return false;
}

void UAtomInstancer::SetAtomsVisible(bool bShow)
{
	if (AtomISM)
	{
		AtomISM->SetVisibility(bShow, /*bPropagateToChildren=*/false);
	}
	UE_LOG(LogTemp, Display, TEXT("[AtomInstancer] AtomISM visible=%d (%d instances)"),
		AtomISM && AtomISM->IsVisible() ? 1 : 0, AtomISM ? AtomISM->GetInstanceCount() : 0);
}

void UAtomInstancer::SetBondsVisible(bool bShow)
{
	if (BondISM)
	{
		BondISM->SetVisibility(bShow, /*bPropagateToChildren=*/false);
	}
	BuildLegacyBondMap();
	for (const TWeakObjectPtr<USplineMeshComponent>& W : LegacyBonds)
	{
		if (USplineMeshComponent* S = W.Get())
		{
			S->SetVisibility(bShow, /*bPropagateToChildren=*/false);
		}
	}
	UE_LOG(LogTemp, Display, TEXT("[AtomInstancer] bonds visible=%d (%d instanced, %d legacy spline meshes)"),
		bShow ? 1 : 0, BondISM ? BondISM->GetInstanceCount() : 0, LegacyBonds.Num());
}

void UAtomInstancer::ScaleAtomRadii(float Multiplier)
{
	if (!AtomISM)
	{
		return;
	}
	const int32 N = AtomISM->GetInstanceCount();
	for (int32 i = 0; i < N; ++i)
	{
		if (AtomRadii.IsValidIndex(i))
		{
			AtomISM->SetCustomDataValue(i, 0, AtomRadii[i] * Multiplier, /*bMarkRenderStateDirty=*/false);
		}
	}
	AtomISM->MarkRenderStateDirty();
	bBandActive = true;   // so ClearScalarBand() puts the authored radii back
	UE_LOG(LogTemp, Display, TEXT("[AtomInstancer] custom data [0] scaled by %.2f on %d instances -- if nothing changed size, the material does not read it"),
		Multiplier, N);
}

// -------------------------------------------------------------------------------------------------
// GROUND TRUTH FOR THE MOLECULAR SCENE.
//
// Exists because "the atoms look too small" has at least four causes that are indistinguishable on
// screen: the radius written on the CPU, the radius the GPU actually reads, the mesh the instances use,
// and the camera simply being far away. Each is cheap to print and impossible to infer from a
// screenshot; printing all four at once costs one command and settles the question in one run instead
// of one build per hypothesis.
//
// The packing test is the one that answers the question the figure asks. Space-filling is DEFINED by
// bonded neighbours interpenetrating (carbon vdW 1.70 A against a 1.5 A C-C bond), so 2r/d is the
// number that says whether the surface can merge -- not whether the spheres look big.
// -------------------------------------------------------------------------------------------------

bool UAtomInstancer::GetMolecularBounds(FVector& OutOrigin, FVector& OutExtent) const
{
	OutOrigin = FVector::ZeroVector;
	OutExtent = FVector::ZeroVector;

	if (AtomCentres.Num() == 0)
	{
		return false;
	}

	FBox Box(ForceInit);
	for (const FVector& C : AtomCentres)
	{
		Box += C;
	}

	// The centres are points; the drawn surface reaches one radius further in every direction.
	float MaxRadius = 0.f;
	for (const float R : AtomRadii)
	{
		MaxRadius = FMath::Max(MaxRadius, R);
	}
	Box = Box.ExpandBy(MaxRadius);

	OutOrigin = Box.GetCenter();
	OutExtent = Box.GetExtent();
	return true;
}

bool UAtomInstancer::GetMolecularSphere(FVector& OutCentre, float& OutRadius) const
{
	OutCentre = FVector::ZeroVector;
	OutRadius = 0.f;

	if (AtomCentres.Num() == 0)
	{
		return false;
	}

	FBox Box(ForceInit);
	for (const FVector& C : AtomCentres)
	{
		Box += C;
	}
	OutCentre = Box.GetCenter();

	// MEASURED, not derived from the box. Box.GetExtent().Size() is the radius of the sphere
	// CIRCUMSCRIBING the box -- for a roughly globular structure that is about sqrt(3) too large, and
	// every quantity computed from it (how much of the frame is filled, how many pixels an atom gets)
	// inherits the same factor. This is the identical mistake that FBoxSphereBounds::SphereRadius makes
	// under bounds extension and that SphereMeshRadius() above exists to avoid; the fix is the same one
	// the engine's own mesh builder uses (StaticMeshBuilder.cpp:1093): take the largest distance from
	// the centre to an actual point.
	double MaxDistSq = 0.0;
	for (const FVector& C : AtomCentres)
	{
		MaxDistSq = FMath::Max(MaxDistSq, FVector::DistSquared(C, OutCentre));
	}

	float MaxRadius = 0.f;
	for (const float R : AtomRadii)
	{
		MaxRadius = FMath::Max(MaxRadius, R);
	}

	// The centres are points; the drawn surface reaches one atom radius further out.
	OutRadius = (float)FMath::Sqrt(MaxDistSq) + MaxRadius;
	return true;
}

FString UAtomInstancer::DescribeState() const
{
	FString Out = TEXT("[UnrealVis] MolDiag\n");

	if (!AtomISM)
	{
		return Out + TEXT("  no atom ISM on this component\n");
	}

	const int32 N = AtomISM->GetInstanceCount();
	const UStaticMesh* Mesh = AtomISM->GetStaticMesh();
	const UMaterialInterface* Mat = AtomISM->GetMaterial(0);

	Out += FString::Printf(TEXT("  path                : %s (unrealvis.SphereBaseline %d)\n"),
		bSphereActive ? TEXT("SPHERE BASELINE -- radius lives in the instance transform")
					  : TEXT("impostor quad -- radius lives in custom data [0]"),
		CVarSphereBaseline.GetValueOnGameThread());

	if (Mesh)
	{
		const FBoxSphereBounds B = Mesh->GetBounds();
		Out += FString::Printf(TEXT("  atom mesh           : %-16s box half-extent (%.2f, %.2f, %.2f) | bounds sphere r %.2f\n"),
			*Mesh->GetName(), B.BoxExtent.X, B.BoxExtent.Y, B.BoxExtent.Z, B.SphereRadius);
	}
	else
	{
		Out += TEXT("  atom mesh           : <none>  -- nothing can rasterise\n");
	}
	Out += FString::Printf(TEXT("  atom material       : %s\n"), Mat ? *Mat->GetName() : TEXT("<none>"));

	Out += FString::Printf(TEXT("  instances           : %d atoms | %d instanced bonds | %d legacy spline bonds\n"),
		N, BondISM ? BondISM->GetInstanceCount() : 0, LegacyBonds.Num());
	Out += FString::Printf(TEXT("  measured scale      : %.4f uu/A (fit residual %.2f %%)%s\n"),
		MeasuredUuPerAngstrom, MeasuredScaleResidual * 100.f,
		MeasuredUuPerAngstrom <= 0.f ? TEXT("  -- NOT measured: MolRep will refuse") : TEXT(""));
	Out += FString::Printf(TEXT("  elements / chains   : %d / %d recovered\n"), AtomElements.Num(), AtomChains.Num());

	if (N == 0 || AtomRadii.Num() == 0)
	{
		return Out + TEXT("  no atoms loaded -- run unrealvis.MolLoad\n");
	}

	// ---- radius, CPU side ----
	float RMin = TNumericLimits<float>::Max(), RMax = 0.f;
	double RSum = 0.0;
	for (const float R : AtomRadii)
	{
		RMin = FMath::Min(RMin, R);
		RMax = FMath::Max(RMax, R);
		RSum += R;
	}
	const float RMean = (float)(RSum / AtomRadii.Num());
	Out += FString::Printf(TEXT("  authored radius     : min %.3f  mean %.3f  max %.3f uu  (CPU cache)\n"),
		RMin, RMean, RMax);

	// ---- radius, as the renderer reads it ----
	// The CPU cache and the GPU buffer are two different facts. They disagree whenever a band is left
	// applied, or whenever something wrote custom data without going through this component.
	const int32 Stride = AtomISM->NumCustomDataFloats;
	if (Stride > 0)
	{
		const TArray<float>& Data = AtomISM->PerInstanceSMCustomData;
		int32 Mismatch = 0, Zeroed = 0, FirstBad = INDEX_NONE;
		for (int32 i = 0; i < N && AtomRadii.IsValidIndex(i); ++i)
		{
			const int32 Base = i * Stride;
			if (!Data.IsValidIndex(Base)) { break; }
			if (Data[Base] == 0.f) { ++Zeroed; }
			if (!FMath::IsNearlyEqual(Data[Base], AtomRadii[i], 1e-4f))
			{
				++Mismatch;
				if (FirstBad == INDEX_NONE) { FirstBad = i; }
			}
		}
		Out += FString::Printf(TEXT("  radius on the GPU   : custom data [0] matches the cache on %d/%d, %d zeroed (band %s)\n"),
			N - Mismatch, N, Zeroed, bBandActive ? TEXT("ACTIVE") : TEXT("clear"));
		if (FirstBad != INDEX_NONE)
		{
			const int32 Base = FirstBad * Stride;
			Out += FString::Printf(TEXT("      first difference  : i=%d authored %.4f  gpu %.4f\n"),
				FirstBad, AtomRadii[FirstBad], Data[Base]);
		}
	}
	else
	{
		Out += TEXT("  radius on the GPU   : NumCustomDataFloats = 0 -- the material cannot read a per-atom radius\n");
	}

	// ---- instance transform scale ----
	FTransform T0;
	AtomISM->GetInstanceTransform(0, T0, /*bWorldSpace=*/true);
	const FVector S0 = T0.GetScale3D();
	Out += FString::Printf(TEXT("  instance[0] scale   : (%.4f, %.4f, %.4f)  -- impostor path expects 1.0; sphere path expects r/meshRadius\n"),
		S0.X, S0.Y, S0.Z);

	// ---- packing: is this really space-filling? ----
	// Consecutive records in a .pdb are overwhelmingly bonded neighbours within a residue, so the median
	// consecutive distance is a robust stand-in for bond length without building a neighbour structure.
	// Median, not mean: chain breaks put a handful of huge distances in the sample.
	if (AtomCentres.Num() > 2)
	{
		TArray<float> D;
		const int32 Step = FMath::Max(1, AtomCentres.Num() / 5000);
		for (int32 i = 0; i + 1 < AtomCentres.Num(); i += Step)
		{
			D.Add((float)FVector::Dist(AtomCentres[i], AtomCentres[i + 1]));
		}
		D.Sort();
		const float Median = D[D.Num() / 2];
		const float Overlap = (Median > KINDA_SMALL_NUMBER) ? (2.f * RMean / Median) : 0.f;
		Out += FString::Printf(TEXT("  packing test        : median consecutive-atom distance %.3f uu over %d pairs\n"),
			Median, D.Num());
		Out += FString::Printf(TEXT("                        2 x mean radius / distance = %.2f  -> %s\n"),
			Overlap,
			Overlap >= 1.f ? TEXT("neighbours DO interpenetrate: this is space-filling")
						   : TEXT("neighbours DO NOT touch: the radii are too small for space-filling"));
	}

	// ---- how big is an atom on screen right now ----
	// The last hypothesis, and the cheapest one to be wrong about: correct radii seen from far away are
	// indistinguishable from small radii seen from close.
	if (const UWorld* World = GetWorld())
	{
		if (const APlayerController* PC = World->GetFirstPlayerController())
		{
			if (const APlayerCameraManager* Cam = PC->PlayerCameraManager)
			{
				FVector Centre;
				float StructureRadius = 0.f;
				GetMolecularSphere(Centre, StructureRadius);

				// Printed next to it so the two are never confused again: the box half-extent is what a
				// framing call consumes, the sphere radius is what decides pixels.
				FVector BoxOrigin, BoxExtent;
				GetMolecularBounds(BoxOrigin, BoxExtent);

				const FVector CamLoc = Cam->GetCameraLocation();
				const float Dist = (float)FVector::Dist(CamLoc, Centre);
				const float FovDeg = Cam->GetFOVAngle();

				FVector2D Viewport(1920.f, 1080.f);
				bool bViewportKnown = false;
				if (GEngine && GEngine->GameViewport)
				{
					GEngine->GameViewport->GetViewportSize(Viewport);
					bViewportKnown = (Viewport.X > 0.f);
				}

				// GetViewportSize reports WINDOW pixels. What is actually rasterised is that times
				// r.ScreenPercentage, and the still preset sets it to 150 -- so reading the window size
				// alone understates the rendered pixels by half and would make the figure look worse on
				// paper than it is. Fold it in and SAY that it was folded in.
				float ScreenPct = 100.f;
				if (IConsoleVariable* Sp = IConsoleManager::Get().FindConsoleVariable(TEXT("r.ScreenPercentage")))
				{
					ScreenPct = FMath::Max(1.f, Sp->GetFloat());
				}
				const float SuperSample = ScreenPct / 100.f;

				const float HalfTan = FMath::Tan(FMath::DegreesToRadians(FovDeg * 0.5f));
				const float PxPerUU = (Dist > KINDA_SMALL_NUMBER && HalfTan > KINDA_SMALL_NUMBER)
					? ((float)Viewport.X * 0.5f * SuperSample) / (Dist * HalfTan) : 0.f;

				Out += FString::Printf(TEXT("  structure           : centre (%.0f, %.0f, %.0f) | sphere radius %.1f uu (box half-extent %.0f, %.0f, %.0f) | camera %.1f uu away | FOV %.1f deg\n"),
					Centre.X, Centre.Y, Centre.Z, StructureRadius,
					BoxExtent.X, BoxExtent.Y, BoxExtent.Z, Dist, FovDeg);
				Out += FString::Printf(TEXT("  on screen           : window %.0fx%.0f%s x %.0f %% screen percentage | mean atom = %.2f px radius | whole structure = %.0f px radius\n"),
					Viewport.X, Viewport.Y, bViewportKnown ? TEXT("") : TEXT(" (ASSUMED, no game viewport)"),
					ScreenPct, RMean * PxPerUU, StructureRadius * PxPerUU);

				// The invariant that decides the figure, and the reason "move the camera closer" is only
				// half an answer: this ratio is pure geometry, so no distance and no FOV changes it. The
				// two levers on atom pixels are how much of the frame the structure fills, and resolution.
				const float Fill = (Viewport.Y > 0.f) ? (2.f * StructureRadius * PxPerUU) / ((float)Viewport.Y * SuperSample) : 0.f;
				Out += FString::Printf(TEXT("                        atom / structure = %.2f %% (invariant: no distance or FOV changes it) | structure fills %.0f %% of frame height\n"),
					(StructureRadius > 0.f) ? (RMean / StructureRadius) * 100.f : 0.f, Fill * 100.f);
				if (RMean * PxPerUU < 3.f)
				{
					Out += FString::Printf(TEXT("      an atom is under 3 px: fill the frame (unrealvis.MolFrame) and add resolution. At 100 %% fill this view gives %.1f px.\n"),
						(Fill > KINDA_SMALL_NUMBER) ? (RMean * PxPerUU / Fill) : 0.f);
				}
			}
		}
	}

	return Out;
}

void UAtomInstancer::GetScalarStats(float& OutMin, float& OutMax, int32& OutCount) const
{
	EnsureSortedScalars();
	OutCount = SortedScalars.Num();
	OutMin = OutCount ? SortedScalars[0] : 0.f;
	OutMax = OutCount ? SortedScalars.Last() : 0.f;
}

void UAtomInstancer::GetAtomCounts(int32& OutVisible, int32& OutTotal) const
{
	OutTotal = AtomRadii.Num();
	OutVisible = OutTotal;
	if (!bBandActive || !AtomISM)
	{
		return;
	}

	OutVisible = 0;
	if (bSphereActive)
	{
		for (int32 i = 0; i < OutTotal; ++i)
		{
			FTransform T;
			AtomISM->GetInstanceTransform(i, T, true);
			OutVisible += T.GetScale3D().X > KINDA_SMALL_NUMBER ? 1 : 0;
		}
		return;
	}

	const int32 Stride = AtomISM->NumCustomDataFloats;
	const TArray<float>& Data = AtomISM->PerInstanceSMCustomData;
	for (int32 i = 0; i < OutTotal; ++i)
	{
		const int32 Base = i * Stride;
		if (Base < Data.Num() && Data[Base] > KINDA_SMALL_NUMBER)
		{
			++OutVisible;
		}
	}
}

// ---------------------------------------------------------------------------
// Console access, so the molecular band is drivable in Standalone exactly like
// the point-cloud one (unrealvis.LidarBand) -- benchmarks have no UI.
//   unrealvis.MolBand <min 0..1> <max 0..1> [invert 0|1] [linear 0|1]
//   unrealvis.MolBandClear
//   unrealvis.MolBandStats [occupancy 0|1]
// ---------------------------------------------------------------------------

namespace
{
	UAtomInstancer* FindLiveInstancer(UWorld* World)
	{
		if (!World)
		{
			return nullptr;
		}
		for (TObjectIterator<UAtomInstancer> It; It; ++It)
		{
			UAtomInstancer* Instancer = *It;
			if (Instancer && !Instancer->IsTemplate() && IsValid(Instancer) && Instancer->GetWorld() == World)
			{
				return Instancer;
			}
		}
		return nullptr;
	}
}

static FAutoConsoleCommandWithWorldAndArgs GMolBandCommand(
	TEXT("unrealvis.MolBand"),
	TEXT("Band the molecule on its per-atom scalar (B-factor). Args: <min 0..1> <max 0..1> [invert 0|1] [linear 0|1]"),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World)
	{
		UAtomInstancer* Instancer = FindLiveInstancer(World);
		if (!Instancer)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] MolBand: no molecule loaded in this world."));
			return;
		}
		if (Args.Num() < 2)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] MolBand: need <min> <max>."));
			return;
		}
		if (!Instancer->HasPerAtomScalar())
		{
			FString Info;
			if (!Instancer->AutoLoadPerAtomScalar(false, Info))
			{
				UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] MolBand: %s"), *Info);
				return;
			}
		}

		const float Lo = FCString::Atof(*Args[0]);
		const float Hi = FCString::Atof(*Args[1]);
		const bool bInvert = Args.Num() > 2 && FCString::Atoi(*Args[2]) != 0;
		const bool bLinear = Args.Num() > 3 && FCString::Atoi(*Args[3]) != 0;

		float AbsMin = 0.f, AbsMax = 0.f;
		const double Start = FPlatformTime::Seconds();
		const int32 Kept = Instancer->ApplyScalarBand(Lo, Hi, !bLinear, bInvert, AbsMin, AbsMax);
		const double Ms = (FPlatformTime::Seconds() - Start) * 1000.0;

		int32 Visible = 0, Total = 0;
		Instancer->GetAtomCounts(Visible, Total);
		UE_LOG(LogTemp, Display,
			TEXT("[UnrealVis] MolBand %s%.0f-%s%.0f%s | kept %d / %d atoms (%.1f %%) | B-factor [%.2f, %.2f] | %.0f ms"),
			bLinear ? TEXT("") : TEXT("p"), Lo * 100.f,
			bLinear ? TEXT("") : TEXT("p"), Hi * 100.f,
			bInvert ? TEXT(" inverted") : TEXT(""),
			Kept, Total, Total ? (100.f * Kept / Total) : 0.f, AbsMin, AbsMax, Ms);
	}));

static FAutoConsoleCommandWithWorldAndArgs GMolBandClearCommand(
	TEXT("unrealvis.MolBandClear"),
	TEXT("Restore every atom and bond. The benchmark baseline."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>&, UWorld* World)
	{
		if (UAtomInstancer* Instancer = FindLiveInstancer(World))
		{
			Instancer->ClearScalarBand();
			UE_LOG(LogTemp, Display, TEXT("[UnrealVis] MolBand cleared."));
		}
	}));

// Prints what is ACTUALLY rendering the molecule, because "the band computed but nothing moved" has
// two indistinguishable causes: the atoms on screen are not the instances we hide (the spawner still
// creates loose StaticMeshComponents alongside AddAtom), or they are the instances but drawn as sphere
// meshes, which ignore the custom-data radius we zero. Guessing between the two costs an evening.
/** Defined further down, next to its own console command; declared here so MolStatus can call it. */
static void LogMolProbe(UWorld* World, const TArray<FString>& Args);

static FAutoConsoleCommandWithWorldAndArgs GMolStatusCommand(
	TEXT("unrealvis.MolStatus"),
	TEXT("What is rendering the molecule: instances vs loose components, mesh/material in use, band state."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World)
	{
		UAtomInstancer* Instancer = FindLiveInstancer(World);
		if (!Instancer)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] MolStatus: no UAtomInstancer in this world."));
			return;
		}

		// Geometry probe first: it is what distinguishes "the instances are not where the .pdb says"
		// from "they do not stay where they were put", and both were live questions when this was added.
		LogMolProbe(World, Args);

		auto Describe = [](UHierarchicalInstancedStaticMeshComponent* ISM, const TCHAR* Label)
		{
			if (!ISM)
			{
				UE_LOG(LogTemp, Display, TEXT("[UnrealVis]   %s: <null>"), Label);
				return;
			}
			const UStaticMesh* Mesh = ISM->GetStaticMesh();
			const UMaterialInterface* Mat = ISM->GetMaterial(0);
			UE_LOG(LogTemp, Display, TEXT("[UnrealVis]   %s: %d instances | mesh=%s | material=%s | visible=%d"),
				Label, ISM->GetInstanceCount(),
				Mesh ? *Mesh->GetName() : TEXT("<none>"),
				Mat ? *Mat->GetName() : TEXT("<none>"),
				ISM->IsVisible() ? 1 : 0);
		};

		Describe(Instancer->AtomISM, TEXT("AtomISM"));
		Describe(Instancer->BondISM, TEXT("BondISM"));

		// Loose primitives spawned by the Blueprint alongside the instancer. If this is non-zero the
		// molecule on screen is (at least partly) NOT what the band touches.
		int32 LooseSM = 0, LooseSpline = 0, HiddenSpline = 0;
		FString SplineMat;
		if (AActor* Owner = Instancer->GetOwner())
		{
			TArray<UStaticMeshComponent*> Components;
			Owner->GetComponents<UStaticMeshComponent>(Components);
			for (const UStaticMeshComponent* C : Components)
			{
				if (C->IsA<UInstancedStaticMeshComponent>())
				{
					continue;
				}
				if (C->IsA<USplineMeshComponent>())
				{
					++LooseSpline;
					if (!C->IsVisible()) { ++HiddenSpline; }
					if (SplineMat.IsEmpty())
					{
						const UMaterialInterface* M = C->GetMaterial(0);
						SplineMat = M ? M->GetName() : TEXT("<none>");
					}
				}
				else { ++LooseSM; }
			}
		}
		UE_LOG(LogTemp, Display,
			TEXT("[UnrealVis]   loose StaticMeshComponents=%d | SplineMeshComponents=%d (material=%s, %d hidden by the band) %s"),
			LooseSM, LooseSpline, SplineMat.IsEmpty() ? TEXT("-") : *SplineMat, HiddenSpline,
			(LooseSM > 0) ? TEXT("<-- loose atom meshes: the band does NOT touch them") : TEXT(""));

		// What the per-instance COLOUR channel actually carries. A material that reads custom data
		// [1..3] can only show what the spawner wrote there: if the Blueprint passes one constant
		// colour to AddAtom, wiring the material changes nothing and the molecule stays monochrome.
		if (UHierarchicalInstancedStaticMeshComponent* ISM = Instancer->AtomISM)
		{
			const int32 Stride = ISM->NumCustomDataFloats;
			const TArray<float>& Data = ISM->PerInstanceSMCustomData;
			const int32 N = ISM->GetInstanceCount();
			if (Stride >= 4 && N > 0)
			{
				TSet<uint32> Distinct;
				FVector3f Lo(TNumericLimits<float>::Max()), Hi(-TNumericLimits<float>::Max());
				FString Samples;
				for (int32 i = 0; i < N; ++i)
				{
					const int32 B = i * Stride;
					if (!Data.IsValidIndex(B + 3)) { break; }
					const FVector3f C(Data[B + 1], Data[B + 2], Data[B + 3]);
					Lo = FVector3f::Min(Lo, C);
					Hi = FVector3f::Max(Hi, C);
					// Quantise to 1/255 before counting: float noise would inflate the distinct count.
					Distinct.Add((uint32)(FMath::Clamp(C.X, 0.f, 1.f) * 255) << 16
						| (uint32)(FMath::Clamp(C.Y, 0.f, 1.f) * 255) << 8
						| (uint32)(FMath::Clamp(C.Z, 0.f, 1.f) * 255));
					if (i < 3) { Samples += FString::Printf(TEXT(" (%.2f,%.2f,%.2f)"), C.X, C.Y, C.Z); }
				}
				UE_LOG(LogTemp, Display,
					TEXT("[UnrealVis]   atom colour (custom data [1..3]): %d distinct | R[%.2f-%.2f] G[%.2f-%.2f] B[%.2f-%.2f] | first:%s%s"),
					Distinct.Num(), Lo.X, Hi.X, Lo.Y, Hi.Y, Lo.Z, Hi.Z, *Samples,
					Distinct.Num() <= 1 ? TEXT("  <-- ONE colour: the spawner never varied it, no material change can help") : TEXT(""));
			}
		}

		// Distinct radii. If the spawner derives the radius from the element (van der Waals), then the
		// set of distinct radii IS the set of elements present, and the molecule can be coloured with
		// no Blueprint change at all -- which matters because the colour channel it writes is constant.
		{
			TMap<float, int32> Radii;
			int32 VisibleAtoms = 0, TotalAtoms = 0;
			Instancer->GetAtomCounts(VisibleAtoms, TotalAtoms);
			if (UHierarchicalInstancedStaticMeshComponent* ISM = Instancer->AtomISM)
			{
				const int32 Stride = ISM->NumCustomDataFloats;
				const TArray<float>& Data = ISM->PerInstanceSMCustomData;
				for (int32 i = 0; i < ISM->GetInstanceCount() && Stride > 0; ++i)
				{
					const int32 B = i * Stride;
					if (!Data.IsValidIndex(B)) { break; }
					Radii.FindOrAdd(FMath::RoundToFloat(Data[B] * 1000.f) / 1000.f)++;
				}
			}
			Radii.ValueSort([](int32 L, int32 R) { return L > R; });
			FString List;
			int32 Shown = 0;
			for (const TPair<float, int32>& KV : Radii)
			{
				if (Shown++ >= 8) { break; }
				List += FString::Printf(TEXT(" %.3f(x%d)"), KV.Key, KV.Value);
			}
			UE_LOG(LogTemp, Display, TEXT("[UnrealVis]   distinct atom radii: %d |%s"), Radii.Num(), *List);
		}

		// Default Lit with no light in the level renders every base colour black, which looks exactly
		// like a material that ignores the colour channel.
		{
			int32 NumLights = 0;
			FString Kinds;
			for (TObjectIterator<ULightComponent> It; It; ++It)
			{
				ULightComponent* L = *It;
				if (!L || L->IsTemplate() || L->GetWorld() != World || !L->IsVisible()) { continue; }
				++NumLights;
				Kinds += FString::Printf(TEXT(" %s(%.0f)"), *L->GetClass()->GetName(), L->Intensity);
			}
			UE_LOG(LogTemp, Display, TEXT("[UnrealVis]   lights in world: %d%s %s"),
				NumLights, *Kinds,
				NumLights == 0 ? TEXT("<-- no light: every Default Lit base colour renders black") : TEXT(""));
		}

		int32 Visible = 0, Total = 0;
		Instancer->GetAtomCounts(Visible, Total);
		float Min = 0.f, Max = 0.f; int32 Count = 0;
		Instancer->GetScalarStats(Min, Max, Count);
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis]   band: %d/%d atoms visible | scalar: %d values [%.2f, %.2f] from %s"),
			Visible, Total, Count, Min, Max, *Instancer->GetScalarSource());
	}));

// MolStatus reports what the INSTANCER owns. That was not enough: on 1EQU the atoms were correctly
// hidden (1112/1894), the legacy spline bonds were correctly hidden, and the screen did not change --
// so something else is drawing the molecule, and MolStatus could not see it (it skips every
// InstancedStaticMeshComponent that is not AtomISM/BondISM, so a second, older ISM on the same
// Blueprint would be invisible to it). This lists every visible primitive in the world, by actor.
static FAutoConsoleCommandWithWorldAndArgs GMolInventoryCommand(
	TEXT("unrealvis.MolInventory"),
	TEXT("Every actor drawing something, with per-class component counts. Finds the geometry the band does not own."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World)
	{
		if (!World)
		{
			return;
		}
		const int32 MinPrims = (Args.Num() > 0) ? FCString::Atoi(*Args[0]) : 4;

		struct FRow
		{
			FString Actor;
			int32 VisiblePrims = 0;
			int64 Instances = 0;
			FString Detail;
		};
		TArray<FRow> Rows;

		for (TActorIterator<AActor> It(World); It; ++It)
		{
			AActor* A = *It;
			TArray<UPrimitiveComponent*> Prims;
			A->GetComponents<UPrimitiveComponent>(Prims);

			FRow Row;
			TMap<FName, int32> PerClass;
			for (UPrimitiveComponent* P : Prims)
			{
				if (!P->IsRegistered() || !P->IsVisible())
				{
					continue;
				}
				++Row.VisiblePrims;
				PerClass.FindOrAdd(P->GetClass()->GetFName())++;

				if (const UInstancedStaticMeshComponent* ISM = Cast<UInstancedStaticMeshComponent>(P))
				{
					const int32 N = ISM->GetInstanceCount();
					Row.Instances += N;
					const UStaticMesh* M = ISM->GetStaticMesh();
					const UMaterialInterface* Mat = ISM->GetMaterial(0);

					// Instance count is not what reaches the screen: the band hides by zeroing custom
					// data [0], the radius the impostor material builds its billboard from, so the
					// instance stays in the buffer and rasterises nothing. Count the ones with a
					// radius left -- that is the number an eye can check against the viewport.
					const int32 Stride = ISM->NumCustomDataFloats;
					int32 Drawn = N;
					if (Stride > 0)
					{
						Drawn = 0;
						const TArray<float>& Data = ISM->PerInstanceSMCustomData;
						for (int32 i = 0; i < N; ++i)
						{
							const int32 Base = i * Stride;
							if (Data.IsValidIndex(Base) && Data[Base] != 0.f) { ++Drawn; }
						}
					}
					Row.Detail += FString::Printf(TEXT("\n[UnrealVis]        %s: %d inst (%d with a non-zero radius = actually drawn) | mesh=%s | mat=%s"),
						*P->GetName(), N, Drawn,
						M ? *M->GetName() : TEXT("<none>"),
						Mat ? *Mat->GetName() : TEXT("<none>"));
				}
			}
			if (Row.VisiblePrims < MinPrims)
			{
				continue;
			}

			FString Classes;
			for (const TPair<FName, int32>& KV : PerClass)
			{
				Classes += FString::Printf(TEXT("%s x%d  "), *KV.Key.ToString(), KV.Value);
			}
			Row.Actor = FString::Printf(TEXT("%s (%s)"), *A->GetName(), *A->GetClass()->GetName());
			Row.Detail = FString::Printf(TEXT("\n[UnrealVis]        %s"), *Classes) + Row.Detail;
			Rows.Add(MoveTemp(Row));
		}

		Rows.Sort([](const FRow& L, const FRow& R) { return L.VisiblePrims > R.VisiblePrims; });

		UE_LOG(LogTemp, Display, TEXT("[UnrealVis] Inventory: %d actors with >= %d visible primitives"), Rows.Num(), MinPrims);
		for (const FRow& R : Rows)
		{
			UE_LOG(LogTemp, Display, TEXT("[UnrealVis]   %s: %d visible prims, %lld instances%s"),
				*R.Actor, R.VisiblePrims, R.Instances, *R.Detail);
		}
	}));

static FAutoConsoleCommandWithWorldAndArgs GMolElementsCommand(
	TEXT("unrealvis.MolElements"),
	TEXT("unrealvis.MolElements [uuPerAngstrom] -- recover the element per atom from the .pdb and write CPK colour + van der Waals radius. 0 = keep carbon at its current size."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World)
	{
		if (UAtomInstancer* Instancer = FindLiveInstancer(World))
		{
			FString Info;
			Instancer->AutoApplyElements(Args.Num() > 0 ? FCString::Atof(*Args[0]) : 0.f, Info);
		}
	}));

static FAutoConsoleCommandWithWorldAndArgs GMolShowCommand(
	TEXT("unrealvis.MolShow"),
	TEXT("unrealvis.MolShow atoms|bonds|all 0|1 -- component visibility, the one channel the material cannot affect."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World)
	{
		UAtomInstancer* Instancer = FindLiveInstancer(World);
		if (!Instancer || Args.Num() < 1)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] usage: unrealvis.MolShow atoms|bonds|all 0|1"));
			return;
		}
		const FString What = Args[0].ToLower();
		const bool bVisible = (Args.Num() > 1) ? (FCString::Atoi(*Args[1]) != 0) : true;
		if (What == TEXT("atoms") || What == TEXT("all")) { Instancer->SetAtomsVisible(bVisible); }
		if (What == TEXT("bonds") || What == TEXT("all")) { Instancer->SetBondsVisible(bVisible); }
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GMolFrameCommand(
	TEXT("unrealvis.MolFrame"),
	TEXT("Frame the camera on the molecule's TRUE extent (atom centres + radius), not on the impostor quads' inflated bounds. Args: [fillFraction, default 0.95] [pitch deg, default 10]."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		UAtomInstancer* Instancer = FindLiveInstancer(World);
		if (!Instancer)
		{
			Ar.Logf(TEXT("[UnrealVis] MolFrame: no molecule in this world."));
			return;
		}

		FVector Centre;
		float Radius = 0.f;
		if (!Instancer->GetMolecularSphere(Centre, Radius) || Radius <= 0.f)
		{
			Ar.Logf(TEXT("[UnrealVis] MolFrame: no atoms loaded."));
			return;
		}

		// Low pitch by default, unlike the dataset framing: a ribosome is looked at, not flown over, and
		// the two subunits separate on a level view. 0.95 rather than 1.0 keeps the silhouette off the edge.
		const float Fill = Args.Num() > 0 ? FCString::Atof(*Args[0]) : 0.95f;
		const float Pitch = Args.Num() > 1 ? FCString::Atof(*Args[1]) : 10.f;

		// FrameBounds takes a BOX and frames the sphere circumscribing it, which is the right, safe rule
		// for an arbitrary box. A globular molecule is not an arbitrary box: framing its box would frame a
		// sphere sqrt(3) too large and leave ~40 % of the frame empty -- and empty frame is the one thing
		// this regime cannot afford, because atom pixels scale with how much of the frame the structure
		// fills. So the measured sphere is handed over as the cube whose circumscribing sphere IS it.
		const FVector Extent(Radius / FMath::Sqrt(3.f));

		const bool bOk = UDatasetLoaderLib::FrameBounds(World, Centre, Extent, Fill, Pitch);
		Ar.Logf(TEXT("[UnrealVis] MolFrame: %s on the MEASURED bounding sphere (radius %.1f uu), fill %.2f, pitch %.0f deg. Run unrealvis.MolDiag to read the pixels."),
			bOk ? TEXT("framed") : TEXT("FAILED"), Radius, Fill, Pitch);
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GMolDiagCommand(
	TEXT("unrealvis.MolDiag"),
	TEXT("Print the molecular scene's ground truth: mesh, material, radius on CPU vs on GPU, packing (is it really space-filling), and how many pixels an atom covers from where the camera is now."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		UAtomInstancer* Instancer = FindLiveInstancer(World);
		if (!Instancer)
		{
			Ar.Logf(TEXT("[UnrealVis] MolDiag: no molecule in this world."));
			return;
		}
		const FString Report = Instancer->DescribeState();
		Ar.Logf(TEXT("%s"), *Report);
		UE_LOG(LogTemp, Display, TEXT("%s"), *Report);
	}));

static FAutoConsoleCommandWithWorldAndArgs GMolRadiusScaleCommand(
	TEXT("unrealvis.MolRadiusScale"),
	TEXT("unrealvis.MolRadiusScale <mult> -- scales per-instance custom data [0]. No size change = the material ignores it."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World)
	{
		if (UAtomInstancer* Instancer = FindLiveInstancer(World))
		{
			Instancer->ScaleAtomRadii(Args.Num() > 0 ? FCString::Atof(*Args[0]) : 4.f);
		}
	}));

// ---------------------------------------------------------------------------
// REPRESENTATION, from the console.
//   unrealvis.MolRep spacefill [vdwFraction]   -- van der Waals radii, bonds hidden (assemblies)
//   unrealvis.MolRep ballstick [vdwFraction]   -- small balls, bonds shown (small structures)
//   unrealvis.MolColor chain | element
//
// These are REPRESENTATION choices and go in the separate column of the taxonomy. MolRep spacefill
// does make the frame cheaper -- it hides 2460 loose spline-mesh bonds, i.e. 2460 draw calls -- but
// that saving is a consequence of choosing the right idiom for the scale, not an optimization the
// system applied, and it must not be reported in the optimization matrix.
// ---------------------------------------------------------------------------

static FAutoConsoleCommandWithWorldAndArgs GMolRepCommand(
	TEXT("unrealvis.MolRep"),
	TEXT("unrealvis.MolRep <spacefill|ballstick> [vdwFraction] -- install a molecular representation. Needs unrealvis.MolElements first (vdW radius + measured uu/A come from there)."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World)
	{
		UAtomInstancer* Instancer = FindLiveInstancer(World);
		if (!Instancer)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] MolRep: no molecule loaded."));
			return;
		}
		if (Args.Num() < 1)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] MolRep: need <spacefill|ballstick>."));
			return;
		}
		const FString What = Args[0].ToLower();
		EMolRepresentation Rep;
		if (What == TEXT("spacefill") || What == TEXT("vdw") || What == TEXT("sf"))
		{
			Rep = EMolRepresentation::SpaceFilling;
		}
		else if (What == TEXT("ballstick") || What == TEXT("bs"))
		{
			Rep = EMolRepresentation::BallAndStick;
		}
		else
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] MolRep: unknown representation '%s'."), *Args[0]);
			return;
		}
		const float Fraction = Args.Num() > 1 ? FCString::Atof(*Args[1]) : 0.f;

		FString Info;
		const bool bOk = Instancer->SetRepresentation(Rep, Fraction, Info);
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis] MolRep: %s%s"), bOk ? TEXT("") : TEXT("REFUSED -- "), *Info);
	}));

bool UAtomInstancer::GetColourLegend(UObject* WorldContextObject, TArray<FMolLegendEntry>& OutEntries,
	FString& OutTitle, FString& OutNote)
{
	OutEntries.Reset();
	OutTitle.Empty();
	OutNote.Empty();

	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	UAtomInstancer* Instancer = FindLiveInstancer(World);
	if (!Instancer)
	{
		OutNote = TEXT("No molecule loaded.");
		return false;
	}

	OutEntries = Instancer->ColourLegend;
	OutTitle = Instancer->ColourLegendTitle;
	OutNote = Instancer->ColourLegendNote;

	if (OutTitle.IsEmpty())
	{
		// Distinguishing "no encoding chosen" from "an encoding that admits no key" matters: the
		// second is a statement about the data, the first is a step the operator has not taken yet.
		OutNote = TEXT("No colour encoding applied yet: run unrealvis.MolColor <element|subunit|chain>.");
		return false;
	}

	// Rows can legitimately be empty (chain colouring past the palette). The note is the answer then,
	// so it is returned either way and only the success flag differs.
	return OutEntries.Num() > 0;
}

static FAutoConsoleCommandWithWorldAndArgs GMolLegendCommand(
	TEXT("unrealvis.MolLegend"),
	TEXT("unrealvis.MolLegend -- print the colour key for the encoding currently applied. This is the "
		 "text that goes in the figure caption, and it comes from the colouring pass, not from memory."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>& /*Args*/, UWorld* World)
	{
		TArray<FMolLegendEntry> Entries;
		FString Title, Note;
		UAtomInstancer::GetColourLegend(World, Entries, Title, Note);

		UE_LOG(LogTemp, Display, TEXT("[UnrealVis] Legend -- %s"), Title.IsEmpty() ? TEXT("(none)") : *Title);
		for (const FMolLegendEntry& Entry : Entries)
		{
			const FColor Srgb = Entry.Colour.ToFColor(/*bSRGB=*/true);
			UE_LOG(LogTemp, Display, TEXT("    %-28s  #%02X%02X%02X  %8d atoms  %5.1f %%"),
				*Entry.Label, Srgb.R, Srgb.G, Srgb.B, Entry.AtomCount, Entry.Fraction * 100.f);
		}
		UE_LOG(LogTemp, Display, TEXT("    %s"), *Note);
	}));

static FAutoConsoleCommandWithWorldAndArgs GMolColorCommand(
	TEXT("unrealvis.MolColor"),
	TEXT("unrealvis.MolColor <subunit|chain|element> -- subunit: two geometry-derived colours, the only one of the three that a legend can enumerate on a 53-chain assembly."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World)
	{
		UAtomInstancer* Instancer = FindLiveInstancer(World);
		if (!Instancer)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] MolColor: no molecule loaded."));
			return;
		}
		const FString What = Args.Num() > 0 ? Args[0].ToLower() : TEXT("chain");
		FString Info;
		const bool bOk = (What == TEXT("element") || What == TEXT("cpk"))
			? Instancer->ColourByElement(Info)
			: (What == TEXT("subunit") || What == TEXT("lobe"))
				? Instancer->ColourBySubunit(Info)
				: Instancer->ColourByChain(Info);
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis] MolColor: %s%s"), bOk ? TEXT("") : TEXT("REFUSED -- "), *Info);
		// The key follows the colours automatically: a legend that has to be refreshed by hand is a
		// legend that will eventually be photographed describing the previous encoding.
		UMolLegendWidget::RefreshIfVisible();
	}));

// ---------------------------------------------------------------------------
// PROBE. Two symptoms arrived together and no single guess explains both: the position match finds
// only 0.79 % of atoms even though the scale is verified at 1.0 with no rotation and no axis flip,
// and the molecule visibly pulses on screen. Either the instances are not where the .pdb says, or
// they do not stay where they were put. This prints the state instead of theorising about it.
//
// Run it TWICE. If the sampled instance transforms differ between runs, the atoms are being moved
// after AddAtom, which explains both symptoms at once and makes the whole element-recovery approach
// wrong in principle rather than broken in detail.
// ---------------------------------------------------------------------------

// A free function, not just a lambda: Live Coding cannot register a NEW console command (the static
// FAutoConsoleCommand object is constructed at static-init, which a patch does not re-run), but it
// does patch function bodies. Calling this from an EXISTING command makes the probe usable without a
// full rebuild and editor restart.
static void LogMolProbe(UWorld* World, const TArray<FString>& Args)
	{
		UAtomInstancer* Instancer = FindLiveInstancer(World);
		if (!Instancer || !Instancer->AtomISM)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] MolProbe: no molecule loaded."));
			return;
		}

		UHierarchicalInstancedStaticMeshComponent* ISM = Instancer->AtomISM;
		const int32 N = ISM->GetInstanceCount();
		if (N == 0)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] MolProbe: 0 instances."));
			return;
		}

		// --- live instance transforms -------------------------------------------------------------
		FBox LiveBox(ForceInit);
		FVector LiveSum(0.0);
		TArray<FVector> Live;
		Live.Reserve(N);
		for (int32 i = 0; i < N; ++i)
		{
			FTransform T;
			ISM->GetInstanceTransform(i, T, /*bWorldSpace=*/true);
			const FVector P = T.GetLocation();
			Live.Add(P);
			LiveBox += P;
			LiveSum += P;
		}
		const FVector LiveCentroid = LiveSum / (double)N;
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis] MolProbe: %d live instances"), N);
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis]   live bbox min=(%.2f %.2f %.2f) max=(%.2f %.2f %.2f) size=(%.2f %.2f %.2f)"),
			LiveBox.Min.X, LiveBox.Min.Y, LiveBox.Min.Z, LiveBox.Max.X, LiveBox.Max.Y, LiveBox.Max.Z,
			LiveBox.GetSize().X, LiveBox.GetSize().Y, LiveBox.GetSize().Z);
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis]   live centroid=(%.3f %.3f %.3f)"),
			LiveCentroid.X, LiveCentroid.Y, LiveCentroid.Z);
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis]   component transform: %s"),
			*Instancer->GetComponentTransform().ToString());

		// The line that answers "is it moving": run the command again and compare these six numbers.
		for (int32 i = 0; i < FMath::Min(3, N); ++i)
		{
			UE_LOG(LogTemp, Display, TEXT("[UnrealVis]   instance[%d] = (%.4f %.4f %.4f)"),
				i, Live[i].X, Live[i].Y, Live[i].Z);
		}

		// --- .pdb coordinates ---------------------------------------------------------------------
		const FString Dir = FPaths::ProjectDir() / TEXT("Data/Molecular");
		const FString File = Args.Num() > 0 ? Args[0] : TEXT("8b0x-pdb-bundle2.pdb");
		TArray<FString> Lines;
		if (!FFileHelper::LoadFileToStringArray(Lines, *(Dir / File)))
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis]   cannot read %s"), *(Dir / File));
			return;
		}

		FBox RecBox(ForceInit);
		FVector RecSum(0.0);
		int32 RecCount = 0;
		TArray<FVector> FirstFew;
		for (const FString& L : Lines)
		{
			if (L.Len() < 54) { continue; }
			const FString Rec = L.Mid(0, 6).TrimStartAndEnd();
			if (Rec != TEXT("ATOM") && Rec != TEXT("HETATM")) { continue; }
			const FVector P(
				FCString::Atod(*L.Mid(30, 8)), FCString::Atod(*L.Mid(38, 8)), FCString::Atod(*L.Mid(46, 8)));
			RecBox += P;
			RecSum += P;
			++RecCount;
			if (FirstFew.Num() < 3) { FirstFew.Add(P); }
		}
		if (RecCount == 0)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis]   %s has no ATOM/HETATM records"), *File);
			return;
		}
		const FVector RecCentroid = RecSum / (double)RecCount;
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis]   %s: %d records"), *File, RecCount);
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis]   pdb  bbox min=(%.2f %.2f %.2f) max=(%.2f %.2f %.2f) size=(%.2f %.2f %.2f)"),
			RecBox.Min.X, RecBox.Min.Y, RecBox.Min.Z, RecBox.Max.X, RecBox.Max.Y, RecBox.Max.Z,
			RecBox.GetSize().X, RecBox.GetSize().Y, RecBox.GetSize().Z);
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis]   pdb  centroid=(%.3f %.3f %.3f)"),
			RecCentroid.X, RecCentroid.Y, RecCentroid.Z);
		for (int32 i = 0; i < FirstFew.Num(); ++i)
		{
			UE_LOG(LogTemp, Display, TEXT("[UnrealVis]   record[%d]   = (%.4f %.4f %.4f)"),
				i, FirstFew[i].X, FirstFew[i].Y, FirstFew[i].Z);
		}

		// Size ratio per axis. A clean 1.0/1.0/1.0 means the two point sets occupy the same box and the
		// mismatch is in the correspondence; anything else names the transform that is missing.
		const FVector LS = LiveBox.GetSize(), RS = RecBox.GetSize();
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis]   bbox size ratio live/pdb = (%.4f %.4f %.4f)"),
			RS.X > 0 ? LS.X / RS.X : 0.0, RS.Y > 0 ? LS.Y / RS.Y : 0.0, RS.Z > 0 ? LS.Z / RS.Z : 0.0);
	}

// ---------------------------------------------------------------------------
// unrealvis.MolLoad <file|wildcard> [vdwFraction] [water 0|1] [hetatm 0|1]
//
// Replaces the Blueprint-spawned molecule with the structure as the .pdb actually contains it. The
// wildcard form is what assembles a multi-file pdb-bundle entry: 8B0X ships as several bundles and no
// single one of them is the ribosome.
//
// Chain ids are PREFIXED with the file index when more than one file is loaded, because the bundle
// format re-labels chains per file: 'a' in bundle 1 and 'a' in bundle 2 are different chains, and
// merging them under one label would make the chain colouring lie about the quaternary structure.
// ---------------------------------------------------------------------------

static FAutoConsoleCommandWithWorldAndArgs GMolLoadCommand(
	TEXT("unrealvis.MolLoad"),
	TEXT("unrealvis.MolLoad <file.pdb|wildcard> [vdwFraction, default 1.0] [water 0|1] [hetatm 0|1] -- load the structure directly from the .pdb, replacing the Blueprint's subset."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World)
	{
		UAtomInstancer* Instancer = FindLiveInstancer(World);
		if (!Instancer)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] MolLoad: no molecule actor in this world (spawn one first, then reload it)."));
			return;
		}
		if (Args.Num() < 1)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] MolLoad: need a file name or wildcard, e.g. 8b0x-pdb-bundle*.pdb"));
			return;
		}

		const FString Dir = FPaths::ProjectDir() / TEXT("Data/Molecular");
		TArray<FString> Files;
		if (Args[0].Contains(TEXT("*")) || Args[0].Contains(TEXT("?")))
		{
			IFileManager::Get().FindFiles(Files, *(Dir / Args[0]), true, false);
			Files.Sort();
		}
		else
		{
			Files.Add(Args[0]);
		}
		if (Files.Num() == 0)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] MolLoad: no file matches '%s' in %s"), *Args[0], *Dir);
			return;
		}

		const float Fraction = Args.Num() > 1 ? FCString::Atof(*Args[1]) : 1.f;
		const bool bWater = Args.Num() > 2 && FCString::Atoi(*Args[2]) != 0;
		const bool bHetatm = Args.Num() > 3 ? FCString::Atoi(*Args[3]) != 0 : true;

		const double Start = FPlatformTime::Seconds();
		int32 Loaded = 0;
		for (int32 f = 0; f < Files.Num(); ++f)
		{
			FString Info;
			if (Instancer->LoadFromPdb(Dir / Files[f], Info, Fraction, /*UuPerAngstrom=*/0.f,
				bWater, bHetatm, /*bAppend=*/f > 0))
			{
				++Loaded;
			}
			UE_LOG(LogTemp, Display, TEXT("[UnrealVis] MolLoad [%d/%d] %s"), f + 1, Files.Num(), *Info);
		}

		int32 Visible = 0, Total = 0;
		Instancer->GetAtomCounts(Visible, Total);
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis] MolLoad: %d/%d file(s), %d atoms total, %.2f s. Bonds hidden (they belonged to the replaced set)."),
			Loaded, Files.Num(), Total, FPlatformTime::Seconds() - Start);
	}));

static FAutoConsoleCommandWithWorldAndArgs GMolProbeCommand(
	TEXT("unrealvis.MolProbe"),
	TEXT("unrealvis.MolProbe [file.pdb] -- compare the LIVE instance transforms against the .pdb coordinates. Run twice to detect motion."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World)
	{
		LogMolProbe(World, Args);
	}));

static FAutoConsoleCommandWithWorldAndArgs GMolBandStatsCommand(
	TEXT("unrealvis.MolBandStats"),
	TEXT("Load and report the per-atom scalar. Args: [occupancy 0|1]"),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World)
	{
		UAtomInstancer* Instancer = FindLiveInstancer(World);
		if (!Instancer)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] MolBandStats: no molecule loaded."));
			return;
		}
		const bool bOccupancy = Args.Num() > 0 && FCString::Atoi(*Args[0]) != 0;
		FString Info;
		Instancer->AutoLoadPerAtomScalar(bOccupancy, Info);

		float Min = 0.f, Max = 0.f;
		int32 Count = 0;
		Instancer->GetScalarStats(Min, Max, Count);
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis] MolBandStats: %s"), *Info);
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis]   %d values, range [%.2f, %.2f]"), Count, Min, Max);
	}));
