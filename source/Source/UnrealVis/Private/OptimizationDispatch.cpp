#include "OptimizationDispatch.h"

#include "Algo/Reverse.h"
#include "AtomInstancer.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/GameInstance.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/HUD.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/SaveGame.h"
#include "HAL/IConsoleManager.h"
#include "UObject/UObjectIterator.h"
#include "Kismet/KismetSystemLibrary.h"
#include "LidarPointCloudComponent.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"

// ---------------------------------------------------------------------------------------------
// The mirror of /Game/SaveData/OptimizationNames, by INDEX.
//
// Read from the asset on 25 Jul 2026. The display names are recorded ONLY so VerifyEnumMirror can
// detect drift -- dispatch never compares them. Entry 15 is stored in the asset with a LEADING
// SPACE (" ML Driven Algorithm"); it is reproduced verbatim here on purpose, because a mirror that
// "fixes" the asset would defeat its own check.
// ---------------------------------------------------------------------------------------------
namespace UnrealVisOpt
{
	enum : int32
	{
		RayTracing = 0,
		GPUShaders = 1,
		VolumetricRendering = 2,
		GPUInstancing = 3,
		GPURaycasting = 4,
		AmbientOcclusion = 5,
		VirtualShadow = 6,
		DataCompression = 7,
		Instancing = 8,
		LevelOfDetail = 9,
		CullingTechniques = 10,
		EmptySpaceSkipping = 11,
		MarchingCubes = 12,
		GeometryClipmaps = 13,
		CPUThread = 14,
		MLDrivenAlgorithm = 15,
		Lumen = 16,
		Nanite = 17,
		StreamingLevel = 18,
		FrustumCulling = 19,
		DistanceCulling = 20,
		RayMarching = 21,
		OcclusionCulling = 22,
		Count = 23
	};

	static const TCHAR* const ExpectedNames[Count] =
	{
		TEXT("Ray Tracing"),
		TEXT("GPU Shaders"),
		TEXT("Volumetric Rendering"),
		TEXT("GPU instancing"),
		TEXT("GPU Raycasting"),
		TEXT("Ambient Occlusion"),
		TEXT("Virtual Shadow"),
		TEXT("Data Compression"),
		TEXT("Instancing"),
		TEXT("Level Of Detail (LOD)"),
		TEXT("Culling Techniques"),
		TEXT("Empty Space Skipping"),
		TEXT("Marching Cubes"),
		TEXT("Geometry Clipmaps"),
		TEXT("CPU Thread"),
		TEXT("ML Driven Algorithm"),
		// Renamed from "Lumen" on 25 Jul 2026: the catalogue named the SUBSYSTEM, so the card read
		// backwards -- in a list of optimizations, switching one ON must mean spending LESS.
		// Until the asset is renamed to match, VerifyEnumMirror reports index 16 as drifted; that
		// report going clean is the confirmation the rename landed.
		TEXT("Lumen GI (disable)"),
		TEXT("Nanite Virtualized Geometry"),
		TEXT("Streaming Level"),
		TEXT("Frustum Culling"),
		TEXT("Distance Culling"),
		TEXT("Ray Marching"),
		TEXT("Occlusion Culling")
	};

	static const TCHAR* const EnumAssetPath = TEXT("/Game/SaveData/OptimizationNames.OptimizationNames");
}

// The panel's declared selection, held here rather than in the UI.
//
// Process-wide and deliberately not saved: it is the state of THIS session's tool, and a selection
// restored silently across runs would be a lever nobody in this session chose. What must survive a
// dataset switch is the DECLARATION; what must be recomputed is which lever it reaches, because that is
// a function of the regime and changes under the selection's feet.
//
// Declared here, at the top, because ApplyOptimization writes it and is defined well above the calls
// that read it.
static TArray<uint8> GSelectedOptimizations;

// ---------------------------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------------------------
namespace
{
	FOptimizationDispatchResult MakeResult(EOptApplicability Applicability, EUnrealVisRegime Regime,
		const FString& Lever, const FString& Note, int32 OptIndex, bool bDispatched)
	{
		FOptimizationDispatchResult Result;
		Result.bDispatched = bDispatched;
		Result.Applicability = Applicability;
		Result.Regime = Regime;
		Result.Lever = Lever;
		Result.Note = Note;
		Result.OptimizationName = UOptimizationDispatchLib::GetOptimizationName(OptIndex);
		return Result;
	}

	/** Runs a console command in the given world and returns it, so the caller can report it verbatim. */
	FString Exec(UObject* WorldContextObject, const FString& Command)
	{
		UKismetSystemLibrary::ExecuteConsoleCommand(WorldContextObject, Command, nullptr);
		return Command;
	}

	/**
	 * The last regime that was actually resident, this session. Never reset to None by an unload.
	 *
	 * Process-wide on purpose: it describes what this SESSION has looked at, not what the world holds
	 * right now, and it is only ever read as a fallback that names itself.
	 */
	EUnrealVisRegime GLastResidentRegime = EUnrealVisRegime::None;

	/**
	 * True once the panel has stated a selection this session -- INCLUDING an empty one.
	 *
	 * Measured 31 Jul, and it is the whole reason deselecting appeared not to work. Deselect Lumen and
	 * the panel correctly records `0 entries`; reload, and the reload's ReapplySelection sees an empty
	 * selection, treats it as "nobody has said anything yet", and harvests one back out of a stale
	 * DB_Optimization -- Lumen off again, on a dataset the user had just told it to leave alone.
	 *
	 * More than one DB_Optimization instance exists (the harvest reports the one it found; the card
	 * writes another), so "read it back from the UI" cannot distinguish a deliberate empty selection
	 * from an unread one. This flag can: an announced empty selection IS an announcement, and the
	 * measurement baseline is a configuration like any other.
	 */
	bool GSelectionIsExplicit = false;

	/**
	 * The regime the panel is BROWSING, when nothing is loaded. None = follow the world.
	 *
	 * Process-wide and never saved, exactly like the selection: it is a reading position inside the
	 * measured matrix, not a property of any dataset. It is ignored -- not merged, not remembered as a
	 * preference -- whenever the world holds something, because a panel that disagrees with the scene it
	 * is about to apply levers to is worse than a panel that cannot browse.
	 */
	EUnrealVisRegime GPanelRegimeOverride = EUnrealVisRegime::None;

	/** Preferred pose when a (regime, card) pair carries several. Empty = first found. */
	FString GPanelPose;

	/** Defined further down with the other reporting helpers; declared here because the panel regime
	 *  functions above it print with it. */
	const TCHAR* RegimeName(EUnrealVisRegime R);

	/** Every LiDAR point-cloud component in the world. Empty if the regime is not point-cloud. */
	void GatherLidarComponents(UWorld* World, TArray<ULidarPointCloudComponent*>& Out)
	{
		if (!World)
		{
			return;
		}
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			TArray<ULidarPointCloudComponent*> Components;
			It->GetComponents<ULidarPointCloudComponent>(Components);
			Out.Append(Components);
		}
	}

	bool WorldHasAtomInstancer(UWorld* World)
	{
		if (!World)
		{
			return false;
		}
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			TArray<UAtomInstancer*> Components;
			It->GetComponents<UAtomInstancer>(Components);
			if (Components.Num() > 0)
			{
				return true;
			}
		}
		return false;
	}

	// NOTE FOR THE BUILD: if UStaticMesh::IsNaniteEnabled() does not resolve on this engine version,
	// swap it for HasValidNaniteData(). Both express "this mesh renders through Nanite"; only the
	// spelling changed across 5.x. Nothing else in this file depends on it.
	bool WorldHasNaniteMesh(UWorld* World)
	{
		if (!World)
		{
			return false;
		}
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			TArray<UStaticMeshComponent*> Components;
			It->GetComponents<UStaticMeshComponent>(Components);
			for (const UStaticMeshComponent* Component : Components)
			{
				// See BandDispatch.cpp: IsNaniteEnabled is editor-only and reports configuration,
				// HasValidNaniteData is runtime-safe and reports built resources. Regime detection
				// must agree with the renderer, not with the asset's settings page.
				const UStaticMesh* Mesh = Component ? Component->GetStaticMesh() : nullptr;
				if (Mesh && Mesh->HasValidNaniteData())
				{
					return true;
				}
			}
		}
		return false;
	}
}

// ---------------------------------------------------------------------------------------------

FString UOptimizationDispatchLib::GetOptimizationName(int32 OptIndex)
{
	if (const UEnum* Asset = LoadObject<UEnum>(nullptr, UnrealVisOpt::EnumAssetPath))
	{
		if (OptIndex >= 0 && OptIndex < Asset->NumEnums() - 1)
		{
			return Asset->GetDisplayNameTextByIndex(OptIndex).ToString();
		}
	}
	// Fall back to the mirror so the UI still has a label if the asset moved.
	if (OptIndex >= 0 && OptIndex < UnrealVisOpt::Count)
	{
		return UnrealVisOpt::ExpectedNames[OptIndex];
	}
	return FString();
}

bool UOptimizationDispatchLib::VerifyEnumMirror(FString& OutReport)
{
	const UEnum* Asset = LoadObject<UEnum>(nullptr, UnrealVisOpt::EnumAssetPath);
	if (!Asset)
	{
		OutReport = FString::Printf(TEXT("[UnrealVis] OptimizationNames not found at %s -- dispatch cannot be verified."),
			UnrealVisOpt::EnumAssetPath);
		return false;
	}

	// NumEnums() includes the implicit _MAX entry.
	const int32 AssetCount = Asset->NumEnums() - 1;

	// THREE OUTCOMES, NOT ONE (rewritten 26 Jul 2026, after the first run cried wolf).
	//
	// The first version compared display names case- and whitespace-sensitively and reported ANY
	// difference as drift. On the first real run it flagged four entries -- trailing spaces on 12,
	// 13, 15 and a capital D on 16 -- none of which could affect dispatch, because dispatch keys on
	// the index. An alarm that fires on typography teaches its user to ignore it, which is strictly
	// worse than having no alarm: the one case it exists for would then also be ignored.
	//
	// So the check now separates what it can actually distinguish:
	//   REORDER   the name at index i lives at a different index in the mirror. Dispatch by index
	//             now points at the wrong optimization -> fatal, nothing is trustworthy.
	//   RENAME    the name at index i is nowhere in the mirror. Dispatch is unaffected (the meaning
	//             of an index is defined here, not by the label) -> reported, not fatal.
	//   TYPOGRAPHY same name modulo case and surrounding whitespace -> counted, not itemised.
	auto Normalise = [](const FString& In) { return In.TrimStartAndEnd().ToLower(); };

	TArray<FString> Fatal;
	TArray<FString> Renames;
	int32 TypographyOnly = 0;

	if (AssetCount != UnrealVisOpt::Count)
	{
		Fatal.Add(FString::Printf(TEXT("entry count: asset has %d, dispatch mirror expects %d"),
			AssetCount, (int32)UnrealVisOpt::Count));
	}

	TArray<FString> MirrorNormalised;
	MirrorNormalised.Reserve(UnrealVisOpt::Count);
	for (int32 Index = 0; Index < UnrealVisOpt::Count; ++Index)
	{
		MirrorNormalised.Add(Normalise(UnrealVisOpt::ExpectedNames[Index]));
	}

	const int32 Common = FMath::Min(AssetCount, (int32)UnrealVisOpt::Count);
	for (int32 Index = 0; Index < Common; ++Index)
	{
		const FString AssetName = Asset->GetDisplayNameTextByIndex(Index).ToString();
		const FString AssetNormalised = Normalise(AssetName);

		if (AssetNormalised == MirrorNormalised[Index])
		{
			TypographyOnly += AssetName.Equals(UnrealVisOpt::ExpectedNames[Index], ESearchCase::CaseSensitive) ? 0 : 1;
			continue;
		}

		const int32 ElsewhereIndex = MirrorNormalised.IndexOfByKey(AssetNormalised);
		if (ElsewhereIndex != INDEX_NONE)
		{
			Fatal.Add(FString::Printf(
				TEXT("index %d holds \"%s\", which the mirror has at index %d -- the catalogue was REORDERED"),
				Index, *AssetName, ElsewhereIndex));
		}
		else
		{
			Renames.Add(FString::Printf(TEXT("index %d: asset \"%s\", mirror \"%s\""),
				Index, *AssetName, UnrealVisOpt::ExpectedNames[Index]));
		}
	}

	if (Fatal.Num() > 0)
	{
		OutReport = FString::Printf(
			TEXT("[UnrealVis] catalogue REORDERED against the dispatch mirror -- no toggle is trustworthy until this is resolved:\n  %s"),
			*FString::Join(Fatal, TEXT("\n  ")));
		return false;
	}

	OutReport = FString::Printf(TEXT("[UnrealVis] dispatch mirror verified against %d catalogue entries."), AssetCount);

	// Appended, never promoted to a failure: dispatch keys on the index, so a label may be edited
	// freely. Reported so an intentional rename stays visible in the log rather than going silent.
	if (TypographyOnly > 0)
	{
		OutReport += FString::Printf(TEXT("\n  (%d differ only in case or surrounding whitespace -- no effect on dispatch)"), TypographyOnly);
	}
	if (Renames.Num() > 0)
	{
		OutReport += FString::Printf(TEXT("\n  (%d renamed, dispatch unaffected:\n   %s)"),
			Renames.Num(), *FString::Join(Renames, TEXT("\n   ")));
	}

	return true;
}

EUnrealVisRegime UOptimizationDispatchLib::DetectRegime(UObject* WorldContextObject)
{
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	if (!World)
	{
		return EUnrealVisRegime::None;
	}

	TArray<ULidarPointCloudComponent*> LidarComponents;
	GatherLidarComponents(World, LidarComponents);

	const bool bPointCloud = LidarComponents.Num() > 0;
	const bool bMolecular = WorldHasAtomInstancer(World);
	const bool bNanite = WorldHasNaniteMesh(World);

	const int32 NumRegimes = (bPointCloud ? 1 : 0) + (bMolecular ? 1 : 0) + (bNanite ? 1 : 0);

	EUnrealVisRegime Result = EUnrealVisRegime::None;
	if (NumRegimes > 1)			{ Result = EUnrealVisRegime::Mixed; }
	else if (bPointCloud)		{ Result = EUnrealVisRegime::PointCloud; }
	else if (bNanite)			{ Result = EUnrealVisRegime::NaniteSurface; }
	else if (bMolecular)		{ Result = EUnrealVisRegime::Molecular; }

	// Remembered so that ENDING a run does not also erase the ability to read what that run measured.
	// Unloading is deliberately total -- the actors go, the levers go back to baseline (§UnloadAllDatasets)
	// -- and a panel that reads applicability from the world therefore goes blank with it. Correct, and
	// useless: the measured cells of the regime just closed are exactly what the user wants to look at
	// next. Keeping the last resident regime lets the panel answer from it and SAY it is doing so.
	if (Result != EUnrealVisRegime::None)
	{
		GLastResidentRegime = Result;

		// A browse is a reading position, and loading a dataset moves the reader. Without this, an
		// override set minutes ago outranks the run that happened since: unload, and the panel goes
		// back to the regime someone was reading BEFORE the measurement they just took. Anything
		// resident already outranks the override, so dropping it here is invisible until the unload,
		// which is exactly the moment it would otherwise start lying.
		GPanelRegimeOverride = EUnrealVisRegime::None;
	}
	return Result;
}

EUnrealVisRegime UOptimizationDispatchLib::GetLastResidentRegime()
{
	return GLastResidentRegime;
}

EUnrealVisRegime UOptimizationDispatchLib::GetPanelRegime(UObject* WorldContextObject)
{
	// Order is the whole design: the world outranks the browse, and the browse outranks memory. Anything
	// resident answers for itself, so the panel can never describe a regime the scene does not hold.
	const EUnrealVisRegime Resident = DetectRegime(WorldContextObject);
	if (Resident != EUnrealVisRegime::None)
	{
		return Resident;
	}
	if (GPanelRegimeOverride != EUnrealVisRegime::None)
	{
		return GPanelRegimeOverride;
	}
	return GLastResidentRegime;
}

bool UOptimizationDispatchLib::SetPanelRegime(UObject* WorldContextObject, EUnrealVisRegime Regime, FString& OutReport)
{
	const EUnrealVisRegime Resident = DetectRegime(WorldContextObject);
	if (Resident != EUnrealVisRegime::None)
	{
		// Refused out loud. Silently accepting it would leave the panel describing one regime while the
		// Select button applies to another -- and nothing on screen would say which one won.
		OutReport = FString::Printf(
			TEXT("[UnrealVis][panel] %s is loaded: the panel follows the world while a dataset is "
				 "resident. End the run to browse another regime's measured column."),
			RegimeName(Resident));
		UE_LOG(LogTemp, Warning, TEXT("%s"), *OutReport);
		return false;
	}

	GPanelRegimeOverride = Regime;
	OutReport = (Regime == EUnrealVisRegime::None)
		? FString(TEXT("[UnrealVis][panel] browsing cleared -- back to the last resident regime."))
		: FString::Printf(TEXT("[UnrealVis][panel] browsing %s (nothing loaded)."), RegimeName(Regime));
	UE_LOG(LogTemp, Display, TEXT("%s"), *OutReport);
	return true;
}

FString UOptimizationDispatchLib::GetPanelRegimeLabel(UObject* WorldContextObject)
{
	const EUnrealVisRegime Resident = DetectRegime(WorldContextObject);
	const EUnrealVisRegime Shown = GetPanelRegime(WorldContextObject);

	if (Shown == EUnrealVisRegime::None)
	{
		return TEXT("no regime yet -- load a dataset to measure one");
	}
	return (Resident != EUnrealVisRegime::None)
		? FString::Printf(TEXT("%s -- loaded"), RegimeName(Shown))
		: FString::Printf(TEXT("%s -- browsing measured results (nothing loaded)"), RegimeName(Shown));
}

void UOptimizationDispatchLib::SetPanelPose(const FString& PoseName)
{
	GPanelPose = PoseName.TrimStartAndEnd();
	UE_LOG(LogTemp, Display, TEXT("[UnrealVis][panel] preferred pose: %s"),
		GPanelPose.IsEmpty() ? TEXT("(first found)") : *GPanelPose);
}

FString UOptimizationDispatchLib::GetPanelPose()
{
	return GPanelPose;
}

FString UOptimizationDispatchLib::GetResidentDomainLabel(UObject* WorldContextObject, float RefreshSeconds)
{
	// Menu vocabulary, not internal vocabulary: the header sits next to buttons the user reads, and the
	// regime names are the paper's word for the same three things (§4.2).
	auto DomainWord = [](EUnrealVisRegime R) -> const TCHAR*
	{
		switch (R)
		{
		case EUnrealVisRegime::Molecular:		return TEXT("MOLECULAR");
		case EUnrealVisRegime::NaniteSurface:	return TEXT("CT ISOSURFACE");
		case EUnrealVisRegime::PointCloud:		return TEXT("POINT CLOUD");
		case EUnrealVisRegime::Mixed:			return TEXT("MIXED");
		default:								return TEXT("NONE LOADED");
		}
	};

	static double LastDetectTime = -1000.0;
	static FString CachedLabel;

	const double Now = FPlatformTime::Seconds();
	if (CachedLabel.IsEmpty() || (Now - LastDetectTime) >= (double)FMath::Max(RefreshSeconds, 0.05f))
	{
		LastDetectTime = Now;

		// The menu is only ever on screen with the scene empty -- going back to it ENDS the run and
		// unloads -- so a header that reported only what is resident would read "NONE LOADED" for the
		// whole life of the application. It reports the panel regime instead (resident -> browsed ->
		// last resident), which is the regime the cards next to it are describing, and it says in
		// words which of the two it is rather than letting the reader assume the stronger one.
		const EUnrealVisRegime Resident = DetectRegime(WorldContextObject);
		const EUnrealVisRegime Shown = GetPanelRegime(WorldContextObject);

		CachedLabel = (Shown == EUnrealVisRegime::None || Resident != EUnrealVisRegime::None)
			? FString::Printf(TEXT("DOMAIN : %s"), DomainWord(Shown))
			: FString::Printf(TEXT("DOMAIN : %s  (not loaded)"), DomainWord(Shown));
	}
	return CachedLabel;
}

// ---------------------------------------------------------------------------------------------
// The dispatch table itself.
//
// bDryRun = true  -> decide and explain, touch nothing (GetApplicability).
// bDryRun = false -> decide, explain, and apply (ApplyOptimization).
//
// Every "not applicable" note states WHY in terms a domain user can act on, and every measured
// null result cites where it was measured. That is the difference between a tool that lies and a
// tool that teaches.
// ---------------------------------------------------------------------------------------------
static FOptimizationDispatchResult DispatchInternal(UObject* WorldContextObject, int32 OptIndex, bool bEnable, bool bDryRun)
{
	// A dry run ANSWERS a question and touches nothing, so it may answer about the regime the panel is
	// reading -- which, with nothing loaded, is the one the user chose to browse. A real dispatch PULLS
	// a lever, and a lever can only land on what is actually in the world: it reads the world directly,
	// never the browse. While a dataset is resident the two are the same by construction (GetPanelRegime
	// returns the resident regime and SetPanelRegime refuses), so this is the belt to that braces.
	const EUnrealVisRegime Regime = bDryRun
		? UOptimizationDispatchLib::GetPanelRegime(WorldContextObject)
		: UOptimizationDispatchLib::DetectRegime(WorldContextObject);

	auto Applied = [&](const FString& Command, const FString& Note)
	{
		const FString Lever = bDryRun ? Command : Exec(WorldContextObject, Command);
		return MakeResult(EOptApplicability::Applies, Regime, Lever, Note, OptIndex, !bDryRun);
	};

	auto Inert = [&](const FString& Command, const FString& Note)
	{
		const FString Lever = bDryRun ? Command : Exec(WorldContextObject, Command);
		return MakeResult(EOptApplicability::InertHere, Regime, Lever, Note, OptIndex, !bDryRun);
	};

	auto Blocked = [&](EOptApplicability Applicability, const FString& Note)
	{
		return MakeResult(Applicability, Regime, FString(), Note, OptIndex, false);
	};

	switch (OptIndex)
	{
	// -----------------------------------------------------------------------------------------
	// Representations and categories. Kept visible on purpose: the catalogue inherited them from
	// the paper's taxonomy, and hiding them would hide the defect instead of stating it.
	// -----------------------------------------------------------------------------------------
	case UnrealVisOpt::RayTracing:
	case UnrealVisOpt::VolumetricRendering:
	case UnrealVisOpt::MarchingCubes:
	case UnrealVisOpt::RayMarching:
	case UnrealVisOpt::GeometryClipmaps:
		return Blocked(EOptApplicability::NotAnOptimization,
			TEXT("Rendering representation, not an optimization: it decides HOW the data is drawn, "
				 "not how much a frame costs. Belongs in the representation column of the taxonomy."));

	case UnrealVisOpt::CullingTechniques:
		return Blocked(EOptApplicability::NotAnOptimization,
			TEXT("Family, not a leaf: Frustum, Distance and Occlusion Culling are its members and are "
				 "listed separately. Toggling a family would hide which member actually bit."));

	case UnrealVisOpt::GPUShaders:
	case UnrealVisOpt::CPUThread:
		return Blocked(EOptApplicability::NotAnOptimization,
			TEXT("Names a hardware resource, not a technique. Which cost it attacks is undefined, so "
				 "it cannot be measured as a toggle."));

	// -----------------------------------------------------------------------------------------
	// Always-on mechanisms. Reported honestly rather than shown as a switch that does nothing.
	// -----------------------------------------------------------------------------------------
	case UnrealVisOpt::Instancing:
	case UnrealVisOpt::GPUInstancing:
		return Blocked(EOptApplicability::NotApplicable,
			TEXT("Already unconditionally on: atoms and bonds render through two HierarchicalISMs "
				 "(UAtomInstancer), one draw call each. Duplicated in the catalogue (indices 3 and 8)."));

	// -----------------------------------------------------------------------------------------
	// GPU raycasting -- this one IS toggleable, and it is the R1.3 A/B.
	// -----------------------------------------------------------------------------------------
	case UnrealVisOpt::GPURaycasting:
		if (Regime != EUnrealVisRegime::Molecular && Regime != EUnrealVisRegime::Mixed)
		{
			return Blocked(EOptApplicability::NotApplicable,
				TEXT("No molecular data loaded. Analytic ray-sphere/ray-cylinder impostors apply to "
					 "atoms and bonds."));
		}
		// unrealvis.SphereBaseline 1 = solid sphere meshes (the naive baseline), 0 = impostors.
		// DEFERRED, and it must say so: the CVar is read when the instancer registers, so the frame
		// does NOT change until the molecule is reloaded. A card that reports "applied" while the
		// image is unchanged is the §A3.3 failure mode all over again -- the note carries the caveat
		// so the UI can show it next to the toggle.
		return Applied(FString::Printf(TEXT("unrealvis.SphereBaseline %d"), bEnable ? 0 : 1),
			TEXT("Atoms as analytic impostors vs solid sphere meshes, through the same HISM: the only "
				 "variable is the representation (AtomInstancer::bBaselineSphereMode). "
				 "TAKES EFFECT ON RELOAD: re-select the dataset, otherwise nothing changes on screen."));

	// -----------------------------------------------------------------------------------------
	// Lumen -- catalogued but never wired, and it is the single lever that moves the molecular
	// regime.
	//
	// POLARITY, stated because getting it silently wrong is exactly the failure this file removes:
	// every card in this panel means "apply this OPTIMIZATION", so enabling the Lumen card means
	// SPENDING LESS ON LIGHTING -> unrealvis.LumenGI 0. The catalogue entry is named after the
	// subsystem, not after the action, which is why it reads backwards; renaming it to something
	// like "Lumen GI (disable)" would remove the ambiguity at the source.
	// -----------------------------------------------------------------------------------------
	case UnrealVisOpt::Lumen:
		if (Regime == EUnrealVisRegime::Molecular || Regime == EUnrealVisRegime::Mixed)
		{
			return Applied(FString::Printf(TEXT("unrealvis.LumenGI %d"), bEnable ? 0 : 1),
				TEXT("Real-time GI is the molecular bottleneck: atoms cost 0.15 ms in the base pass "
					 "while Lumen costs tens of ms. Turning GI off is the only large molecular win."));
		}
		return Applied(FString::Printf(TEXT("unrealvis.LumenGI %d"), bEnable ? 0 : 1),
			TEXT("Global lighting lever. Measured on the molecular regime; its effect on this regime "
				 "has not been measured -- read the frame time, do not assume."));

	// -----------------------------------------------------------------------------------------
	// Nanite.
	// -----------------------------------------------------------------------------------------
	case UnrealVisOpt::Nanite:
		if (Regime != EUnrealVisRegime::NaniteSurface && Regime != EUnrealVisRegime::Mixed)
		{
			return Blocked(EOptApplicability::NotApplicable,
				TEXT("No Nanite geometry in the scene. Point clouds and HISM impostors do not go "
					 "through Nanite, so this toggle would change nothing."));
		}
		return Applied(FString::Printf(TEXT("r.Nanite %d"), bEnable ? 1 : 0),
			TEXT("On the CT isosurface Nanite is an enabling prerequisite, not a tuning knob: the "
				 "legacy 63 M-triangle mesh cannot be built at all without it."));

	// -----------------------------------------------------------------------------------------
	// Occlusion culling -- the card that was reaching the wrong subsystem.
	// -----------------------------------------------------------------------------------------
	case UnrealVisOpt::OcclusionCulling:
		if (Regime == EUnrealVisRegime::NaniteSurface || Regime == EUnrealVisRegime::Mixed)
		{
			// r.AllowOcclusionQueries is the NON-Nanite path and does not touch Nanite geometry.
			return Inert(FString::Printf(TEXT("r.Nanite.Culling.HZB %d"), bEnable ? 1 : 0),
				TEXT("Nanite occludes through its own HZB. Measured on the CT isosurface: it removes "
					 "12.0 % of clusters and 2.44 M rasterized triangles, and the frame does NOT move "
					 "-- the raster pass is not the bottleneck. A real null result, not a failed toggle."));
		}
		return Applied(FString::Printf(TEXT("r.AllowOcclusionQueries %d"), bEnable ? 1 : 0),
			TEXT("Hardware occlusion queries: the non-Nanite path."));

	// -----------------------------------------------------------------------------------------
	// Frustum culling -- the strongest measured culling result in the project, and it lives on the
	// point-cloud component, not in the renderer CVar the panel used to emit.
	// -----------------------------------------------------------------------------------------
	case UnrealVisOpt::FrustumCulling:
		if (Regime == EUnrealVisRegime::PointCloud || Regime == EUnrealVisRegime::Mixed)
		{
			UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
			TArray<ULidarPointCloudComponent*> Components;
			GatherLidarComponents(World, Components);

			if (!bDryRun)
			{
				for (ULidarPointCloudComponent* Component : Components)
				{
					if (Component)
					{
						Component->bUseFrustumCulling = bEnable;
						Component->MarkRenderStateDirty();
					}
				}
			}
			const FString Lever = FString::Printf(TEXT("bUseFrustumCulling=%s on %d LiDAR component(s)"),
				bEnable ? TEXT("true") : TEXT("false"), Components.Num());
			return MakeResult(EOptApplicability::Applies, Regime, Lever,
				TEXT("The point cloud tests the frustum inside its octree, not in the renderer. Measured "
					 "at street level: 2.96x (29.2 M -> 3.3 M points, 8826 -> 690 nodes). From an overview "
					 "pose the same toggle buys ZERO -- the pose decides, not the dataset."),
				OptIndex, !bDryRun);
		}
		// Everything below is a regime with no point-cloud component in it, and the engine exposes
		// NO renderer-wide frustum-culling switch: `r.FrustumCull` does not exist (the console
		// answers "Command not recognized"). So there is no lever to pull, and saying otherwise
		// would report a toggle the panel never actually flipped.
		if (Regime == EUnrealVisRegime::Molecular)
		{
			return MakeResult(EOptApplicability::InertHere, Regime, TEXT("no lever (no engine CVar exists)"),
				TEXT("Measured inert on every PDB at every scale: a compact object viewed whole has "
					 "nothing outside the frustum. Structural, not a bug. Independently, the engine "
					 "offers no renderer-wide frustum switch -- the only real lever is per-component, "
					 "and a PDB has no point-cloud component."),
				OptIndex, false);
		}
		return MakeResult(EOptApplicability::InertHere, Regime, TEXT("no lever (no engine CVar exists)"),
			TEXT("Frustum culling is always on in the renderer and is not exposed as a switch. The only "
				 "steerable frustum test in this project is the point cloud's octree traversal "
				 "(bUseFrustumCulling), which needs a LiDAR component in the scene."),
			OptIndex, false);

	// -----------------------------------------------------------------------------------------
	// Distance culling -- routed to the subsystem that owns the primitives of this regime.
	// -----------------------------------------------------------------------------------------
	case UnrealVisOpt::DistanceCulling:
	{
		// 0 = unlimited in both commands; the enabled distance is the one used for the ablation.
		const int32 Distance = bEnable ? 20000 : 0;
		if (Regime == EUnrealVisRegime::PointCloud || Regime == EUnrealVisRegime::Mixed)
		{
			return Applied(FString::Printf(TEXT("unrealvis.LidarMaxDrawDistance %d"), Distance),
				TEXT("Per-component cull distance. Pays only on tiles that were inside the frustum: "
					 "what is already behind the camera cannot be culled twice."));
		}
		if (Regime == EUnrealVisRegime::Molecular)
		{
			return Applied(FString::Printf(TEXT("unrealvis.CullDistance %d"), Distance),
				TEXT("Per-instance distance culling on the atom/bond HISMs. Drops far context while "
					 "keeping the near region at full fidelity."));
		}
		return Blocked(EOptApplicability::NotApplicable,
			TEXT("No point-cloud or molecular primitives loaded to apply a cull distance to."));
	}

	// -----------------------------------------------------------------------------------------
	// Level of detail -- three different mechanisms wearing one name.
	// -----------------------------------------------------------------------------------------
	case UnrealVisOpt::LevelOfDetail:
		if (Regime == EUnrealVisRegime::PointCloud || Regime == EUnrealVisRegime::Mixed)
		{
			// MaxDepth truncates the octree. -1 restores the asset's own depth.
			return Applied(FString::Printf(TEXT("unrealvis.LidarMaxDepth %d"), bEnable ? 4 : -1),
				TEXT("Octree truncation. Measured: cuts points 182.4x and buys 1.48x of frame -- it "
					 "DEGRADES rather than culls, and the regime's Amdahl ceiling is 32 %."));
		}
		if (Regime == EUnrealVisRegime::NaniteSurface)
		{
			return Blocked(EOptApplicability::NotApplicable,
				TEXT("Nanite has no static-mesh LOD chain: it selects cluster detail per frame on its "
					 "own. r.ForceLOD would not reach it. See the Nanite<->LOD relation in the taxonomy."));
		}
		if (Regime == EUnrealVisRegime::Molecular)
		{
			return Inert(FString::Printf(TEXT("r.ForceLOD %d"), bEnable ? 0 : -1),
				TEXT("Impostor quads have no meaningful LOD chain, and the base pass costs 0.15 ms: "
					 "there is nothing here for LOD to save."));
		}
		return Blocked(EOptApplicability::NotApplicable, TEXT("No geometry loaded."));

	// -----------------------------------------------------------------------------------------
	// Catalogued, honestly unimplemented.
	// -----------------------------------------------------------------------------------------
	case UnrealVisOpt::EmptySpaceSkipping:
		return Blocked(EOptApplicability::NotImplemented,
			TEXT("Planned for the CT volume path (ray-march + empty-space skipping coupled to the "
				 "whisker band). Not implemented: the CT case currently renders an isosurface, not a volume."));

	case UnrealVisOpt::AmbientOcclusion:
	case UnrealVisOpt::VirtualShadow:
	case UnrealVisOpt::DataCompression:
	case UnrealVisOpt::StreamingLevel:
	case UnrealVisOpt::MLDrivenAlgorithm:
		return Blocked(EOptApplicability::NotImplemented,
			TEXT("In the catalogue from the literature survey, with no lever wired in this system. "
				 "Listed so the coverage gap is visible instead of implied."));

	default:
		return Blocked(EOptApplicability::NotImplemented,
			FString::Printf(TEXT("Index %d is outside the catalogue this dispatch was written against "
				"(%d entries). Run VerifyEnumMirror."), OptIndex, (int32)UnrealVisOpt::Count));
	}
}

// ---------------------------------------------------------------------------------------------
// TRACE. Every dispatch says, out loud, what it was asked and what it did.
//
// WHY (30 Jul 2026). The Lumen card was reported dead from the panel and alive from the console --
// on a lever whose two regime branches emit the SAME command, so the C++ cannot be the difference.
// Three causes stay open in that situation and they are indistinguishable from the outside: the
// graph never calls the node, it calls it with the wrong index, or it calls it with the wrong
// polarity (this panel's cards mean "apply the optimization", so the Lumen card ON must emit
// unrealvis.LumenGI 0 -- passing bEnable=false emits 1 and re-enables GI while reporting success).
//
// So the dispatch prints the call site, the index, the resolved name, the polarity, the regime and
// the exact lever string. Silence in the log now means the node was never reached, which is itself
// the answer. On screen as well as in the log: the panel is used in Standalone, where nobody has
// the output log open.
// ---------------------------------------------------------------------------------------------
namespace
{
	const TCHAR* ApplicabilityName(EOptApplicability A)
	{
		switch (A)
		{
		case EOptApplicability::Applies:			return TEXT("APPLIES");
		case EOptApplicability::InertHere:			return TEXT("APPLIES-BUT-INERT");
		case EOptApplicability::NotApplicable:		return TEXT("NOT-APPLICABLE");
		case EOptApplicability::NotAnOptimization:	return TEXT("NOT-AN-OPTIMIZATION");
		default:									return TEXT("NOT-IMPLEMENTED");
		}
	}

	const TCHAR* RegimeName(EUnrealVisRegime R)
	{
		switch (R)
		{
		case EUnrealVisRegime::Molecular:		return TEXT("Molecular");
		case EUnrealVisRegime::NaniteSurface:	return TEXT("NaniteSurface");
		case EUnrealVisRegime::PointCloud:		return TEXT("PointCloud");
		case EUnrealVisRegime::Mixed:			return TEXT("Mixed");
		default:								return TEXT("None");
		}
	}

	void TraceDispatch(const TCHAR* Caller, uint8 OptIndex, bool bEnable, const FOptimizationDispatchResult& Result)
	{
		const FString Line = FString::Printf(
			TEXT("[UnrealVis][opt] %s: index %d '%s' enable=%s | regime %s | %s | lever: %s"),
			Caller, (int32)OptIndex, *Result.OptimizationName, bEnable ? TEXT("true") : TEXT("false"),
			RegimeName(Result.Regime), ApplicabilityName(Result.Applicability),
			Result.Lever.IsEmpty() ? TEXT("(none touched)") : *Result.Lever);

		UE_LOG(LogTemp, Display, TEXT("%s"), *Line);
		if (GEngine)
		{
			// Keyed on the index so repeated presses of the same card replace their own line instead
			// of scrolling the previous one away.
			GEngine->AddOnScreenDebugMessage((uint64)9000 + OptIndex, 6.f,
				Result.bDispatched ? FColor::Green : FColor::Orange, Line);
		}
	}
}

FOptimizationDispatchResult UOptimizationDispatchLib::ApplyOptimization(UObject* WorldContextObject, uint8 OptIndex, bool bEnable)
{
	const FOptimizationDispatchResult Result = DispatchInternal(WorldContextObject, OptIndex, bEnable, /*bDryRun=*/false);
	TraceDispatch(TEXT("ApplyOptimization"), OptIndex, bEnable, Result);

	// APPLYING IS DECLARING, one card at a time too.
	//
	// The panel drives this through a ForEachLoop over its own list, so it never calls ApplySelection and
	// the declaration would otherwise never be recorded -- which is precisely the state measured on
	// 30 Jul: the readout listed a lever that no longer held, because the cards had been applied to an
	// empty world and nothing re-ran them when the data arrived.
	//
	// Recording here makes the existing graph correct with NO rewiring: cards applied before the dataset
	// exists are remembered, and the next dataset load re-runs them against the regime that is finally
	// there. It also survives the panel's own order, which is the one thing this code cannot dictate.
	if (bEnable)
	{
		GSelectedOptimizations.AddUnique(OptIndex);
	}
	else
	{
		GSelectedOptimizations.Remove(OptIndex);
	}
	// Deselecting the last card leaves an EMPTY selection that was nonetheless declared. Without this,
	// the next dataset load reads that emptiness as silence and harvests the card straight back.
	GSelectionIsExplicit = true;

	return Result;
}

FOptimizationDispatchResult UOptimizationDispatchLib::GetApplicability(UObject* WorldContextObject, uint8 OptIndex)
{
	// bEnable is irrelevant in dry-run: it only shapes the lever STRING, and the card shows the
	// enable form because that is what clicking it would do.
	return DispatchInternal(WorldContextObject, OptIndex, /*bEnable=*/true, /*bDryRun=*/true);
}

ESlateVisibility UOptimizationDispatchLib::GetUnavailableOverlayVisibility(UObject* WorldContextObject, uint8 OptIndex, FString& OutReason)
{
	const FOptimizationDispatchResult Result = GetApplicability(WorldContextObject, OptIndex);
	OutReason = Result.Note;

	// InertHere counts as available on purpose: the optimization DOES reach its lever, it just buys
	// nothing in this regime. Hiding it would hide a measured null result, which is a finding
	// (§A1-bis) and not an error -- and the user still needs to be able to run it and see the zero.
	const bool bAvailable = (Result.Applicability == EOptApplicability::Applies)
		|| (Result.Applicability == EOptApplicability::InertHere);

	// NOTHING LOADED IS NOT THE SAME AS NOT AVAILABLE, and the panel must stop conflating them.
	//
	// With an empty world every card except two answered NOT AVAILABLE, which reads as a broken tool
	// rather than as an unmet precondition -- and it is not even accurate: the answer is UNKNOWN, and
	// it will become knowable the moment a dataset loads. Since a card selected now is recorded and
	// re-applied at load (ReapplySelection), declaring intent before the data exists is legitimate, so
	// nothing here should discourage it. The card shows its status through GetCardStatusText instead.
	if (Result.Regime == EUnrealVisRegime::None)
	{
		return ESlateVisibility::Collapsed;
	}

	return bAvailable ? ESlateVisibility::Collapsed : ESlateVisibility::HitTestInvisible;
}

bool UOptimizationDispatchLib::IsOptimizationAvailable(UObject* WorldContextObject, uint8 OptIndex)
{
	const EOptApplicability Applicability = GetApplicability(WorldContextObject, OptIndex).Applicability;
	return Applicability == EOptApplicability::Applies || Applicability == EOptApplicability::InertHere;
}

void UOptimizationDispatchLib::ResetAllOptimizations(UObject* WorldContextObject)
{
	// Announced, because this call UNDOES cards. If the panel selects an optimization before the
	// dataset exists and the simulation then starts from defaults, the card was applied and wiped --
	// which from the outside looks exactly like a card that never worked. The log line is what tells
	// those two apart, and it is why it prints the caller's world state rather than a bare "reset".
	// DetectRegime outside the macro: it also records the resident regime for the panel, and
	// Shipping's UE_LOG does not evaluate its arguments.
	const EUnrealVisRegime RegimeNow = DetectRegime(WorldContextObject);
	UE_LOG(LogTemp, Display, TEXT("[UnrealVis][opt] ResetAllOptimizations: every lever back to the "
		"measurement baseline (regime now: %s). Any card applied before this point is UNDONE."),
		RegimeName(RegimeNow));

	// The measurement baseline, not "everything off": these are the values every benchmark in
	// Data_Numbers was taken at. Keeping the panel's reset identical to the benchmark preamble is
	// what makes a panel-driven run comparable to a console-driven one.
	Exec(WorldContextObject, TEXT("r.Nanite 1"));
	Exec(WorldContextObject, TEXT("r.Nanite.Culling.HZB 1"));
	Exec(WorldContextObject, TEXT("r.AllowOcclusionQueries 1"));
	// No r.FrustumCull here: the engine has no such CVar (the console answers "Command not
	// recognized"). Frustum culling is not an engine-wide switch at all -- the only real lever is
	// per-component (bUseFrustumCulling below), which is itself a finding about which taxonomy
	// cells the engine actually exposes. Emitting a command that does nothing would make the reset
	// look like it restores something it never touched.
	Exec(WorldContextObject, TEXT("r.ForceLOD -1"));
	Exec(WorldContextObject, TEXT("unrealvis.LumenGI 1"));

	// AND THE THREE CVARS THE PROXY DRIVES, WRITTEN DIRECTLY.
	//
	// unrealvis.LumenGI is a proxy: the renderer reads r.DynamicGlobalIlluminationMethod, and the proxy
	// only reaches it through its on-changed callback. So anything that writes the method WITHOUT going
	// through the proxy -- the hero preset, unrealvis.AO, a scalability group -- leaves the two
	// disagreeing, and from then on the proxy can no longer repair it: it already holds the value being
	// asked for, so setting it again is a no-op while the renderer stays in the other state. That is the
	// failure that reads as "the Lumen card stopped working, and only restarting the editor fixed it".
	//
	// Writing both makes the reset idempotent by construction. unrealvis.OptStatus prints them side by
	// side precisely so the disagreement is visible when it happens.
	Exec(WorldContextObject, TEXT("r.DynamicGlobalIlluminationMethod 1"));
	Exec(WorldContextObject, TEXT("r.ReflectionMethod 1"));
	Exec(WorldContextObject, TEXT("r.VolumetricFog 1"));
	Exec(WorldContextObject, TEXT("unrealvis.SphereBaseline 0"));
	Exec(WorldContextObject, TEXT("unrealvis.CullDistance 0"));
	Exec(WorldContextObject, TEXT("unrealvis.LidarMaxDrawDistance 0"));
	Exec(WorldContextObject, TEXT("unrealvis.LidarMaxDepth -1"));

	// THE POINT BUDGET IS A PRECONDITION, NOT A SETTING, and leaving it adaptive silences the whole
	// culling row of the matrix.
	//
	// Every point-cloud number in §C, §F and §G was taken at a NON-BINDING budget of 30 M with the
	// incremental ramp off, for one reason: while the budget is the binding constraint, the selector
	// hands back the same number of points however much the culling removes, so turning culling off
	// costs nothing and the cell reads 1.00x. That is what the 31 Jul run measured -- frustum culling
	// at 6.56 -> 6.54 ms from CAM_Street, where §C.3 measured 2.96x with the budget pinned. Same pose,
	// same data, same lever; the difference is which constraint was binding.
	//
	// It belongs in the reset rather than in the benchmark so that a panel-driven session and a
	// console-driven one are comparable by construction, which is this function's stated job.
	Exec(WorldContextObject, TEXT("r.LidarIncrementalBudget 0"));
	Exec(WorldContextObject, TEXT("r.LidarPointBudget 30000000"));

	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	TArray<ULidarPointCloudComponent*> Components;
	GatherLidarComponents(World, Components);
	for (ULidarPointCloudComponent* Component : Components)
	{
		if (Component)
		{
			Component->bUseFrustumCulling = true;
			Component->MarkRenderStateDirty();
		}
	}
}

void UOptimizationDispatchLib::SetSelectedOptimizations(const TArray<uint8>& OptIndices)
{
	GSelectedOptimizations = OptIndices;
	GSelectionIsExplicit = true;

	UE_LOG(LogTemp, Display, TEXT("[UnrealVis][opt] selection recorded: %d entr%s (not applied by this call)."),
		OptIndices.Num(), OptIndices.Num() == 1 ? TEXT("y") : TEXT("ies"));
}

TArray<uint8> UOptimizationDispatchLib::GetSelectedOptimizations()
{
	return GSelectedOptimizations;
}

namespace
{
	/**
	 * Every name the selection is known to travel under, read from the assets on 30 Jul.
	 *
	 * `ActiveOptimization` is the real one: DB_Optimization (the SaveGame) declares it as "Array of
	 * OptimizationNames Enums", and WB_StartSim reads it to print the "the following optimization will
	 * be applied" line. The others are the aliases the same thing wears elsewhere -- PC_UnrealVis holds
	 * `ActualOptimization` as a STRING (the HUD sentence, empty until a run starts) and
	 * ApplyGameOptimization takes it as `OptUsed`.
	 *
	 * Listed together rather than picking one, because which object holds the live copy depends on how
	 * far into the flow the user is, and that is precisely what this code must stop depending on.
	 */
	const TCHAR* const SelectionPropertyNames[] =
	{
		TEXT("ActiveOptimization"),
		TEXT("ActualOptimization"),
		TEXT("OptUsed"),
		TEXT("AppliedOpt"),
		TEXT("SelectedOptimization")
	};

	/**
	 * Everywhere worth looking, nearest first.
	 *
	 * The SaveGame is included because that is where the panel actually persists the choice, and it is
	 * NOT reachable from the world: it is a bare UObject the game loads and keeps a reference to. So it
	 * is found by iterating live SaveGame objects rather than by guessing a slot name -- a slot name
	 * that is wrong fails identically to a selection that is empty, and the two need to stay
	 * distinguishable.
	 */
	void CollectHarvestTargets(UWorld* World, TArray<UObject*>& Out)
	{
		if (APlayerController* Controller = World ? World->GetFirstPlayerController() : nullptr)
		{
			Out.Add(Controller);
			if (Controller->GetHUD())
			{
				Out.Add(Controller->GetHUD());
			}
		}
		if (UGameInstance* GameInstance = World ? World->GetGameInstance() : nullptr)
		{
			Out.Add(GameInstance);
		}
		if (AGameModeBase* GameMode = World ? World->GetAuthGameMode() : nullptr)
		{
			Out.Add(GameMode);
		}

		for (TObjectIterator<USaveGame> It; It; ++It)
		{
			USaveGame* SaveGame = *It;
			if (SaveGame && IsValid(SaveGame) && !SaveGame->IsTemplate())
			{
				Out.Add(SaveGame);
			}
		}
	}

	/**
	 * Read an array-of-enum-bytes property by name. Refuses anything else, loudly.
	 *
	 * The refusal matters more than the read: a property of the wrong shape at the right name would be
	 * reinterpreted as indices, and dispatch would then apply optimizations nobody selected while
	 * reporting success -- the exact class of silent wrongness this whole file exists to remove.
	 */
	bool ReadEnumByteArray(UObject* Owner, const FName PropertyName, TArray<uint8>& Out, FString& OutWhat)
	{
		if (!Owner)
		{
			return false;
		}

		FProperty* Property = Owner->GetClass()->FindPropertyByName(PropertyName);
		if (!Property)
		{
			return false;
		}

		// THE READOUT ITSELF, when that is what the property is.
		//
		// Measured 30 Jul: PC_UnrealVis holds ActualOptimization as a STRING -- the very text the HUD
		// prints under "Opt Used". Parsing it is not a fallback of convenience, it is the strictest
		// binding available: what the panel SAYS is applied becomes, by construction, what is applied.
		// The original defect was exactly the gap between those two, so closing it at the source beats
		// keeping a second array in sync with the sentence.
		if (const FStrProperty* StringProperty = CastField<FStrProperty>(Property))
		{
			const FString Text = StringProperty->GetPropertyValue(StringProperty->ContainerPtrToValuePtr<void>(Owner));
			if (Text.TrimStartAndEnd().IsEmpty())
			{
				OutWhat = FString::Printf(TEXT("'%s' on %s is an empty string -- nothing selected"),
					*PropertyName.ToString(), *Owner->GetClass()->GetName());
				return false;
			}

			// LONGEST NAME FIRST, and consume each match. The catalogue contains names that are
			// substrings of other names ("Instancing" inside "GPU instancing"), so a naive scan would
			// report two optimizations where the panel listed one -- and dispatch would then touch a
			// lever nobody asked for, which is the failure this whole file removes.
			TArray<int32> Order;
			for (int32 Index = 0; Index < UnrealVisOpt::Count; ++Index)
			{
				Order.Add(Index);
			}
			Order.Sort([](int32 L, int32 R)
			{
				return UOptimizationDispatchLib::GetOptimizationName(L).Len()
					 > UOptimizationDispatchLib::GetOptimizationName(R).Len();
			});

			FString Remaining = Text;
			for (const int32 Index : Order)
			{
				const FString Name = UOptimizationDispatchLib::GetOptimizationName(Index).TrimStartAndEnd();
				if (Name.IsEmpty())
				{
					continue;
				}
				const int32 At = Remaining.Find(Name, ESearchCase::IgnoreCase);
				if (At != INDEX_NONE)
				{
					Out.AddUnique((uint8)Index);
					Remaining.RemoveAt(At, Name.Len(), /*bAllowShrinking=*/false);
				}
			}

			// The raw text goes in the report either way: when the parse finds nothing, the sentence is
			// the only thing that can say whether the panel wrote something this code cannot read.
			OutWhat = FString::Printf(TEXT("'%s' on %s = \"%s\" -> %d name(s) matched"),
				*PropertyName.ToString(), *Owner->GetClass()->GetName(), *Text, Out.Num());
			return Out.Num() > 0;
		}

		const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property);
		if (!ArrayProperty)
		{
			OutWhat = FString::Printf(TEXT("'%s' on %s is a %s, neither an array nor a string -- not read"),
				*PropertyName.ToString(), *Owner->GetClass()->GetName(), *Property->GetClass()->GetName());
			return false;
		}

		// UserDefinedEnums are byte-backed, and Blueprint arrays of them surface as either FByteProperty
		// (with an Enum set) or FEnumProperty over a byte. Both are one byte wide; anything else is not
		// an enum array whatever it is called.
		const FProperty* Inner = ArrayProperty->Inner;
		const bool bEnumByte = (Inner->IsA<FByteProperty>() || Inner->IsA<FEnumProperty>()) && Inner->GetSize() == 1;
		if (!bEnumByte)
		{
			OutWhat = FString::Printf(TEXT("'%s' on %s is an array of %s (%d bytes) -- not enum bytes, not read"),
				*PropertyName.ToString(), *Owner->GetClass()->GetName(), *Inner->GetClass()->GetName(), Inner->GetSize());
			return false;
		}

		FScriptArrayHelper Helper(ArrayProperty, ArrayProperty->ContainerPtrToValuePtr<void>(Owner));
		for (int32 Index = 0; Index < Helper.Num(); ++Index)
		{
			Out.AddUnique(*reinterpret_cast<const uint8*>(Helper.GetRawPtr(Index)));
		}

		OutWhat = FString::Printf(TEXT("'%s' on %s: %d entr%s"),
			*PropertyName.ToString(), *Owner->GetClass()->GetName(), Helper.Num(),
			Helper.Num() == 1 ? TEXT("y") : TEXT("ies"));
		return true;
	}
}

bool UOptimizationDispatchLib::HarvestSelectionFromUI(UObject* WorldContextObject, FString& OutReport)
{
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;

	TArray<UObject*> Targets;
	CollectHarvestTargets(World, Targets);
	if (Targets.Num() == 0)
	{
		OutReport = TEXT("[UnrealVis][opt] harvest: no controller, game instance or save game to read a selection from.");
		UE_LOG(LogTemp, Warning, TEXT("%s"), *OutReport);
		return false;
	}

	TArray<FString> Tried;
	for (UObject* Target : Targets)
	{
		for (const TCHAR* Name : SelectionPropertyNames)
		{
			TArray<uint8> Found;
			FString What;
			if (ReadEnumByteArray(Target, FName(Name), Found, What))
			{
				GSelectedOptimizations = Found;

				// Names resolved from the asset, not bare indices: an index means nothing to whoever
				// reads the log, and a wrong harvest has to be recognisable at a glance.
				TArray<FString> Labels;
				for (const uint8 Index : Found)
				{
					Labels.Add(FString::Printf(TEXT("%d %s"), (int32)Index, *GetOptimizationName(Index)));
				}

				OutReport = FString::Printf(TEXT("[UnrealVis][opt] harvest: recovered from %s -> %s"),
					*What, *FString::Join(Labels, TEXT(", ")));
				UE_LOG(LogTemp, Display, TEXT("%s"), *OutReport);
				return true;
			}
			if (!What.IsEmpty())
			{
				Tried.Add(What);
			}
		}
	}

	// Where it looked, always. An empty selection and a selection this code cannot see produce the same
	// screen, and only the list of objects actually searched separates them.
	TArray<FString> Searched;
	for (const UObject* Target : Targets)
	{
		Searched.Add(Target->GetClass()->GetName());
	}

	OutReport = FString::Printf(
		TEXT("[UnrealVis][opt] harvest: nothing usable. Searched %s.%s"),
		*FString::Join(Searched, TEXT(", ")),
		Tried.Num() > 0 ? *FString::Printf(TEXT("\n  %s"), *FString::Join(Tried, TEXT("\n  "))) : TEXT(""));
	UE_LOG(LogTemp, Warning, TEXT("%s"), *OutReport);
	return false;
}

TArray<FOptimizationDispatchResult> UOptimizationDispatchLib::ReapplySelection(UObject* WorldContextObject, FString& OutSummary)
{
	if (GSelectedOptimizations.Num() == 0 && !GSelectionIsExplicit)
	{
		// Nothing announced YET. Before concluding there is nothing to apply, ask the UI directly -- on
		// the path the user actually takes, ApplyGameOptimization never fires, so "not announced" and
		// "not selected" used to look identical from here.
		//
		// Guarded by GSelectionIsExplicit, because once the panel HAS spoken this rescue becomes the
		// bug it was written to fix, mirrored: it resurrects a deselected card out of a stale SaveGame
		// and applies a lever the user just switched off.
		FString HarvestReport;
		HarvestSelectionFromUI(WorldContextObject, HarvestReport);
	}

	if (GSelectedOptimizations.Num() == 0)
	{
		// IT SAID BASELINE AND DID NOT SET IT. Found from a user report on 31 Jul: deselect Lumen GI,
		// reload the dataset, and the lighting stays cheap -- because with an empty selection this
		// returned early, announcing the measurement baseline while every lever kept whatever the
		// PREVIOUS run had left it at. "No selection" has to mean the baseline is installed, not that
		// nothing happens; otherwise a deselected card is indistinguishable from a broken one, and any
		// number taken afterwards silently belongs to the earlier configuration.
		ResetAllOptimizations(WorldContextObject);

		OutSummary = TEXT("[UnrealVis][opt] no selection, in the panel or announced -- every lever has "
			"been put back to the measurement baseline, which is what the dataset now runs at.");
		UE_LOG(LogTemp, Display, TEXT("%s"), *OutSummary);
		return TArray<FOptimizationDispatchResult>();
	}

	// PRUNE FIRST, against the regime that is resident NOW.
	//
	// A card chosen while the point cloud was loaded reaches nothing on a molecule, and carrying it
	// forward is what let Start Simulation announce four optimizations where two could be pulled. The
	// entry is dropped and named rather than skipped in silence -- "it did not apply" and "it was never
	// there" have to stay distinguishable, which is the rule this whole file is built on.
	FString PruneReport;
	PruneSelectionToRegime(WorldContextObject, PruneReport);

	// A COPY, not the global. ApplySelection resets before it applies, and the reset path writes the
	// selection through ApplyOptimization; handing over a reference to the global would let the array
	// be mutated while it is being iterated, and the loop would silently apply a shorter list than the
	// one the panel declared.
	const TArray<uint8> Snapshot = GSelectedOptimizations;

	// Reset included: levers set against the PREVIOUS regime survive a dataset switch in silence, and
	// leaving them would attribute the old regime's configuration to the new one's numbers.
	return ApplySelection(WorldContextObject, Snapshot, /*bResetFirst=*/true, OutSummary);
}

TArray<FOptimizationDispatchResult> UOptimizationDispatchLib::ApplySelection(UObject* WorldContextObject,
	const TArray<uint8>& OptIndices, bool bResetFirst, FString& OutSummary)
{
	// Applying IS declaring: the two can never diverge if one call does both.
	GSelectedOptimizations = OptIndices;
	GSelectionIsExplicit = true;

	TArray<FOptimizationDispatchResult> Results;
	Results.Reserve(OptIndices.Num());

	// Reset FIRST, never last. See the header: the reset's own unrealvis.LumenGI 1 is what silently
	// undoes a Lumen card when a graph runs the two in the other order.
	if (bResetFirst)
	{
		ResetAllOptimizations(WorldContextObject);
	}

	const EUnrealVisRegime Regime = DetectRegime(WorldContextObject);

	TArray<FString> Lines;
	Lines.Add(FString::Printf(TEXT("[UnrealVis][opt] selection of %d against regime %s:"),
		OptIndices.Num(), RegimeName(Regime)));

	if (OptIndices.Num() == 0)
	{
		// Named rather than left as an empty list. "No optimization selected" and "the selection was
		// never passed to this node" produce the same screen, and only one of them is a wiring fault.
		Lines.Add(TEXT("  (empty selection -- baseline only)"));
	}

	int32 Dispatched = 0;
	for (const uint8 OptIndex : OptIndices)
	{
		const FOptimizationDispatchResult Result = ApplyOptimization(WorldContextObject, OptIndex, /*bEnable=*/true);
		Results.Add(Result);
		Dispatched += Result.bDispatched ? 1 : 0;

		Lines.Add(FString::Printf(TEXT("  %-28s %-20s %s"),
			*Result.OptimizationName, ApplicabilityName(Result.Applicability),
			Result.Lever.IsEmpty() ? TEXT("(no lever touched)") : *Result.Lever));
	}

	Lines.Add(FString::Printf(TEXT("  %d of %d reached a lever."), Dispatched, OptIndices.Num()));
	OutSummary = FString::Join(Lines, TEXT("\n"));

	UE_LOG(LogTemp, Display, TEXT("%s"), *OutSummary);

	return Results;
}

bool UOptimizationDispatchLib::CanChooseOptimizations(UObject* WorldContextObject, FString& OutReason)
{
	const EUnrealVisRegime Regime = DetectRegime(WorldContextObject);
	if (Regime != EUnrealVisRegime::None)
	{
		OutReason = FString::Printf(
			TEXT("Regime: %s. Each card reports whether it reaches a lever on THIS data, and which one."),
			RegimeName(Regime));
		return true;
	}

	// NO LONGER A GATE, and the reason is a change in what the panel can promise.
	//
	// It returned false here for as long as a selection made against an empty world was LOST: the cards
	// were applied to nothing and the dataset then loaded over them, so allowing the choice would have
	// been allowing a lie. That is no longer true. ApplyOptimization records every card, the loader
	// calls ReapplySelection when the data arrives, and PruneSelectionToRegime drops whatever cannot
	// reach a lever there. Declaring intent before loading is now honoured, so blocking it only removes
	// a legitimate order of work -- and with the dataset entry gone from the rail, it removed the panel.
	OutReason = TEXT("No dataset loaded, so which optimization pays cannot be answered yet -- that is a "
		"property of the data. Choices made now are recorded and applied when a dataset loads; any that "
		"cannot reach a lever there will be dropped and named.");
	return true;
}

// ---------------------------------------------------------------------------------------------
// THE PANEL, FROM THE CONSOLE.
//
// These drive the SAME entry point the panel's node calls -- not a copy of it. That is the whole
// point: when a card looks dead, running its index here separates the two halves of the system in
// one line. If unrealvis.OptApply 16 1 moves the frame and the card does not, the C++ is exonerated
// and the fault is in the graph; if neither moves it, the fault is in the lever and the graph is
// exonerated. Guessing between those two is what costs an afternoon.
//
// It also removes a standing inconsistency in the paper: every number in Data_Numbers came from raw
// console commands while the manuscript claims the panel embodies the taxonomy. Numbers taken
// through OptApply go through the panel's own dispatch, so "measured through the tool" stops being
// a claim and becomes a fact about which function ran.
// ---------------------------------------------------------------------------------------------
static FAutoConsoleCommandWithWorldAndArgs GOptApplyCommand(
	TEXT("unrealvis.OptApply"),
	TEXT("unrealvis.OptApply <index> [0|1] -- run one catalogue entry through the PANEL's dispatch. "
		 "1 (default) = apply the optimization. Use unrealvis.OptList for the indices."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World)
	{
		if (Args.Num() < 1)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][opt] OptApply: need <index> [0|1]. See unrealvis.OptList."));
			return;
		}
		const int32 Index = FCString::Atoi(*Args[0]);
		const bool bEnable = (Args.Num() > 1) ? (FCString::Atoi(*Args[1]) != 0) : true;
		if (Index < 0 || Index > 255)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][opt] OptApply: index %d out of range."), Index);
			return;
		}
		UOptimizationDispatchLib::ApplyOptimization(World, (uint8)Index, bEnable);
	}));

// ---------------------------------------------------------------------------------------------
// WHAT THE PANEL CLAIMS, AGAINST WHAT THE ENGINE HOLDS.
//
// The readout listing "Lumen GI (Disable)" while GI was on is not a display bug: the two are separate
// pieces of state and nothing was checking them against each other. Printing them side by side turns
// "the UI is lying" from an impression into a two-column diff, and it is the check to run before
// trusting any frame time -- a number taken while the declared configuration is not the installed one
// belongs to neither of them.
// ---------------------------------------------------------------------------------------------
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GOptSelectCommand(
	TEXT("unrealvis.OptSelect"),
	TEXT("unrealvis.OptSelect <i> [i ...] -- declare a selection and apply it, exactly as the panel's "
		 "Save + Start would. No argument clears it. The selection then follows every dataset switch."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		TArray<uint8> Selection;
		for (const FString& Arg : Args)
		{
			const int32 Index = FCString::Atoi(*Arg);
			if (Index < 0 || Index > 255)
			{
				Ar.Logf(TEXT("[UnrealVis][opt] OptSelect: index %d out of range -- nothing changed."), Index);
				return;
			}
			Selection.Add((uint8)Index);
		}

		// The whole chain in one line, so the C++ half can be exercised before a single node is wired:
		// declare -> reset -> apply -> and stay declared across the next dataset load.
		FString Summary;
		UOptimizationDispatchLib::ApplySelection(World, Selection, /*bResetFirst=*/true, Summary);
		Ar.Logf(TEXT("%s"), *Summary);
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GOptStatusCommand(
	TEXT("unrealvis.OptStatus"),
	TEXT("unrealvis.OptStatus -- the selection the panel has declared, next to the value each lever "
		 "actually holds right now. Disagreement here explains any number that will not reproduce."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& /*Args*/, UWorld* World, FOutputDevice& Ar)
	{
		const EUnrealVisRegime Regime = UOptimizationDispatchLib::DetectRegime(World);
		Ar.Logf(TEXT("[UnrealVis][opt] regime: %s"), RegimeName(Regime));

		TArray<uint8> Selection = UOptimizationDispatchLib::GetSelectedOptimizations();
		if (Selection.Num() == 0)
		{
			// "Nothing selected" and "nothing announced" print the same line unless the panel is asked.
			// Asking here rather than only inside a load is what makes this command diagnose the case
			// instead of reproducing it.
			FString HarvestReport;
			UOptimizationDispatchLib::HarvestSelectionFromUI(World, HarvestReport);
			Ar.Logf(TEXT("%s"), *HarvestReport);
			Selection = UOptimizationDispatchLib::GetSelectedOptimizations();
		}
		if (Selection.Num() == 0)
		{
			Ar.Logf(TEXT("  declared selection: NONE (baseline)"));
		}
		for (const uint8 OptIndex : Selection)
		{
			const FOptimizationDispatchResult R = UOptimizationDispatchLib::GetApplicability(World, OptIndex);
			Ar.Logf(TEXT("  declared: %2d %-28s %-20s would touch: %s"),
				(int32)OptIndex, *R.OptimizationName, ApplicabilityName(R.Applicability),
				R.Lever.IsEmpty() ? TEXT("(nothing)") : *R.Lever);
		}

		// r.DynamicGlobalIlluminationMethod is listed next to unrealvis.LumenGI on purpose: the second is
		// the toggle, the FIRST is what the renderer reads. They disagree the moment anything else writes
		// the method -- a scalability group, a post-process volume, the hero preset -- and when they do,
		// it is the method that decides what you are looking at.
		static const TCHAR* const Levers[] =
		{
			TEXT("unrealvis.LumenGI"),
			TEXT("r.DynamicGlobalIlluminationMethod"),
			TEXT("r.ReflectionMethod"),
			TEXT("r.VolumetricFog"),
			TEXT("r.Nanite"),
			TEXT("r.Nanite.Culling.HZB"),
			TEXT("r.AllowOcclusionQueries"),
			TEXT("r.ForceLOD"),
			TEXT("unrealvis.CullDistance"),
			TEXT("unrealvis.LidarMaxDrawDistance"),
			TEXT("unrealvis.LidarMaxDepth"),
			TEXT("unrealvis.SphereBaseline")
		};

		Ar.Logf(TEXT("  -- installed --"));
		for (const TCHAR* Name : Levers)
		{
			const IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name);
			Ar.Logf(TEXT("  %-38s %s"), Name, CVar ? *CVar->GetString() : TEXT("(does not exist)"));
		}
	}));

static FAutoConsoleCommandWithWorldAndArgs GOptListCommand(
	TEXT("unrealvis.OptList"),
	TEXT("unrealvis.OptList -- every catalogue entry with the lever it would touch in the regime "
		 "that is loaded RIGHT NOW. This is the taxonomy, evaluated against the current scene."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>& /*Args*/, UWorld* World)
	{
		const EUnrealVisRegime Regime = UOptimizationDispatchLib::DetectRegime(World);
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis][opt] regime: %s"), RegimeName(Regime));

		FString MirrorReport;
		if (!UOptimizationDispatchLib::VerifyEnumMirror(MirrorReport))
		{
			// Printed FIRST and as a warning: if the asset enum drifted, every index below is suspect,
			// and a card dispatching to the wrong lever is exactly the failure this file removes.
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][opt] ENUM MIRROR DRIFTED -- indices below may not "
				"mean what the panel thinks they mean:\n%s"), *MirrorReport);
		}

		for (int32 i = 0; i < UnrealVisOpt::Count; ++i)
		{
			const FOptimizationDispatchResult R = UOptimizationDispatchLib::GetApplicability(World, (uint8)i);
			UE_LOG(LogTemp, Display, TEXT("  %2d  %-28s %-20s %s"),
				i, *R.OptimizationName, ApplicabilityName(R.Applicability),
				R.Lever.IsEmpty() ? TEXT("(no lever)") : *R.Lever);
		}
	}));

// =============================================================================================
// SELECTION OWNERSHIP -- the C++ holds the selection, the widgets read it back.
//
// Diagnosed from the running app on 31 Jul: "Selected" on a card that carried its own NOT AVAILABLE
// overlay, four optimizations announced by Start Simulation where the regime could pull two, and a
// deselect that changed neither. Two arrays, no pruning, and one of the two persisted to disk.
// =============================================================================================

namespace
{
	/**
	 * Write the selection into a property, in whichever of the two shapes it is declared.
	 *
	 * The mirror image of ReadEnumByteArray, and refuses on the same grounds: a property of the wrong
	 * shape at the right name is left ALONE rather than reinterpreted. Writing bytes into something
	 * that is not an enum array would corrupt whatever it really is, and the failure would surface far
	 * from here.
	 */
	bool WriteSelectionProperty(UObject* Owner, const FName PropertyName, const TArray<uint8>& Selection, FString& OutWhat)
	{
		if (!Owner)
		{
			return false;
		}

		FProperty* Property = Owner->GetClass()->FindPropertyByName(PropertyName);
		if (!Property)
		{
			return false;
		}

		// The string form is the HUD sentence. It is regenerated rather than edited: the widget prints
		// it verbatim, so leaving a stale name in it would put a lever in front of the user that the
		// dispatch is not going to pull -- which is the defect being fixed, in its most visible form.
		if (const FStrProperty* StringProperty = CastField<FStrProperty>(Property))
		{
			FString Text;
			for (const uint8 Index : Selection)
			{
				Text += FString::Printf(TEXT("| %s "), *UOptimizationDispatchLib::GetOptimizationName(Index));
			}
			if (Selection.Num() > 0)
			{
				Text += TEXT("|");
			}
			StringProperty->SetPropertyValue(StringProperty->ContainerPtrToValuePtr<void>(Owner), Text);
			OutWhat = FString::Printf(TEXT("'%s' on %s <- \"%s\""),
				*PropertyName.ToString(), *Owner->GetClass()->GetName(), *Text);
			return true;
		}

		const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property);
		if (!ArrayProperty)
		{
			return false;
		}

		const FProperty* Inner = ArrayProperty->Inner;
		const bool bEnumByte = (Inner->IsA<FByteProperty>() || Inner->IsA<FEnumProperty>()) && Inner->GetSize() == 1;
		if (!bEnumByte)
		{
			OutWhat = FString::Printf(TEXT("'%s' on %s is an array of %s -- NOT written"),
				*PropertyName.ToString(), *Owner->GetClass()->GetName(), *Inner->GetClass()->GetName());
			return false;
		}

		FScriptArrayHelper Helper(ArrayProperty, ArrayProperty->ContainerPtrToValuePtr<void>(Owner));
		Helper.Resize(Selection.Num());
		for (int32 Index = 0; Index < Selection.Num(); ++Index)
		{
			*reinterpret_cast<uint8*>(Helper.GetRawPtr(Index)) = Selection[Index];
		}

		OutWhat = FString::Printf(TEXT("'%s' on %s <- %d entr%s"),
			*PropertyName.ToString(), *Owner->GetClass()->GetName(), Selection.Num(),
			Selection.Num() == 1 ? TEXT("y") : TEXT("ies"));
		return true;
	}
}

bool UOptimizationDispatchLib::PushSelectionToUI(UObject* WorldContextObject, FString& OutReport)
{
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;

	TArray<UObject*> Targets;
	CollectHarvestTargets(World, Targets);

	TArray<FString> Written;
	for (UObject* Target : Targets)
	{
		for (const TCHAR* const Name : SelectionPropertyNames)
		{
			FString What;
			if (WriteSelectionProperty(Target, FName(Name), GSelectedOptimizations, What))
			{
				Written.Add(What);
			}
		}
	}

	if (Written.Num() == 0)
	{
		OutReport = TEXT("[UnrealVis][opt] nothing to push into: no selection property of a known shape was "
			"found. The C++ selection is still authoritative -- the widgets will simply keep showing their "
			"own copy.");
		UE_LOG(LogTemp, Warning, TEXT("%s"), *OutReport);
		return false;
	}

	OutReport = FString::Printf(TEXT("[UnrealVis][opt] selection pushed to %d propert%s:\n  %s"),
		Written.Num(), Written.Num() == 1 ? TEXT("y") : TEXT("ies"), *FString::Join(Written, TEXT("\n  ")));
	UE_LOG(LogTemp, Display, TEXT("%s"), *OutReport);
	return true;
}

bool UOptimizationDispatchLib::IsOptimizationSelected(uint8 OptIndex)
{
	return GSelectedOptimizations.Contains(OptIndex);
}

bool UOptimizationDispatchLib::ToggleOptimization(UObject* WorldContextObject, uint8 OptIndex, FString& OutReport)
{
	const bool bWasSelected = GSelectedOptimizations.Contains(OptIndex);
	const bool bNowSelected = !bWasSelected;

	// Applying is what records it: ApplyOptimization owns the mirror, so going through it keeps one
	// writer instead of two. The lever moves in the same call, which is also what makes a click
	// verifiable -- the frame changes while the user is looking at it.
	const FOptimizationDispatchResult Result = ApplyOptimization(WorldContextObject, OptIndex, bNowSelected);

	FString PushReport;
	PushSelectionToUI(WorldContextObject, PushReport);

	OutReport = FString::Printf(TEXT("%s %s -- %s"),
		bNowSelected ? TEXT("SELECTED") : TEXT("deselected"),
		*Result.OptimizationName,
		Result.bDispatched ? *Result.Lever : *FString::Printf(TEXT("no lever touched (%s)"), *Result.Note));

	UE_LOG(LogTemp, Display, TEXT("[UnrealVis][opt] %s"), *OutReport);
	return bNowSelected;
}

void UOptimizationDispatchLib::ClearSelection(UObject* WorldContextObject)
{
	GSelectedOptimizations.Reset();
	GSelectionIsExplicit = true;

	// Reset AFTER emptying, never before: the reset path writes through ApplyOptimization for some
	// levers, and an empty array is what makes that write a no-op instead of a re-add.
	ResetAllOptimizations(WorldContextObject);

	FString PushReport;
	PushSelectionToUI(WorldContextObject, PushReport);

	UE_LOG(LogTemp, Display, TEXT("[UnrealVis][opt] selection cleared, every lever back to baseline."));
}

int32 UOptimizationDispatchLib::PruneSelectionToRegime(UObject* WorldContextObject, FString& OutReport)
{
	const EUnrealVisRegime Regime = DetectRegime(WorldContextObject);
	if (Regime == EUnrealVisRegime::None)
	{
		// Nothing loaded means applicability is UNKNOWN, not false. Pruning here would silently throw
		// away a choice the user is entitled to make before the data exists.
		OutReport = TEXT("[UnrealVis][opt] no dataset loaded -- selection kept as declared, nothing pruned.");
		return 0;
	}

	TArray<FString> Dropped;
	for (int32 Index = GSelectedOptimizations.Num() - 1; Index >= 0; --Index)
	{
		const uint8 OptIndex = GSelectedOptimizations[Index];
		const FOptimizationDispatchResult Result = GetApplicability(WorldContextObject, OptIndex);

		const bool bReaches = (Result.Applicability == EOptApplicability::Applies)
			|| (Result.Applicability == EOptApplicability::InertHere);
		if (!bReaches)
		{
			Dropped.Add(FString::Printf(TEXT("%s -- %s"), *Result.OptimizationName, *Result.Note));
			GSelectedOptimizations.RemoveAt(Index);
		}
	}

	if (Dropped.Num() > 0)
	{
		FString PushReport;
		PushSelectionToUI(WorldContextObject, PushReport);

		// Reversed because the scan runs backwards: the report should read in catalogue order, not in
		// removal order, or two runs of the same prune print different-looking reports.
		Algo::Reverse(Dropped);
		OutReport = FString::Printf(
			TEXT("[UnrealVis][opt] %d entr%s dropped: they reach no lever in regime %s.\n  %s"),
			Dropped.Num(), Dropped.Num() == 1 ? TEXT("y") : TEXT("ies"), RegimeName(Regime),
			*FString::Join(Dropped, TEXT("\n  ")));
		UE_LOG(LogTemp, Display, TEXT("%s"), *OutReport);
	}
	else
	{
		OutReport = FString::Printf(TEXT("[UnrealVis][opt] every selected entry reaches a lever in regime %s."),
			RegimeName(Regime));
	}

	return Dropped.Num();
}

FString UOptimizationDispatchLib::GetSelectionSummaryText(UObject* WorldContextObject)
{
	if (GSelectedOptimizations.Num() == 0)
	{
		return TEXT("No optimization selected: the dataset runs at the measurement baseline. That is a "
			"valid configuration, and it is the one every number in the paper is compared against.");
	}

	const EUnrealVisRegime Regime = DetectRegime(WorldContextObject);
	if (Regime == EUnrealVisRegime::None)
	{
		FString Names;
		for (const uint8 Index : GSelectedOptimizations)
		{
			Names += FString::Printf(TEXT("\n  %s"), *GetOptimizationName(Index));
		}
		return FString::Printf(TEXT("Declared, not yet applied -- no dataset is loaded, so which of these "
			"reaches a lever is not decidable yet:%s"), *Names);
	}

	TArray<FString> WillApply;
	TArray<FString> WillSkip;
	for (const uint8 Index : GSelectedOptimizations)
	{
		const FOptimizationDispatchResult Result = GetApplicability(WorldContextObject, Index);
		switch (Result.Applicability)
		{
		case EOptApplicability::Applies:
			WillApply.Add(FString::Printf(TEXT("  %s  ->  %s"), *Result.OptimizationName, *Result.Lever));
			break;
		case EOptApplicability::InertHere:
			// Named apart, because it is neither a win nor a mistake: the lever IS pulled and is
			// measured to buy nothing here. Presenting it as "will be applied" without that word would
			// promise a gain the regime cannot deliver.
			WillApply.Add(FString::Printf(TEXT("  %s  ->  %s   (measured inert in this regime)"),
				*Result.OptimizationName, Result.Lever.IsEmpty() ? TEXT("no lever exists") : *Result.Lever));
			break;
		default:
			WillSkip.Add(FString::Printf(TEXT("  %s  --  %s"), *Result.OptimizationName, *Result.Note));
			break;
		}
	}

	FString Text = FString::Printf(TEXT("Regime: %s\n"), RegimeName(Regime));
	if (WillApply.Num() > 0)
	{
		Text += FString::Printf(TEXT("Will be applied:\n%s\n"), *FString::Join(WillApply, TEXT("\n")));
	}
	if (WillSkip.Num() > 0)
	{
		Text += FString::Printf(TEXT("Will be SKIPPED (no lever on this data):\n%s\n"),
			*FString::Join(WillSkip, TEXT("\n")));
	}
	return Text;
}

FString UOptimizationDispatchLib::GetCardStatusText(UObject* WorldContextObject, uint8 OptIndex)
{
	const FOptimizationDispatchResult Result = GetApplicability(WorldContextObject, OptIndex);

	if (Result.Regime == EUnrealVisRegime::None)
	{
		return TEXT("No dataset loaded -- applicability unknown. Selecting this now is recorded and "
			"applied when data arrives.");
	}

	switch (Result.Applicability)
	{
	case EOptApplicability::Applies:
		return FString::Printf(TEXT("Applies here -> %s"), *Result.Lever);
	case EOptApplicability::InertHere:
		return FString::Printf(TEXT("Reaches its lever, measured to buy nothing in this regime. %s"), *Result.Note);
	default:
		return Result.Note;
	}
}

// ---------------------------------------------------------------------------------------------
// Console entry points for the selection, so the panel can be checked without the panel.
// ---------------------------------------------------------------------------------------------

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GOptSelectionCommand(
	TEXT("unrealvis.OptSelection"),
	TEXT("What is selected and what each entry will actually pull in the loaded regime."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(
		[](const TArray<FString>& /*Args*/, UWorld* World, FOutputDevice& Ar)
		{
			Ar.Logf(TEXT("%s"), *UOptimizationDispatchLib::GetSelectionSummaryText(World));
		}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GOptClearCommand(
	TEXT("unrealvis.OptClear"),
	TEXT("Empty the selection everywhere it is held (including the SaveGame the panel persists it in) "
		 "and put every lever back to the measurement baseline."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(
		[](const TArray<FString>& /*Args*/, UWorld* World, FOutputDevice& Ar)
		{
			UOptimizationDispatchLib::ClearSelection(World);
			Ar.Logf(TEXT("[UnrealVis][opt] cleared."));
		}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GOptToggleCommand(
	TEXT("unrealvis.OptToggle"),
	TEXT("unrealvis.OptToggle <index> -- flip one card exactly as the panel button does."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(
		[](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
		{
			if (Args.Num() < 1)
			{
				Ar.Logf(TEXT("usage: unrealvis.OptToggle <index>   (see unrealvis.OptList)"));
				return;
			}
			FString Report;
			UOptimizationDispatchLib::ToggleOptimization(World, (uint8)FCString::Atoi(*Args[0]), Report);
			Ar.Logf(TEXT("%s"), *Report);
		}));

