#include "VisualPreset.h"

#include "AtomInstancer.h"
#include "Camera/CameraComponent.h"
#include "Engine/PostProcessVolume.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "OptimizationDispatch.h"

#include "Components/DirectionalLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "Engine/DirectionalLight.h"
#include "Engine/Engine.h"
#include "Engine/Light.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Engine/GameViewportClient.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "Misc/Paths.h"
#include "TimerManager.h"
#include "UnrealClient.h"
#include "LidarPointCloud.h"
#include "LidarPointCloudComponent.h"
#include "LidarPointCloudShared.h"

#if STATS
#include "Stats/StatsData.h"
#endif

namespace
{
	/** Values of one declared configuration. Kept as data so the two presets can be diffed by eye. */
	struct FLidarAppearance
	{
		float PointSize;
		float PointSizeBias;
		float GapFillingStrength;
		ELidarPointCloudSpriteShape Shape;
		ELidarPointCloudColorationMode Coloration;
		ELidarPointCloudScalingMethod Scaling;
		float Saturation;
		float Contrast;
		float IntensityInfluence;

		// SPRITE ORIENTATION BELONGS TO THE PRESET, and putting it here is what keeps the existing
		// measurements valid. Baked normals let each splat face the surface instead of the camera, which
		// changes the shading of every point -- so if it were switched on globally, every number in
		// Data_Numbers SSC-SSL would silently stop describing the configuration it was taken in. Held per
		// preset instead: `measure` stays camera-facing (the configuration those numbers were measured
		// in) and `hero` takes the normals. The bake itself lives in the ASSET and is shared by both.
		ELidarPointCloudSpriteOrientation Orientation;
	};

	// MEASURE = the plugin defaults the C-G benchmarks ran on (LidarPointCloudComponent.cpp:20-41).
	// Reproduced here explicitly rather than by "reset to default" so the benchmark configuration is
	// written down in one readable place.
	const FLidarAppearance MeasureAppearance =
	{
		/* PointSize          */ 1.0f,
		/* PointSizeBias      */ 0.035f,
		/* GapFillingStrength */ 0.0f,
		/* Shape              */ ELidarPointCloudSpriteShape::Square,
		/* Coloration         */ ELidarPointCloudColorationMode::Data,
		/* Scaling            */ ELidarPointCloudScalingMethod::PerNodeAdaptive,
		/* Saturation         */ 1.0f,
		/* Contrast           */ 1.0f,
		/* IntensityInfluence */ 0.0f,
		/* Orientation        */ ELidarPointCloudSpriteOrientation::PreferFacingCamera
	};

	// HERO = starting point for the figure, not a tuned result. Rationale per lever in
	// Implementation_Protocol SS6.1; converge from here with unrealvis.LidarSet and record what won.
	//   GapFilling 1.0 : the plugin's own answer to "the cloud looks sparse" -- fills between splats.
	//   Circle         : squares read as debug output, circles read as data. Costs a masked shader.
	//   Bias 0.045     : inside the 0.035-0.05 the plugin recommends for hiding LOD seams.
	//   PointSize 1.5  : splats must close the surface without smearing it; the value to tune first.
	const FLidarAppearance HeroAppearance =
	{
		/* PointSize          */ 1.5f,
		/* PointSizeBias      */ 0.045f,
		/* GapFillingStrength */ 1.0f,
		/* Shape              */ ELidarPointCloudSpriteShape::Circle,
		/* Coloration         */ ELidarPointCloudColorationMode::Data,
		/* Scaling            */ ELidarPointCloudScalingMethod::PerNodeAdaptive,
		/* Saturation         */ 1.15f,
		/* Contrast           */ 1.08f,
		/* IntensityInfluence */ 0.0f,
		// Baked 3 Aug (33 s for 29,219,684 points). Harmless where no bake exists: the plugin falls back
		// to camera-facing on a zeroed normal -- which is also why 'the bake was lost' and 'the bake makes
		// no difference' look identical, and why unrealvis.LidarNormalsCheck exists.
		/* Orientation        */ ELidarPointCloudSpriteOrientation::PreferFacingNormal
	};

	const TCHAR* ShapeName(ELidarPointCloudSpriteShape Shape)
	{
		return Shape == ELidarPointCloudSpriteShape::Circle ? TEXT("Circle") : TEXT("Square");
	}

	const TCHAR* ColorationName(ELidarPointCloudColorationMode Mode)
	{
		switch (Mode)
		{
		case ELidarPointCloudColorationMode::None:							return TEXT("None");
		case ELidarPointCloudColorationMode::Data:							return TEXT("Data");
		case ELidarPointCloudColorationMode::DataWithClassificationAlpha:	return TEXT("DataWithClassAlpha");
		case ELidarPointCloudColorationMode::Elevation:						return TEXT("Elevation");
		case ELidarPointCloudColorationMode::Position:						return TEXT("Position");
		case ELidarPointCloudColorationMode::Classification:				return TEXT("Classification");
		default:															return TEXT("?");
		}
	}

	const TCHAR* OrientationName(ELidarPointCloudSpriteOrientation Orientation)
	{
		return Orientation == ELidarPointCloudSpriteOrientation::PreferFacingNormal
			? TEXT("PreferFacingNormal") : TEXT("PreferFacingCamera");
	}

	void CollectComponents(UWorld* World, TArray<ULidarPointCloudComponent*>& Out)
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

	/**
	 * Pushes the whole appearance block onto one component.
	 *
	 * The three calls at the end are all required and do different things: SetPointShape swaps the
	 * base material (opaque <-> masked), ApplyRenderingParameters pushes GapFillingStrength into the
	 * material instance -- MarkRenderStateDirty alone would leave gap filling silently inert -- and
	 * MarkRenderStateDirty rebuilds the proxy so the sizes and colour grading reach the renderer.
	 */
	void ApplyAppearance(ULidarPointCloudComponent* Component, const FLidarAppearance& Appearance)
	{
		Component->PointSize = Appearance.PointSize;
		Component->PointSizeBias = Appearance.PointSizeBias;
		Component->GapFillingStrength = Appearance.GapFillingStrength;
		Component->ColorSource = Appearance.Coloration;
		Component->ScalingMethod = Appearance.Scaling;
		Component->PointOrientation = Appearance.Orientation;
		Component->IntensityInfluence = Appearance.IntensityInfluence;
		Component->Saturation = FVector4(1.f, 1.f, 1.f, Appearance.Saturation);
		Component->Contrast = FVector4(1.f, 1.f, 1.f, Appearance.Contrast);

		Component->SetPointShape(Appearance.Shape);
		Component->ApplyRenderingParameters();
		Component->MarkRenderStateDirty();
	}

	/** CVars of the still-capture group. Value is what the still wants; the old value is saved to undo. */
	struct FStillCVar
	{
		const TCHAR* Name;
		const TCHAR* Value;
		const TCHAR* Why;
	};

	const FStillCVar StillCVars[] =
	{
		{ TEXT("r.EyeAdaptationQuality"),			TEXT("0"),			TEXT("lock exposure: auto-exposure makes two stills non-comparable") },
		{ TEXT("r.MotionBlurQuality"),				TEXT("0"),			TEXT("a still must not be smeared by the last camera move") },
		{ TEXT("r.Tonemapper.Sharpen"),				TEXT("0.5"),		TEXT("recovers the edge the upscale softens") },
		{ TEXT("r.Shadow.Virtual.Enable"),			TEXT("1"),			TEXT("contact shadows are what gives the CT surface depth") },
		{ TEXT("r.Lumen.DiffuseIndirect.Allow"),	TEXT("1"),			TEXT("GI is the frame-time bottleneck at runtime (SSA0) and free on a still") },
		{ TEXT("r.SkyLight.RealTimeReflectionCapture"), TEXT("1"),		TEXT("sky reflection: kills the flat look on the isosurface") },
		{ TEXT("r.LidarPointBudget"),				TEXT("120000000"),	TEXT("120 M measured non-binding (SSE): a still has no reason to thin the cloud") },
		{ TEXT("r.LidarIncrementalBudget"),			TEXT("0"),			TEXT("no incremental ramp -> the frame captured is the converged one") },
		{ TEXT("r.ViewDistanceScale"),				TEXT("10"),			TEXT("nothing distance-culled out of a figure") }
	};

	/** Old values, keyed by CVar name, captured on install so 'off' restores instead of guessing. */
	TMap<FString, FString> GSavedCVarValues;

	/**
	 * Set one CVar and remember what it was, using the same store as the still group so 'measure'
	 * restores it. Returns the line to put in the report -- a CVar written without a line saying so is
	 * how a preset becomes unreportable.
	 */
	FString SetSavedCVar(const TCHAR* Name, const TCHAR* Value, bool bEnable, const TCHAR* Why)
	{
		IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name);
		if (!CVar)
		{
			return FString::Printf(TEXT("  MISSING  %-42s (not registered in this build)\n"), Name);
		}

		if (bEnable)
		{
			GSavedCVarValues.Add(Name, CVar->GetString());
			CVar->Set(Value, ECVF_SetByConsole);
			return FString::Printf(TEXT("  %-42s = %-10s %s\n"), Name, Value, Why);
		}

		if (const FString* Saved = GSavedCVarValues.Find(Name))
		{
			CVar->Set(**Saved, ECVF_SetByConsole);
			return FString::Printf(TEXT("  %-42s = %-10s (restored)\n"), Name, **Saved);
		}
		return FString::Printf(TEXT("  %-42s left as is (never installed)\n"), Name);
	}

	// WHAT THE LOD ACTUALLY SELECTED THIS FRAME -- and why it has to be read out of the stats system.
	//
	// The numbers that decide whether the point budget is the binding constraint (points selected,
	// resident nodes, draw calls) are computed inside the plugin's LOD manager and written ONLY to
	// stat counters that are file-local to it: LidarPointCloudLODManager.cpp:30-32 and
	// Rendering/LidarPointCloudRendering.cpp:22 all use DECLARE_..._STAT without _EXTERN, and
	// FLidarPointCloudLODManager exposes no accessor. There is nothing to call. What IS reachable is
	// the copy the stats system publishes to the game thread for the HUD to draw -- the same values
	// the overlay shows, one frame behind.
	//
	// Reading it here is what turns a screenshot into a log line. The budget question ("does 200 M do
	// anything at street level?") has to be answered once per camera, per preset, per dataset; a number
	// transcribed by eye off an overlay at that rate is a number that will eventually be wrong, and it
	// cannot be re-checked afterwards because the overlay is gone.
	//
	// PRECONDITION, reported and never hidden: the group must be armed (`stat lidarpointcloud`).
	// Unarmed, the plugin emits no messages at all -- and the honest answer is then "not measured",
	// never 0. A silent zero here would read as "the engine selected no points".
	bool ReadLidarCounters(TMap<FName, int64>& Out)
	{
#if STATS
		const FGameThreadStatsData* Data = FLatestGameThreadStatsData::Get().Latest;
		if (!Data)
		{
			return false;
		}

		// Counters do not land in NameToStatMap (StatsCommand.cpp:1578 indexes FlatAggregate only), so
		// they are matched by short name inside the group's CountersAggregate.
		static const FName Wanted[] =
		{
			FName(TEXT("STAT_PointBudget")),		// effective budget, adaptive value included
			FName(TEXT("STAT_PointCount")),			// points selected for this frame ("Visible Points")
			FName(TEXT("STAT_LoadedNodes")),		// nodes held resident by streaming
			FName(TEXT("STAT_DrawCallCount"))		// draw calls issued by the point-cloud proxies
		};

		// THE TYPE IS NOT ASSUMED, IT IS BRANCHED ON. This loop used to require ST_int64 and silently
		// drop everything else, which is how a run of 3 Aug reported "counters not armed" while the
		// diagnostic printed the four wanted names as published: same container, same short names, and
		// the only difference between finding them and not was a type gate nobody could see fail. A
		// filter that rejects without saying so turns a wrong assumption into a missing measurement.
		for (const FActiveStatGroupInfo& Group : Data->ActiveStatGroups)
		{
			for (const FComplexStatMessage& Message : Group.CountersAggregate)
			{
				const FName Short = Message.GetShortName();
				for (const FName& Name : Wanted)
				{
					if (Short != Name)
					{
						continue;
					}

					// IncAve is the column the HUD prints for a per-frame accumulator
					// (StatsRender2.cpp:622), so this reads exactly what the overlay reads.
					switch (Message.NameAndInfo.GetField<EStatDataType>())
					{
					case EStatDataType::ST_int64:
						Out.Add(Short, Message.GetValue_int64(EComplexStatField::IncAve));
						break;
					case EStatDataType::ST_double:
						Out.Add(Short, (int64)Message.GetValue_double(EComplexStatField::IncAve));
						break;
					default:
						UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] counter '%s' is published with a data "
							"type this reader does not handle (%d) -- reported as not measured rather "
							"than as zero."), *Short.ToString(),
							(int32)Message.NameAndInfo.GetField<EStatDataType>());
						break;
					}
				}
			}
		}

		return Out.Num() > 0;
#else
		return false;
#endif
	}

	/**
	 * Why the counters are not readable, when they are not. Written because "not measured" is a symptom
	 * and there are four different causes behind it, each with a different fix -- and guessing between
	 * them from the outside is how an afternoon disappears.
	 */
	FString DescribeCounterAvailability()
	{
#if !STATS
		return TEXT("this build has STATS compiled out, so no stat counter exists to read at all");
#else
		const FGameThreadStatsData* Data = FLatestGameThreadStatsData::Get().Latest;
		if (!Data)
		{
			return TEXT("the stats system has published nothing to the game thread -- no stat group is "
						"armed in this session (`stat lidarpointcloud`)");
		}

		TArray<FString> Groups;
		for (const FName& Name : Data->GroupNames)
		{
			Groups.Add(Name.ToString());
		}

		int32 CounterCount = 0;
		TArray<FString> Sample;
		for (const FActiveStatGroupInfo& Group : Data->ActiveStatGroups)
		{
			CounterCount += Group.CountersAggregate.Num();
			for (const FComplexStatMessage& Message : Group.CountersAggregate)
			{
				// The TYPE travels with the name, because the run of 3 Aug printed four matching names
				// beside a "not among them" verdict and the type was the whole of the difference.
				if (Sample.Num() < 12)
				{
					Sample.Add(FString::Printf(TEXT("%s (type %d)"), *Message.GetShortName().ToString(),
						(int32)Message.NameAndInfo.GetField<EStatDataType>()));
				}
			}
		}

		return FString::Printf(
			TEXT("stats are live but the LiDAR counters are not among them. Armed groups: %s. "
				 "%d counter(s) published, e.g. %s. Expected: STAT_PointCount, STAT_PointBudget, "
				 "STAT_LoadedNodes, STAT_DrawCallCount"),
			Groups.Num() ? *FString::Join(Groups, TEXT(", ")) : TEXT("(none)"),
			CounterCount,
			Sample.Num() ? *FString::Join(Sample, TEXT(", ")) : TEXT("(none)"));
#endif
	}

	/** Grouped digits: these are seven- and eight-figure numbers and they get quoted in a table. */
	FString Grouped(int64 Value)
	{
		return FText::AsNumber(Value).ToString();
	}
}

int32 UVisualPresetLib::ApplyLidarPreset(UObject* WorldContextObject, EUnrealVisRenderPreset Preset)
{
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;

	TArray<ULidarPointCloudComponent*> Components;
	CollectComponents(World, Components);

	const FLidarAppearance& Appearance = Preset == EUnrealVisRenderPreset::Hero ? HeroAppearance : MeasureAppearance;
	for (ULidarPointCloudComponent* Component : Components)
	{
		ApplyAppearance(Component, Appearance);
	}

	UE_LOG(LogTemp, Log, TEXT("[UnrealVis] LiDAR preset '%s' applied to %d component(s)."),
		Preset == EUnrealVisRenderPreset::Hero ? TEXT("hero") : TEXT("measure"), Components.Num());

	return Components.Num();
}

FString UVisualPresetLib::DescribeLidarComponents(UObject* WorldContextObject)
{
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;

	TArray<ULidarPointCloudComponent*> Components;
	CollectComponents(World, Components);

	if (Components.Num() == 0)
	{
		return TEXT("no LiDAR point cloud component in this world");
	}

	FString Report;
	for (const ULidarPointCloudComponent* Component : Components)
	{
		const ULidarPointCloud* Cloud = Component->GetPointCloud();

		Report += FString::Printf(
			TEXT("%-22s size %.2f bias %.3f gap %.2f %s %s %s sat %.2f con %.2f | frustum %s maxdepth %d cull %.0f | points %lld/%lld\n"),
			*Component->GetOwner()->GetName(),
			Component->PointSize,
			Component->PointSizeBias,
			Component->GapFillingStrength,
			ShapeName(Component->GetPointShape()),
			ColorationName(Component->ColorSource),
			OrientationName(Component->PointOrientation),
			Component->Saturation.W,
			Component->Contrast.W,
			Component->bUseFrustumCulling ? TEXT("on") : TEXT("off"),
			Component->MaxDepth,
			Component->CachedMaxDrawDistance,
			Cloud ? Cloud->GetNumVisiblePoints() : 0,
			Cloud ? Cloud->GetNumPoints() : 0);
	}

	// Appearance alone does not say what the frame cost: the same splat settings select two million
	// points from one camera and thirty from another. The load block is printed with it so a figure
	// caption and its measurement never have to be assembled from two commands.
	Report += DescribeLidarLoad(WorldContextObject);

	return Report;
}

FString UVisualPresetLib::DescribeLidarLoad(UObject* WorldContextObject)
{
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;

	TArray<ULidarPointCloudComponent*> Components;
	CollectComponents(World, Components);

	if (Components.Num() == 0)
	{
		return TEXT("no LiDAR point cloud component in this world\n");
	}

	// One cloud can be referenced by several components; counting it once per component would inflate
	// the asset totals and make the selected/total ratio meaningless.
	TSet<const ULidarPointCloud*> Clouds;
	for (const ULidarPointCloudComponent* Component : Components)
	{
		if (const ULidarPointCloud* Cloud = Component->GetPointCloud())
		{
			Clouds.Add(Cloud);
		}
	}

	int64 TotalPoints = 0;
	int64 NotHidden = 0;
	int32 NodesTotal = 0;
	int32 NodesResident = 0;
	int32 MaxLODs = 0;
	int32 DataMB = 0;
	float Spacing = 0.f;
	for (const ULidarPointCloud* Cloud : Clouds)
	{
		TotalPoints += Cloud->GetNumPoints();
		NotHidden += Cloud->GetNumVisiblePoints();
		NodesTotal += Cloud->GetNumNodes();
		NodesResident += Cloud->Octree.GetNumNodesInUse();
		MaxLODs = FMath::Max(MaxLODs, Cloud->GetNumLODs());
		DataMB += Cloud->GetDataSize();
		Spacing = FMath::Max(Spacing, Cloud->GetEstimatedPointSpacing());
	}

	FString Report = TEXT("  --- load ---\n");
	Report += FString::Printf(
		TEXT("  asset      %s points, %s not hidden | %d nodes (%d resident), %d LODs, spacing %.1f uu, %d MB in memory\n"),
		*Grouped(TotalPoints), *Grouped(NotHidden), NodesTotal, NodesResident, MaxLODs, Spacing, DataMB);

	const IConsoleVariable* BudgetVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.LidarPointBudget"));
	const int32 DeclaredBudget = BudgetVar ? BudgetVar->GetInt() : -1;
	Report += DeclaredBudget > 0
		? FString::Printf(TEXT("  budget     r.LidarPointBudget %s (fixed)\n"), *Grouped(DeclaredBudget))
		: FString::Printf(TEXT("  budget     r.LidarPointBudget %d -- adaptive: the engine resizes it to hold the frame rate,\n")
						  TEXT("             so it is an OUTCOME of the frame, not a setting, and cannot be quoted as one\n"),
						  DeclaredBudget);

	TMap<FName, int64> Counters;
	if (!ReadLidarCounters(Counters))
	{
		// Stated as a missing measurement, not as zero -- and with the reason, because "not measured" has
		// four possible causes and they do not share a fix. See ReadLidarCounters.
		Report += FString::Printf(TEXT("  selection  NOT MEASURED -- %s.\n")
			TEXT("             unrealvis.LidarCounters arms them, reads them and disarms them again.\n"),
			*DescribeCounterAvailability());
		return Report;
	}

	const int64 Selected = Counters.FindRef(FName(TEXT("STAT_PointCount")));
	const int64 Effective = Counters.FindRef(FName(TEXT("STAT_PointBudget")));
	const int64 LoadedNodes = Counters.FindRef(FName(TEXT("STAT_LoadedNodes")));
	const int64 DrawCalls = Counters.FindRef(FName(TEXT("STAT_DrawCallCount")));

	Report += FString::Printf(TEXT("  selected   %s points of %s in the asset (%.1f %%) | %s draw calls, %s nodes streamed\n"),
		*Grouped(Selected), *Grouped(TotalPoints),
		TotalPoints > 0 ? 100.0 * (double)Selected / (double)TotalPoints : 0.0,
		*Grouped(DrawCalls), *Grouped(LoadedNodes));

	// THE VERDICT LINE. It is the whole reason this function exists: the point budget is the first
	// lever anyone reaches for on a point cloud, and on a view that never fills it, raising it is not
	// an optimization -- it is a no-op that will still show up in a table as if it were one. The ratio
	// says which of the two situations the measurement is in, in the log, at the moment of measuring.
	if (Effective > 0)
	{
		const double Fill = (double)Selected / (double)Effective;
		const TCHAR* Verdict =
			Fill >= 0.98 ? TEXT("SATURATED: the LOD wanted more points than it was allowed -- the budget IS the constraint")
			: Fill >= 0.5 ? TEXT("near saturation -- the budget starts to bite")
			: TEXT("NOT BINDING: everything the LOD asked for fitted; the limit is screen size / frustum, not the budget");

		Report += FString::Printf(TEXT("  budget use %s of %s effective (%.1f %%) -- %s\n"),
			*Grouped(Selected), *Grouped(Effective), 100.0 * Fill, Verdict);
	}

	return Report;
}

FString UVisualPresetLib::DescribeLidarNormalsCoverage(UObject* WorldContextObject)
{
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;

	TArray<ULidarPointCloudComponent*> Components;
	CollectComponents(World, Components);
	if (Components.Num() == 0)
	{
		return TEXT("no LiDAR point cloud component in this world\n");
	}

	ULidarPointCloud* Cloud = Components[0]->GetPointCloud();
	if (!Cloud)
	{
		return TEXT("the component carries no point cloud asset\n");
	}

	// Unloaded nodes hold no points to inspect, so a partial scan would report a partial bake as a
	// partial bake -- indistinguishable from a bake that really did miss part of the cloud.
	Cloud->LoadAllNodes();

	// Thread-safe because the octree's traversal makes no promise about which thread runs the action,
	// and a torn count here would be a wrong answer in a command whose only job is to be trusted.
	FThreadSafeCounter64 Total, Baked;
	Cloud->ExecuteActionOnAllPoints([&Total, &Baked](FLidarPointCloudPoint* Point)
	{
		Total.Increment();
		// 127/127/127 is the RESET value (LidarPointCloudShared.h:41,56): a normal that was never
		// written, not a normal that happens to point that way.
		if (Point->Normal.IsValid())
		{
			Baked.Increment();
		}
	}, /*bVisibleOnly=*/false);

	const int64 TotalPoints = Total.GetValue();
	const int64 BakedPoints = Baked.GetValue();
	const double Pct = TotalPoints > 0 ? 100.0 * (double)BakedPoints / (double)TotalPoints : 0.0;

	FString Report = FString::Printf(TEXT("[UnrealVis] normals: %s of %s points carry a baked normal (%.1f %%).\n"),
		*Grouped(BakedPoints), *Grouped(TotalPoints), Pct);

	// WHY THIS COMMAND EXISTS AT ALL. PreferFacingNormal on a cloud with no normals falls back to
	// camera-facing, so "the bake was lost" and "the bake changes nothing visible" produce the SAME
	// image. Without a downstream check the two are indistinguishable -- which is precisely the failure
	// that turned an impeccable gap-filling sweep into eight photographs of one configuration (§A9).
	if (Pct < 1.0)
	{
		Report += TEXT("  NOT BAKED. The sprites will silently fall back to camera-facing, so a figure taken\n")
				  TEXT("  now is a figure without normals that looks like one with them. Run unrealvis.LidarNormals\n")
				  TEXT("  from PIE (never Standalone -- that is a separate process and the asset cannot be saved),\n")
				  TEXT("  then save the cloud asset in the editor.\n");
	}
	else if (Pct < 99.0)
	{
		Report += TEXT("  PARTIAL. Part of the cloud was not covered -- report the fraction rather than calling\n")
				  TEXT("  the cloud 'normal-lit', and re-bake with every node loaded before publishing a figure.\n");
	}
	else
	{
		Report += TEXT("  Baked. unrealvis.Preset hero orients the sprites to the surface; 'measure' keeps them\n")
				  TEXT("  camera-facing, which is the configuration §C-§L were measured in.\n");
	}

	return Report;
}

FString UVisualPresetLib::DescribeLidarSpacing(UObject* WorldContextObject)
{
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;

	TArray<ULidarPointCloudComponent*> Components;
	CollectComponents(World, Components);
	if (Components.Num() == 0)
	{
		return TEXT("no LiDAR point cloud component in this world\n");
	}

	// Spacing is a property of the acquisition; take the coarsest of the loaded clouds, because it is the
	// one that decides where the discs start showing.
	float SpacingUU = 0.f;
	for (const ULidarPointCloudComponent* Component : Components)
	{
		if (const ULidarPointCloud* Cloud = Component->GetPointCloud())
		{
			SpacingUU = FMath::Max(SpacingUU,
				Cloud->GetEstimatedPointSpacing() * Component->GetComponentScale().GetMax());
		}
	}
	if (SpacingUU <= KINDA_SMALL_NUMBER)
	{
		return TEXT("the cloud reports no estimated point spacing -- nothing to project\n");
	}

	float FovDegrees = 90.f;
	if (const APlayerController* Controller = World->GetFirstPlayerController())
	{
		if (Controller->PlayerCameraManager)
		{
			FovDegrees = Controller->PlayerCameraManager->GetFOVAngle();
		}
	}

	FVector2D Viewport(1920.f, 1080.f);
	if (GEngine->GameViewport)
	{
		GEngine->GameViewport->GetViewportSize(Viewport);
	}

	// One sample spacing, projected. UE's FOV is horizontal, so the horizontal resolution is the one that
	// converts it: pixels = spacing * width / (2 * distance * tan(fov/2)).
	const float TanHalfFov = FMath::Tan(FMath::DegreesToRadians(FovDegrees * 0.5f));
	auto PixelsAt = [&](float DistanceUU) { return SpacingUU * Viewport.X / (2.f * DistanceUU * TanHalfFov); };
	auto DistanceFor = [&](float Pixels) { return SpacingUU * Viewport.X / (2.f * Pixels * TanHalfFov); };

	FString Report = TEXT("  --- sample spacing, projected ---\n");
	Report += FString::Printf(TEXT("  spacing    %.1f uu (%.2f m if 1 uu = 1 cm), estimated by the octree\n"),
		SpacingUU, SpacingUU * 0.01f);
	Report += FString::Printf(TEXT("  view       %.0f deg horizontal, %.0f x %.0f px\n"),
		FovDegrees, Viewport.X, Viewport.Y);

	// WHAT POINT SIZE ACTUALLY IS, because it is the reason the street view reads as balloons and no
	// amount of tuning it will help. In the vertex factory the sprite's half-extent is
	// SpriteSizeMultiplier * RootCellSize / 2^VirtualDepth (LidarPointCloudVertexFactory.ush:267,274):
	// PointSize is a MULTIPLIER OF THE LOCAL SAMPLE SPACING at the LOD being served, not a pixel size.
	// 1.0 means one splat covers exactly one sample. So a splat can never be "too big" in absolute terms
	// -- it is too big only when one sample already covers many pixels, which is a statement about how
	// close the camera is to the surface, not about the setting.
	Report += TEXT("  size       PointSize multiplies the LOCAL sample spacing (vertex factory: sprite\n")
			  TEXT("             half-extent = PointSize * cell size at the served LOD). 1.0 = one splat\n")
			  TEXT("             covers exactly one sample. The discs are the data, magnified by proximity.\n");

	Report += TEXT("\n  distance -> one sample covers\n");
	const float Probes[] = { 500.f, 1000.f, 2500.f, 5000.f, 10000.f, 25000.f };
	for (float Distance : Probes)
	{
		Report += FString::Printf(TEXT("    %6.0f uu (%5.0f m)   %6.2f px\n"),
			Distance, Distance * 0.01f, PixelsAt(Distance));
	}

	// THE NUMBER A CAMERA IS PLACED WITH. Below roughly two pixels per sample the splats stop being
	// resolvable as discs and the cloud reads as surface; above it, the viewer sees the sampling lattice
	// -- which is honest but is not what a presentation figure is for.
	Report += FString::Printf(
		TEXT("\n  hero pose  keep the NEAREST surface at least %.0f uu (%.0f m) from the camera and one\n")
		TEXT("             sample stays under 2 px, so the surface closes without the splats reading as\n")
		TEXT("             discs. Under %.0f m the lattice becomes visible; that is the street view.\n"),
		DistanceFor(2.f), DistanceFor(2.f) * 0.01f, DistanceFor(4.f) * 0.01f);

	return Report;
}

bool UVisualPresetLib::GetLidarSelection(UObject* WorldContextObject, int64& OutSelectedPoints,
	int64& OutEffectiveBudget, int64& OutDrawCalls, int64& OutLoadedNodes)
{
	OutSelectedPoints = OutEffectiveBudget = OutDrawCalls = OutLoadedNodes = 0;

	TMap<FName, int64> Counters;
	if (!ReadLidarCounters(Counters))
	{
		return false;
	}

	OutSelectedPoints = Counters.FindRef(FName(TEXT("STAT_PointCount")));
	OutEffectiveBudget = Counters.FindRef(FName(TEXT("STAT_PointBudget")));
	OutDrawCalls = Counters.FindRef(FName(TEXT("STAT_DrawCallCount")));
	OutLoadedNodes = Counters.FindRef(FName(TEXT("STAT_LoadedNodes")));
	return true;
}

bool UVisualPresetLib::ArmLidarCounters(UObject* WorldContextObject)
{
	TMap<FName, int64> Counters;
	if (ReadLidarCounters(Counters))
	{
		return false;	// already armed by someone else; not ours to switch off
	}

	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	if (!World || !GEngine)
	{
		return false;
	}

	GEngine->Exec(World, TEXT("stat lidarpointcloud"));
	return true;
}

void UVisualPresetLib::DisarmLidarCounters(UObject* WorldContextObject)
{
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	if (World && GEngine)
	{
		GEngine->Exec(World, TEXT("stat lidarpointcloud"));
	}
}

bool UVisualPresetLib::SetLidarLever(UObject* WorldContextObject, FName Lever, float Value)
{
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;

	TArray<ULidarPointCloudComponent*> Components;
	CollectComponents(World, Components);
	if (Components.Num() == 0)
	{
		return false;
	}

	const FString Name = Lever.ToString().ToLower();
	bool bKnown = true;

	for (ULidarPointCloudComponent* Component : Components)
	{
		if (Name == TEXT("pointsize"))			{ Component->PointSize = FMath::Max(0.f, Value); }
		else if (Name == TEXT("bias"))			{ Component->PointSizeBias = FMath::Clamp(Value, 0.f, 0.15f); }
		else if (Name == TEXT("gapfill"))		{ Component->GapFillingStrength = FMath::Max(0.f, Value); }
		else if (Name == TEXT("shape"))			{ Component->SetPointShape(Value > 0.f ? ELidarPointCloudSpriteShape::Circle : ELidarPointCloudSpriteShape::Square); }
		else if (Name == TEXT("coloration"))	{ Component->ColorSource = (ELidarPointCloudColorationMode)FMath::Clamp((int32)Value, 0, 5); }
		else if (Name == TEXT("orientation"))	{ Component->PointOrientation = Value > 0.f ? ELidarPointCloudSpriteOrientation::PreferFacingNormal : ELidarPointCloudSpriteOrientation::PreferFacingCamera; }
		else if (Name == TEXT("scaling"))		{ Component->ScalingMethod = (ELidarPointCloudScalingMethod)FMath::Clamp((int32)Value, 0, 2); }
		else if (Name == TEXT("saturation"))	{ Component->Saturation = FVector4(1.f, 1.f, 1.f, Value); }
		else if (Name == TEXT("contrast"))		{ Component->Contrast = FVector4(1.f, 1.f, 1.f, Value); }
		else if (Name == TEXT("gamma"))			{ Component->Gamma = FVector4(1.f, 1.f, 1.f, Value); }
		else if (Name == TEXT("gain"))			{ Component->Gain = FVector4(1.f, 1.f, 1.f, Value); }
		else if (Name == TEXT("intensity"))		{ Component->IntensityInfluence = FMath::Clamp(Value, 0.f, 1.f); }
		else if (Name == TEXT("castshadow"))	{ Component->SetCastShadow(Value > 0.f); }
		else									{ bKnown = false; break; }

		Component->ApplyRenderingParameters();
		Component->MarkRenderStateDirty();
	}

	if (!bKnown)
	{
		UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] unknown LiDAR lever '%s'. Known: pointsize bias gapfill shape ")
			TEXT("coloration orientation scaling saturation contrast gamma gain intensity castshadow"), *Lever.ToString());
		return false;
	}

	UE_LOG(LogTemp, Log, TEXT("[UnrealVis] LiDAR lever %s = %.4f on %d component(s)."), *Name, Value, Components.Num());
	return true;
}

FString UVisualPresetLib::ApplyStillCVars(bool bEnable, int32 ScreenPercentage)
{
	FString Report;

	auto Handle = [&Report, bEnable](const TCHAR* CVarName, const TCHAR* DesiredValue, const TCHAR* Why)
	{
		IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(CVarName);
		if (!CVar)
		{
			// Reported rather than skipped: a still-preset that silently misses half its CVars is
			// exactly the failure mode of Implementation_Protocol SS3.5.
			Report += FString::Printf(TEXT("  MISSING  %-42s (not registered in this build)\n"), CVarName);
			return;
		}

		if (bEnable)
		{
			GSavedCVarValues.Add(CVarName, CVar->GetString());
			CVar->Set(DesiredValue, ECVF_SetByConsole);
			Report += FString::Printf(TEXT("  %-42s = %-10s  %s\n"), CVarName, DesiredValue, Why);
		}
		else if (const FString* Saved = GSavedCVarValues.Find(CVarName))
		{
			CVar->Set(**Saved, ECVF_SetByConsole);
			Report += FString::Printf(TEXT("  %-42s = %-10s  (restored)\n"), CVarName, **Saved);
		}
		else
		{
			Report += FString::Printf(TEXT("  %-42s left as is (never installed)\n"), CVarName);
		}
	};

	// Supersampling is separate because the still preset takes it as an argument: r.ScreenPercentage
	// MULTIPLIES with HighResShot's own factor, so 150 + HighResShot 2 is already 3x linear resolution.
	Handle(TEXT("r.ScreenPercentage"), *FString::FromInt(FMath::Clamp(ScreenPercentage, 25, 400)),
		TEXT("supersampling; multiplies with the HighResShot factor"));

	for (const FStillCVar& Entry : StillCVars)
	{
		Handle(Entry.Name, Entry.Value, Entry.Why);
	}

	Report = FString::Printf(TEXT("[UnrealVis] still preset %s\n"), bEnable ? TEXT("ON") : TEXT("OFF")) + Report;
	UE_LOG(LogTemp, Log, TEXT("%s"), *Report);
	return Report;
}

bool UVisualPresetLib::BakeLidarNormals(UObject* WorldContextObject)
{
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;

	TArray<ULidarPointCloudComponent*> Components;
	CollectComponents(World, Components);
	if (Components.Num() == 0)
	{
		UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] BakeLidarNormals: no LiDAR component in this world."));
		return false;
	}

	ULidarPointCloud* Cloud = Components[0]->GetPointCloud();
	if (!Cloud)
	{
		return false;
	}

	// Points in unloaded octree nodes are not reachable by the normals pass, so the bake would
	// silently cover only the resident part of the cloud -- the same failure ApplyBand guards against.
	Cloud->LoadAllNodes();

	const double StartSeconds = FPlatformTime::Seconds();
	const int64 NumPoints = Cloud->GetNumPoints();

	UE_LOG(LogTemp, Log, TEXT("[UnrealVis] baking normals for %lld points... (minutes, asynchronous)"), NumPoints);

	TArray<TWeakObjectPtr<ULidarPointCloudComponent>> WeakComponents;
	for (ULidarPointCloudComponent* Component : Components)
	{
		WeakComponents.Add(Component);
	}

	Cloud->CalculateNormals(nullptr, [StartSeconds, NumPoints, WeakComponents]()
	{
		// Orientation is only switched on completion: PreferFacingNormal before the bake would read
		// zero normals and fall back to camera-facing, which looks identical to "the bake failed".
		for (const TWeakObjectPtr<ULidarPointCloudComponent>& Weak : WeakComponents)
		{
			if (ULidarPointCloudComponent* Component = Weak.Get())
			{
				Component->PointOrientation = ELidarPointCloudSpriteOrientation::PreferFacingNormal;
				Component->MarkRenderStateDirty();
			}
		}

		UE_LOG(LogTemp, Log, TEXT("[UnrealVis] normals baked for %lld points in %.1f s; sprites now PreferFacingNormal. ")
			TEXT("SAVE THE CLOUD ASSET in the editor or the bake is lost on exit."),
			NumPoints, FPlatformTime::Seconds() - StartSeconds);
	});

	return true;
}

// ---------------------------------------------------------------------------------------------
// AMBIENT OCCLUSION. The largest visual return on the molecular regime, and the one place where the
// cheap configuration and the good-looking one turn out to be the same configuration.
// ---------------------------------------------------------------------------------------------

namespace
{
	/**
	 * ONE snapshot of the post-process, shared by every hero lever that writes into it (AO, exposure).
	 *
	 * Deliberately not one snapshot per lever: two snapshots of the same struct restore in whatever order
	 * the callers happen to run, and the second restore would reinstate the state the first had already
	 * undone -- so switching AO off could silently bring a locked exposure back. One snapshot means
	 * 'measure' returns the post-process to exactly what it was before the preset, whichever lever asks.
	 */
	bool GHasSavedPP = false;
	FPostProcessSettings GSavedPP;

	void SnapshotPostProcess(const FPostProcessSettings& PP)
	{
		if (!GHasSavedPP)
		{
			GSavedPP = PP;
			GHasSavedPP = true;
		}
	}

	/** @return true if something was actually restored. */
	bool RestorePostProcess(FPostProcessSettings& PP)
	{
		if (!GHasSavedPP)
		{
			return false;
		}
		PP = GSavedPP;
		GHasSavedPP = false;
		return true;
	}

	/**
	 * Where to write post-process settings. An unbound PostProcessVolume wins because it survives the
	 * camera moving; the pawn's camera component is the fallback because it is a COMPONENT and
	 * therefore persistent -- writing to APlayerCameraManager would be overwritten on the next tick,
	 * the same trap that made SetFOV useless (Implementation_Protocol SS3.4).
	 */
	FPostProcessSettings* FindPostProcessTarget(UWorld* World, FString& OutWhere)
	{
		if (!World)
		{
			OutWhere = TEXT("no world");
			return nullptr;
		}

		APostProcessVolume* Bounded = nullptr;
		for (TActorIterator<APostProcessVolume> It(World); It; ++It)
		{
			if (It->bUnbound)
			{
				OutWhere = FString::Printf(TEXT("unbound PostProcessVolume '%s'"), *It->GetName());
				return &It->Settings;
			}
			if (!Bounded) { Bounded = *It; }
		}
		if (Bounded)
		{
			OutWhere = FString::Printf(TEXT("bounded PostProcessVolume '%s' (only applies inside it)"), *Bounded->GetName());
			return &Bounded->Settings;
		}

		if (APlayerController* PC = World->GetFirstPlayerController())
		{
			if (APawn* Pawn = PC->GetPawn())
			{
				if (UCameraComponent* Cam = Pawn->FindComponentByClass<UCameraComponent>())
				{
					OutWhere = FString::Printf(TEXT("camera component on '%s'"), *Pawn->GetName());
					return &Cam->PostProcessSettings;
				}
			}
		}

		OutWhere = TEXT("no PostProcessVolume and no camera component");
		return nullptr;
	}
}

FString UVisualPresetLib::ApplyAmbientOcclusion(UObject* WorldContextObject, bool bEnable,
	float Intensity, float RadiusUU)
{
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;

	FString Where;
	FPostProcessSettings* PP = FindPostProcessTarget(World, Where);
	if (!PP)
	{
		const FString Fail = FString::Printf(TEXT("[UnrealVis] AO: nowhere to write post-process settings (%s)"), *Where);
		UE_LOG(LogTemp, Warning, TEXT("%s"), *Fail);
		return Fail;
	}

	if (!bEnable)
	{
		return RestorePostProcess(*PP)
			? FString::Printf(TEXT("[UnrealVis] AO OFF -- post-process restored on %s\n"), *Where)
			: FString(TEXT("[UnrealVis] AO OFF -- the post-process snapshot was already restored by another lever in this preset\n"));
	}

	SnapshotPostProcess(*PP);

	// Derive the radius from the molecule's own measured scale when the caller did not pick one.
	// Contact shading has to resolve features the size of an atom; a radius guessed in world units is
	// what makes AO read as dirt instead of as geometry, and the scale is already MEASURED so there is
	// no reason to guess it.
	FString RadiusWhy;
	if (RadiusUU <= 0.f)
	{
		float UuPerAngstrom = 0.f;
		for (TActorIterator<AActor> It(World); It && UuPerAngstrom <= 0.f; ++It)
		{
			if (UAtomInstancer* Instancer = It->FindComponentByClass<UAtomInstancer>())
			{
				UuPerAngstrom = Instancer->GetUuPerAngstrom();
			}
		}
		if (UuPerAngstrom > 0.f)
		{
			// ~2 carbon van der Waals radii: large enough to darken the crevices between subunits,
			// small enough not to flatten the surface into a uniform wash.
			RadiusUU = 2.f * 1.70f * UuPerAngstrom;
			RadiusWhy = FString::Printf(TEXT("radius from the MEASURED molecular scale (%.4f uu/A)"), UuPerAngstrom);
		}
		else
		{
			RadiusUU = 200.f;
			RadiusWhy = TEXT("radius is a DEFAULT, not derived: no molecule with a measured scale in this world");
		}
	}
	else
	{
		RadiusWhy = TEXT("radius supplied by the caller");
	}

	PP->bOverride_AmbientOcclusionIntensity = true;
	PP->AmbientOcclusionIntensity = FMath::Clamp(Intensity, 0.f, 1.f);
	PP->bOverride_AmbientOcclusionRadius = true;
	PP->AmbientOcclusionRadius = RadiusUU;
	PP->bOverride_AmbientOcclusionRadiusInWS = true;
	PP->AmbientOcclusionRadiusInWS = true;          // world-space radius: independent of how far the camera sits
	PP->bOverride_AmbientOcclusionQuality = true;
	PP->AmbientOcclusionQuality = 100.f;
	PP->bOverride_AmbientOcclusionPower = true;
	PP->AmbientOcclusionPower = 2.f;
	PP->bOverride_AmbientOcclusionBias = true;
	PP->AmbientOcclusionBias = 3.f;                 // against self-occlusion acne on the impostor billboards

	FString Report = FString::Printf(
		TEXT("[UnrealVis] AO ON on %s | intensity %.2f | radius %.1f uu (%s) | quality 100 | power 2.0\n"),
		*Where, PP->AmbientOcclusionIntensity, RadiusUU, *RadiusWhy);

	// The constraint that decides whether any of the above actually runs. Lumen supplies its own
	// occlusion through screen traces and the SSAO pass is skipped while it owns dynamic GI, so
	// installing these settings under Lumen would look like a no-op with no explanation. Report it
	// instead of silently producing nothing -- and note that on the molecular regime the fix is free,
	// because Lumen is already the lever being switched off there (14.6x, base pass 0.15 ms).
	if (IConsoleVariable* GiMethod = IConsoleManager::Get().FindConsoleVariable(TEXT("r.DynamicGlobalIlluminationMethod")))
	{
		const int32 Method = GiMethod->GetInt();
		Report += (Method == 1)
			? TEXT("  WARNING: r.DynamicGlobalIlluminationMethod = 1 (Lumen) -- Lumen owns occlusion and the SSAO pass does NOT run. Set it to 0 (or unrealvis.LumenGI 0) for these settings to have any effect.\n")
			: FString::Printf(TEXT("  r.DynamicGlobalIlluminationMethod = %d -- SSAO pass is active.\n"), Method);
	}
	else
	{
		Report += TEXT("  MISSING r.DynamicGlobalIlluminationMethod -- cannot confirm the SSAO pass runs.\n");
	}

	UE_LOG(LogTemp, Display, TEXT("%s"), *Report);
	return Report;
}

FString UVisualPresetLib::LockExposure(UObject* WorldContextObject, bool bEnable, float Ev100)
{
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;

	FString Where;
	FPostProcessSettings* PP = FindPostProcessTarget(World, Where);
	if (!PP)
	{
		return FString::Printf(TEXT("  exposure: nowhere to write post-process settings (%s)\n"), *Where);
	}

	if (!bEnable)
	{
		return RestorePostProcess(*PP)
			? FString::Printf(TEXT("  exposure: post-process restored on %s\n"), *Where)
			: FString(TEXT("  exposure: the post-process snapshot was already restored by another lever in this preset\n"));
	}

	SnapshotPostProcess(*PP);

	PP->bOverride_AutoExposureMethod = true;
	PP->AutoExposureMethod = EAutoExposureMethod::AEM_Manual;
	// Manual mode still runs through the min/max brightness clamp, so both ends have to be pinned or
	// the "manual" exposure is quietly re-graded by the ones the level shipped with.
	PP->bOverride_AutoExposureBias = true;
	PP->AutoExposureBias = Ev100;
	PP->bOverride_AutoExposureMinBrightness = true;
	PP->AutoExposureMinBrightness = 1.f;
	PP->bOverride_AutoExposureMaxBrightness = true;
	PP->AutoExposureMaxBrightness = 1.f;
	PP->bOverride_AutoExposureSpeedUp = true;
	PP->AutoExposureSpeedUp = 100.f;      // no visible ramp if anything does re-trigger adaptation
	PP->bOverride_AutoExposureSpeedDown = true;
	PP->AutoExposureSpeedDown = 100.f;

	// The scale is spelled out because it is not the one a reader assumes. AutoExposureBias is in EV
	// STOPS, logarithmic: -1 halves the light, +1 doubles it, and 0 is neutral. Walking a value down
	// from 0.15 to 0.06 to darken a blown highlight moves the image by a twelfth of a stop and changes
	// nothing visible -- which reads exactly like a lever that is not connected (3 Aug, CT specimen).
	return FString::Printf(
		TEXT("  exposure: LOCKED on %s (manual, bias %+.2f EV, min=max brightness 1.0) -- two stills of this dataset are now comparable\n")
		TEXT("            EV is logarithmic: %+.2f is %.2fx the neutral exposure. To darken, go NEGATIVE (-2 = a quarter of the light).\n"),
		*Where, Ev100, Ev100, FMath::Pow(2.f, Ev100));
}

// ---------------------------------------------------------------------------------------------
// STUDIO BACKDROP. An object shot and a landscape shot want opposite atmospheres, and the micro-CT
// specimen was captured with the landscape one: fog + sky atmosphere washed a viridis surface into
// flat lavender, which removes exactly the contrast the defect band exists to produce. Fog models
// distance haze; a specimen photographed as an object has no distance to haze.
//
// The point cloud is the opposite case -- an AHN tile IS a landscape and its sky is part of the
// subject -- so ApplyPreset never routes this there.
// ---------------------------------------------------------------------------------------------

namespace
{
	/**
	 * Components this call switched off, so 'measure' restores those and only those.
	 *
	 * Function-local static, not file-scope: a file-scope container is built at static-init, which a
	 * Live Coding patch does not re-run, and the list would come back empty --
	 * the fog would then stay hidden with nothing left that knows it was us who hid it.
	 */
	TArray<TWeakObjectPtr<USceneComponent>>& HiddenBackdrop()
	{
		static TArray<TWeakObjectPtr<USceneComponent>> Hidden;
		return Hidden;
	}

	/** Everything that renders atmosphere in this world, in one list. */
	void CollectAtmosphere(UWorld* World, TArray<USceneComponent*>& Out)
	{
		if (!World)
		{
			return;
		}

		for (TActorIterator<AActor> It(World); It; ++It)
		{
			TArray<UExponentialHeightFogComponent*> Fogs;
			It->GetComponents<UExponentialHeightFogComponent>(Fogs);
			Out.Append(Fogs);

			TArray<USkyAtmosphereComponent*> Skies;
			It->GetComponents<USkyAtmosphereComponent>(Skies);
			Out.Append(Skies);

			TArray<UVolumetricCloudComponent*> Clouds;
			It->GetComponents<UVolumetricCloudComponent>(Clouds);
			Out.Append(Clouds);
		}
	}
}

FString UVisualPresetLib::SetStudioBackdrop(UObject* WorldContextObject, bool bStudio)
{
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;

	TArray<TWeakObjectPtr<USceneComponent>>& Hidden = HiddenBackdrop();

	if (!bStudio)
	{
		int32 Restored = 0;
		for (const TWeakObjectPtr<USceneComponent>& Weak : Hidden)
		{
			if (USceneComponent* Component = Weak.Get())
			{
				Component->SetVisibility(true, /*bPropagateToChildren=*/false);
				Component->MarkRenderStateDirty();
				++Restored;
			}
		}
		Hidden.Reset();
		return FString::Printf(TEXT("  backdrop: atmosphere restored on %d component(s)\n"), Restored);
	}

	TArray<USceneComponent*> Atmosphere;
	CollectAtmosphere(World, Atmosphere);

	if (Atmosphere.Num() == 0)
	{
		// Worth a line: a black background is what a level with no atmosphere and no SkyLight looks
		// like, and "the studio switch did nothing" and "there was nothing to switch" are different facts.
		return TEXT("  backdrop: no fog, sky atmosphere or cloud component in this level -- nothing to suppress\n");
	}

	FString Out;
	int32 Suppressed = 0;
	for (USceneComponent* Component : Atmosphere)
	{
		if (!Component->IsVisible())
		{
			// Already off: leave it alone AND do not record it, or 'measure' would switch on something
			// the level author had deliberately switched off.
			continue;
		}
		Component->SetVisibility(false, /*bPropagateToChildren=*/false);
		Component->MarkRenderStateDirty();
		Hidden.Add(Component);
		++Suppressed;
		Out += FString::Printf(TEXT("      off: %s on %s\n"),
			*Component->GetClass()->GetName(),
			Component->GetOwner() ? *Component->GetOwner()->GetName() : TEXT("<no owner>"));
	}

	return FString::Printf(TEXT("  backdrop: STUDIO -- %d of %d atmosphere component(s) suppressed for an object shot\n"),
		Suppressed, Atmosphere.Num()) + Out;
}

// ---------------------------------------------------------------------------------------------
// THE FIGURE / MEASUREMENT PAIR. Protocol §3.9: the stat overlay covers the image, so the picture
// and the numbers cannot be the same capture -- and taken as two manual actions they drift, because
// nothing holds the camera still between them. Scheduling the second from the first makes the pair
// identical by construction, which is the only version of this rule that survives a tired operator.
// ---------------------------------------------------------------------------------------------

FString UVisualPresetLib::CaptureFigurePair(UObject* WorldContextObject, const FString& Label)
{
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	if (!World)
	{
		return TEXT("[UnrealVis] Shot: no world.\n");
	}

	const FString Safe = Label.IsEmpty() ? TEXT("capture") : Label;
	const FString Dir = FPaths::ProjectSavedDir() / TEXT("Screenshots") / TEXT("UnrealVis");
	const FString Clean = FPaths::ConvertRelativePathToFull(Dir / (Safe + TEXT("_NO-OVERLAY.png")));
	const FString Stats = FPaths::ConvertRelativePathToFull(Dir / (Safe + TEXT("_STATS.png")));

	// Reported, not assumed: r.ScreenPercentage multiplies the window, and a pixel count is
	// uninterpretable without it (the same mistake MolDiag made on 29 Jul).
	FVector2D Window(0.f, 0.f);
	if (GEngine->GameViewport)
	{
		GEngine->GameViewport->GetViewportSize(Window);
	}
	float ScreenPct = 100.f;
	if (IConsoleVariable* Sp = IConsoleManager::Get().FindConsoleVariable(TEXT("r.ScreenPercentage")))
	{
		ScreenPct = FMath::Max(1.f, Sp->GetFloat());
	}

	// Clean first: the overlay is what the operator is looking at, so leaving it on screen at the end
	// makes it obvious that the pair completed.
	FScreenshotRequest::RequestScreenshot(Clean, /*bShowUI=*/false, /*bAddFilenameSuffix=*/false);

	// Deferred rather than issued back-to-back: a screenshot request is serviced at the end of the
	// frame, and two requests in one frame means the second replaces the first instead of following it.
	// Static handle so a second invocation cannot leave an orphan timer running.
	static FTimerHandle PairHandle;
	World->GetTimerManager().ClearTimer(PairHandle);
	World->GetTimerManager().SetTimer(PairHandle, FTimerDelegate::CreateLambda([Stats]()
	{
		FScreenshotRequest::RequestScreenshot(Stats, /*bShowUI=*/true, /*bAddFilenameSuffix=*/false);
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis] Shot: overlay version written to %s"), *Stats);
	}), 0.4f, /*bLoop=*/false);

	const FString Report = FString::Printf(
		TEXT("[UnrealVis] Shot '%s' -- same pose, two captures (Protocol S3.9)\n")
		TEXT("  figure      : %s\n")
		TEXT("  measurement : %s   (in ~0.4 s)\n")
		TEXT("  resolution  : window %.0fx%.0f x %.0f %% screen percentage = %.0fx%.0f rendered\n")
		TEXT("  NOTE: the stat overlay is NOT switched on here -- which counters a measurement shows is a\n")
		TEXT("        measurement decision. Turn them on before capturing, or the _STATS file has nothing in it.\n"),
		*Safe, *Clean, *Stats,
		Window.X, Window.Y, ScreenPct,
		Window.X * ScreenPct / 100.f, Window.Y * ScreenPct / 100.f);

	UE_LOG(LogTemp, Display, TEXT("%s"), *Report);
	return Report;
}

// ---------------------------------------------------------------------------------------------
// STUDIO LIGHT RIG. Measured, not assumed: the molecular level contains ZERO lights, and under
// Default Lit every base colour there resolves to black -- so the van der Waals radii and the CPK
// colours already in the instancer are invisible for a reason that has nothing to do with them.
// No material, colour or AO setting compensates for the absence of a light.
//
// Placing lights is normally .umap work (binary, editor-only). This rig exists so the molecular and
// micro-CT figures are not blocked on it: four DIRECTIONAL lights need no placement -- they are pure
// direction -- so they can be installed from C++ and, more to the point, DECLARED. The rig is
// transient: it is never saved into the level, and 'measure' removes exactly what 'hero' added.
//
// Four lamps, not one: a single key leaves the shadow side at zero, and with no SkyLight in the
// world there is no ambient to lift it. Fill + rim + bounce stand in for the sky dome. A real
// SkyLight would be better and remains editor work -- this is the floor, not the ceiling.
// ---------------------------------------------------------------------------------------------

namespace
{
	/**
	 * Tag stamped on every light spawned here.
	 *
	 * Returned by a function rather than held in a file-scope constant on purpose: a non-trivial
	 * static is built at static-init, which a Live Coding patch does NOT re-run -- the name would come
	 * back NAME_None and the removal pass would match nothing. Same trap as a new console command
	 * one level down.
	 */
	FName StudioLightTag()
	{
		return FName(TEXT("UnrealVis.StudioLight"));
	}

	/** One lamp. Rotation is the direction the light POINTS: negative pitch = shining downwards. */
	struct FStudioLamp
	{
		const TCHAR* Name;
		FRotator     Direction;
		float        Intensity;      // lux
		FLinearColor Colour;
		bool         bCastShadow;
		const TCHAR* Why;
	};

	/**
	 * Scale the whole rig at once, live, without respawning it.
	 *
	 * Exists because the rig is the ONLY light left once the exposure runs out of travel. Measured on
	 * the CT specimen (3 Aug): AutoExposureBias clamps at 0, so from bias 0 downwards the image cannot
	 * be darkened by exposure at all -- -3 EV and +0.06 EV rendered the same frame to within 0.06 of a
	 * luma level. The subject sat at 220/255 with ZERO clipped pixels: not blown, but high enough on the
	 * curve that a pale material loses its colour. The four lamps are what remains, and 16 lux of them
	 * was a value chosen for the molecular case and never revisited for a near-white surface.
	 *
	 * Ratios are preserved: key/fill/rim/bounce are a lighting DESIGN, and scaling one lamp would change
	 * the look rather than the level. The scale multiplies the authored table, so it composes with a
	 * fresh `unrealvis.Preset hero` instead of drifting each time it is called.
	 */
	float GStudioLightScale = 1.f;

	int32 RemoveStudioLights(UWorld* World)
	{
		if (!World)
		{
			return 0;
		}

		const FName Tag = StudioLightTag();
		TArray<AActor*> Doomed;
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			if (It->Tags.Contains(Tag))
			{
				Doomed.Add(*It);
			}
		}

		for (AActor* Actor : Doomed)
		{
			Actor->Destroy();
		}

		return Doomed.Num();
	}

	/** Total lights in the world, and how many of them are ours. The count is the diagnosis. */
	int32 CountLights(UWorld* World, int32& OutOurs)
	{
		OutOurs = 0;
		if (!World)
		{
			return 0;
		}

		const FName Tag = StudioLightTag();
		int32 Total = 0;
		for (TActorIterator<ALight> It(World); It; ++It)
		{
			++Total;
			if (It->Tags.Contains(Tag))
			{
				++OutOurs;
			}
		}

		return Total;
	}

	FString InstallStudioLights(UWorld* World)
	{
		if (!World)
		{
			return TEXT("  studio rig: no world\n");
		}

		const int32 Removed = RemoveStudioLights(World);

		int32 Ours = 0;
		const int32 Existing = CountLights(World, Ours);

		// The lamps are built as a LOCAL array, not a file-scope one, for the static-init reason above:
		// FRotator/FLinearColor constructors are not constexpr, so a static table would be dynamically
		// initialised and a Live Coding patch would leave it zeroed.
		const FStudioLamp Rig[] =
		{
			{ TEXT("Key"),    FRotator(-40.f,   40.f, 0.f), 8.0f, FLinearColor(1.00f, 0.97f, 0.92f), true,
			  TEXT("the only shadow caster: shadow is what turns a field of spheres into a surface") },
			{ TEXT("Fill"),   FRotator(-15.f, -120.f, 0.f), 2.5f, FLinearColor(0.78f, 0.86f, 1.00f), false,
			  TEXT("cool, opposite the key: opens the dark side without adding a second shadow") },
			{ TEXT("Rim"),    FRotator(-10.f,  200.f, 0.f), 4.0f, FLinearColor(1.00f, 1.00f, 1.00f), false,
			  TEXT("from behind: separates the silhouette from the background") },
			{ TEXT("Bounce"), FRotator( 55.f,   90.f, 0.f), 1.5f, FLinearColor(0.90f, 0.90f, 0.95f), false,
			  TEXT("from below: stands in for the ambient a SkyLight would supply") }
		};

		FString Out = FString::Printf(TEXT("  studio rig: %d light(s) in the world before this call%s\n"),
			Existing, Removed > 0 ? TEXT(", a previous rig removed first") : TEXT(""));

		if (Existing - Ours == 0)
		{
			Out += TEXT("    NOTE: the level itself has NO light. Under Default Lit every base colour renders\n")
				   TEXT("          black, so this rig is what makes the dataset visible at all -- not a look.\n");
		}

		FActorSpawnParameters Params;
		Params.ObjectFlags = RF_Transient;      // never written into the .umap: the rig is runtime configuration
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;

		int32 Spawned = 0;
		for (const FStudioLamp& Lamp : Rig)
		{
			ADirectionalLight* Light = World->SpawnActor<ADirectionalLight>(
				ADirectionalLight::StaticClass(), FVector::ZeroVector, Lamp.Direction, Params);

			if (!Light)
			{
				Out += FString::Printf(TEXT("    %-6s FAILED to spawn\n"), Lamp.Name);
				continue;
			}

			// Mandatory: a light spawned at runtime cannot be Static or Stationary -- those need baked
			// lighting that does not exist for an actor the build never saw.
			Light->SetMobility(EComponentMobility::Movable);
			Light->SetActorRotation(Lamp.Direction);
			Light->Tags.Add(StudioLightTag());

			// THE ROLE, carried on the actor. Without it 'unrealvis.Lights' had no way to know which
			// authored value a given lamp was spawned from, and it guessed from the actor's NAME -- which
			// is DirectionalLight_0..3, because an actor spawned at runtime carries no label. Every lookup
			// missed, every lamp was skipped, and the command reported its refusal into an output device
			// the sweep was discarding. Measured consequence: the rig has never once been scaled, and
			// §N.2's "a 4x change in light moves 0.02 of a luma level" was a treatment that never arrived.
			Light->Tags.Add(FName(Lamp.Name));

			const float Applied = Lamp.Intensity * GStudioLightScale;

			if (UDirectionalLightComponent* Comp = Cast<UDirectionalLightComponent>(Light->GetLightComponent()))
			{
				Comp->SetIntensity(Applied);
				Comp->SetLightColor(Lamp.Colour);
				Comp->SetCastShadows(Lamp.bCastShadow);
				// Only one directional light may drive the sky atmosphere; none of these should, or the
				// second one silently overrides the first and the rig stops being what it says it is.
				Comp->bAtmosphereSunLight = false;
				Comp->MarkRenderStateDirty();
			}

			++Spawned;
			Out += FString::Printf(TEXT("    %-6s %5.2f lux  %-9s  %s\n"),
				Lamp.Name, Applied, Lamp.bCastShadow ? TEXT("shadowed") : TEXT("no shadow"), Lamp.Why);
		}

		Out += FString::Printf(TEXT("    %d lamp(s) installed at scale %.2f, transient. 'unrealvis.Preset measure' removes them.\n"),
			Spawned, GStudioLightScale);
		if (!FMath::IsNearlyEqual(GStudioLightScale, 1.f))
		{
			Out += FString::Printf(TEXT("    (authored rig is 16.0 lux total; this one is %.2f lux -- cite the scale in the caption)\n"),
				16.f * GStudioLightScale);
		}
		return Out;
	}

	/** The 'measure' half: take the rig back out and say what the level is left with. */
	FString LightsRemovedLine(UWorld* World)
	{
		const int32 Removed = RemoveStudioLights(World);

		int32 Ours = 0;
		const int32 Remaining = CountLights(World, Ours);

		return FString::Printf(
			TEXT("  studio rig: %d lamp(s) removed, %d light(s) left in the level%s\n"),
			Removed, Remaining,
			Remaining == 0 ? TEXT(" -- the level has none of its own, so it now renders black") : TEXT(""));
	}
}

// ---------------------------------------------------------------------------------------------
// REGIME-AGNOSTIC PRESET. Same dispatch shape as the band: detect what is loaded, route to what
// "presentation" means there, and return the line that belongs in the figure caption.
// ---------------------------------------------------------------------------------------------

// Which configuration is installed. One process-wide value on purpose: the CVars, the lights and the
// post-process it writes are themselves process-wide, so a per-widget copy of this bool would be a
// second source of truth that the console could silently contradict.
static EUnrealVisRenderPreset GCurrentPreset = EUnrealVisRenderPreset::Measure;

EUnrealVisRenderPreset UVisualPresetLib::GetCurrentPreset()
{
	return GCurrentPreset;
}

FText UVisualPresetLib::GetPresetLabel(EUnrealVisRenderPreset Preset)
{
	return (Preset == EUnrealVisRenderPreset::Hero)
		? FText::FromString(TEXT("Preset: HERO (figure)"))
		: FText::FromString(TEXT("Preset: MEASURE (benchmark)"));
}

FText UVisualPresetLib::TogglePreset(UObject* WorldContextObject, EUnrealVisRenderPreset& OutNowActive)
{
	OutNowActive = (GCurrentPreset == EUnrealVisRenderPreset::Hero)
		? EUnrealVisRenderPreset::Measure
		: EUnrealVisRenderPreset::Hero;

	// The full report still goes to the log: the caption is for the button, the report is what a
	// figure caption or a benchmark preamble has to quote.
	// APPLIED OUTSIDE THE LOG MACRO. Shipping compiles with NO_LOGGING, where UE_LOG discards its
	// arguments unevaluated: written inside it, the preset was never applied in the study package,
	// GCurrentPreset never moved, and the button read HERO forever over an unchanged scene (20 Oct 2026).
	const FString Report = ApplyPreset(WorldContextObject, OutNowActive);
	UE_LOG(LogTemp, Display, TEXT("%s"), *Report);
	return GetPresetLabel(OutNowActive);
}

FString UVisualPresetLib::ApplyPreset(UObject* WorldContextObject, EUnrealVisRenderPreset Preset, float Ev100)
{
	GCurrentPreset = Preset;
	const bool bHero = (Preset == EUnrealVisRenderPreset::Hero);
	const EUnrealVisRegime Regime = UOptimizationDispatchLib::DetectRegime(WorldContextObject);
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;

	FString Report = FString::Printf(TEXT("[UnrealVis] preset '%s' on regime '%s'\n"),
		bHero ? TEXT("hero") : TEXT("measure"),
		*StaticEnum<EUnrealVisRegime>()->GetNameStringByValue((int64)Regime));

	// THE EXPOSURE IS A PROPERTY OF THE REGIME, and until now it was a property of whoever typed the
	// command. Only micro-CT has a measured value; the other two have not been bracketed yet, so they
	// keep the bias they have always been captured at and the report says which case it is rather than
	// implying all three were chosen. A default nobody measured, presented as if measured, is the
	// failure this whole block exists to avoid.
	static_assert(UVisualPresetLib::EvRegimeDefault == -1000.f,
		"ApplyPreset's UFUNCTION default is the literal -1000.f because UHT will not parse a named "
		"constant there. If EvRegimeDefault moves, that literal has to move with it.");

	const bool bEvExplicit = (Ev100 != EvRegimeDefault);
	if (!bEvExplicit)
	{
		Ev100 = (Regime == EUnrealVisRegime::NaniteSurface) ? 8.f : 1.f;
	}

	// Shared across regimes: the capture configuration itself.
	Report += ApplyStillCVars(bHero, 150);

	// On-screen warnings are drawn over the render, so they land in the figure. The one that shows up
	// here is ours: the four-lamp studio rig trips "multiple directional lights are not supported for
	// forward shading, translucent, water or volumetric fog". It is accurate and, in this configuration,
	// harmless -- the renderer is deferred, the atom material is masked, and hero suppresses the fog --
	// so the right move is to keep the message out of the picture, not to cripple the rig for it.
	// Restored by 'measure', because during a MEASUREMENT a suppressed warning is a hazard, not a nuisance.
	if (GEngine)
	{
		GEngine->Exec(World, bHero ? TEXT("DisableAllScreenMessages") : TEXT("EnableAllScreenMessages"));
		Report += bHero
			? TEXT("  screen messages: OFF for the capture (they draw over the render). 'measure' turns them back on.\n")
			: TEXT("  screen messages: ON -- during a measurement a hidden warning is a hazard.\n");
	}

	switch (Regime)
	{
	case EUnrealVisRegime::PointCloud:
	{
		const int32 Num = ApplyLidarPreset(WorldContextObject, Preset);
		Report += FString::Printf(TEXT("  point cloud: %d component(s) reconfigured\n"), Num);
		// Unconditionally restore the atmosphere, in both presets. An AHN tile IS a landscape -- the sky
		// is part of the subject -- and the studio suppression may still be installed from a CT session
		// in the same process, where it would leave this regime's figure with the sky switched off.
		Report += SetStudioBackdrop(WorldContextObject, false);

		// EXPOSURE HAS TO BE PINNED HERE TOO, and its absence was a real defect. The shared still group
		// sets r.EyeAdaptationQuality 0, which does not "lock" the exposure -- it switches the thing
		// that computes it OFF. On the CT and molecular branches LockExposure then installs a manual
		// value, so nothing notices; this branch did not, so hero left the point cloud with no exposure
		// at all. Reported 31 Jul at CAM_Street: the screen went BLACK, and the frame time was measured
		// on a picture nobody could have used.
		Report += LockExposure(WorldContextObject, bHero, Ev100);
		Report += DescribeLidarComponents(WorldContextObject);
		break;
	}
	case EUnrealVisRegime::Molecular:
		// Lights BEFORE AO: occlusion darkens lighting, so on a level with none it would have nothing
		// to act on and 'AO does nothing' would be indistinguishable from 'AO is broken'.
		Report += bHero ? InstallStudioLights(World) : LightsRemovedLine(World);
		// A molecule is an object, not a place: the same studio treatment as the specimen.
		Report += SetStudioBackdrop(WorldContextObject, bHero);
		// MEASURED CONTRADICTION, found by reading this preset's own report (29 Jul): the still group
		// turns Lumen's diffuse indirect ON for every regime, and on the molecular one that is wrong
		// TWICE OVER. Lumen owns occlusion while it runs, so the SSAO installed two lines below never
		// executes -- and Lumen is also this regime's entire cost (the lighting family is 92.4 % of the
		// GPU frame; the base pass is 0.532 ms, SS A.6), so a hero still would pay the most expensive
		// lighting available in exchange for losing the shading that makes the surface legible.
		// Switching it off here is what makes the
		// finding true rather than rhetorical: on this regime the cheap configuration IS the good-looking
		// one. Written AFTER ApplyStillCVars so this branch wins over the shared group.
		Report += SetSavedCVar(TEXT("r.DynamicGlobalIlluminationMethod"), TEXT("0"), bHero,
			TEXT("Lumen off: it suppresses the SSAO pass AND it is this regime's whole frame cost"));
		// AO only in hero. It is the whole visual difference on this regime, and it is honest here
		// because the configuration it needs (Lumen off) is the one this regime already runs in.
		Report += ApplyAmbientOcclusion(WorldContextObject, bHero);
		Report += LockExposure(WorldContextObject, bHero, Ev100);
		Report += TEXT("  molecular: representation (space-filling / chain colour) is NOT set here -- it is a\n")
			TEXT("             representation choice with its own command (unrealvis.MolRep), so that a figure\n")
			TEXT("             never changes idiom as a side effect of asking for a presentation preset.\n");
		break;
	case EUnrealVisRegime::NaniteSurface:
		Report += bHero ? InstallStudioLights(World) : LightsRemovedLine(World);
		Report += SetStudioBackdrop(WorldContextObject, bHero);
		Report += ApplyAmbientOcclusion(WorldContextObject, bHero);
		// TURN THE EXPOSURE PASS BACK ON, and only here. The still group above sets
		// r.EyeAdaptationQuality 0 under the heading "lock exposure", which is not what 0 does: it
		// switches OFF the pass that APPLIES exposure, so the manual bias, the ISO and the clamps were
		// written into settings nothing read. Eleven rounds of hunting for shading on the CT specimen
		// were spent against a lever that was disconnected. Determinism does not need the pass off --
		// LockExposure installs AEM_Manual with min = max brightness 1.0, which pins it -- so 2 is both
		// correct and reproducible. Written after ApplyStillCVars so this branch wins, and left alone
		// on the other two regimes: their hero figures are already captured and shipped at quality 0,
		// and silently re-grading a closed figure is worse than a defect that is written down (A3).
		Report += SetSavedCVar(TEXT("r.EyeAdaptationQuality"), TEXT("2"), bHero,
			TEXT("exposure pass ON: 0 does not lock exposure, it stops anything from applying it"));
		Report += LockExposure(WorldContextObject, bHero, Ev100);
		if (bHero)
		{
			Report += bEvExplicit
				? FString::Printf(TEXT("  micro-CT exposure: %+.2f EV as asked. The measured maximum is +8 (SS N.13);\n")
					TEXT("            past +9 the contrast falls again, so this is a choice, not a range.\n"), Ev100)
				: FString(TEXT("  micro-CT exposure: +8.00 EV, the measured maximum of a ten-cell bracket --\n")
					TEXT("            sd 24.09 -> 41.41, 0.00 % saturated, 19.86 ms against 19.83. Free readability.\n"));
		}
		Report += TEXT("  micro-CT: the faithful-vs-defect view is NOT set here -- it is the band's\n")
			TEXT("            HighlightStrength (unrealvis.Band ... <highlight>), because which scalar is\n")
			TEXT("            emphasised is an analysis choice and must not ride on a presentation switch.\n");
		break;
	default:
		Report += TEXT("  no dataset loaded, or more than one: only the shared capture CVars were applied.\n");
		break;
	}

	UE_LOG(LogTemp, Display, TEXT("%s"), *Report);
	return Report;
}

// ---------------------------------------------------------------------------------------------
// Console access. The figures are captured in Standalone (the viewport caps the frame rate at 60,
// Implementation_Protocol SS3.1), where there is no Details panel to reach for -- so every lever
// above has to be drivable from the console, like the optimization toggles.
// ---------------------------------------------------------------------------------------------

namespace
{
	UWorld* FirstGameWorld()
	{
		if (!GEngine)
		{
			return nullptr;
		}

		for (const FWorldContext& Context : GEngine->GetWorldContexts())
		{
			if (Context.World() && (Context.WorldType == EWorldType::Game || Context.WorldType == EWorldType::PIE))
			{
				return Context.World();
			}
		}

		return nullptr;
	}
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GPresetCommand(
	TEXT("unrealvis.Preset"),
	TEXT("Install a declared configuration on WHATEVER dataset is loaded (regime-aware). "
		 "Args: <measure|hero> [exposure bias in EV STOPS. Omit it to get the value measured for the "
		 "regime that is loaded: +8 on micro-CT (the maximum of a ten-cell bracket), +1 on the other "
		 "two, which have not been bracketed. Logarithmic and signed: -1 halves the light, +1 doubles "
		 "it, 0 is neutral. A blown highlight needs a NEGATIVE value (-2, -3), not a small positive one "
		 "-- 0.15 and 0.06 are both brighter than neutral and differ by a twelfth of a stop]. "
		 "The printed report is the figure caption."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		if (Args.Num() < 1)
		{
			Ar.Logf(TEXT("[UnrealVis] usage: unrealvis.Preset <measure|hero> [exposure bias in EV stops, default 1.0]"));
			Ar.Logf(TEXT("[UnrealVis]   EV is logarithmic and signed: -1 halves the light, +1 doubles it, 0 is neutral."));
			Ar.Logf(TEXT("[UnrealVis]   Blown out? go negative (-2, -3). Too dark? go positive."));
			return;
		}
		const bool bHero = Args[0].Equals(TEXT("hero"), ESearchCase::IgnoreCase);
		const float Ev100 = Args.Num() > 1
			? FCString::Atof(*Args[1])
			: UVisualPresetLib::EvRegimeDefault;
		Ar.Logf(TEXT("%s"), *UVisualPresetLib::ApplyPreset(World,
			bHero ? EUnrealVisRenderPreset::Hero : EUnrealVisRenderPreset::Measure, Ev100));
	}));

// SPLAT SIZE IS THE FIDELITY DIAL, and it is also the diagnosis.
//
// Reported 31 Jul: at street level the hero configuration reads "impressionist" -- blobs rather than
// surfaces -- and the question is whether that is the renderer or the data. The two have opposite
// signatures and one command separates them:
//
//   shrink the splats and the image SHARPENS  -> it was over-splatting; the points were there.
//   shrink the splats and HOLES open          -> the points are not there; no rendering setting will
//                                                 conjure them, and the honest move is to say which
//                                                 surfaces the sensor sampled and which it did not.
//
// On an AERIAL survey the second is expected on facades: the aircraft sees roofs and ground densely
// and walls at a grazing angle, so a street-level view is the worst-sampled part of the dataset by
// construction. That is a property of the acquisition, not a limit of the tool -- but it has to be
// MEASURED here rather than assumed, because "the data is sparse" is exactly what one would say to
// excuse a rendering defect.
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GLidarPointSizeCommand(
	TEXT("unrealvis.LidarPointSize"),
	TEXT("Splat size on every LiDAR component. Args: <size> [bias] [gap filling 0..1]. "
		 "measure = 1.0 / 0.035 / 0, hero = 1.5 / 0.045 / 1. Shrink it: if the image sharpens the cloud "
		 "was over-splatted, if holes open the sensor never sampled those surfaces."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		if (Args.Num() < 1)
		{
			Ar.Logf(TEXT("[UnrealVis] usage: unrealvis.LidarPointSize <size> [bias] [gap 0..1]"));
			return;
		}

		TArray<ULidarPointCloudComponent*> Components;
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			TArray<ULidarPointCloudComponent*> Found;
			It->GetComponents<ULidarPointCloudComponent>(Found);
			Components.Append(Found);
		}
		if (Components.Num() == 0)
		{
			Ar.Logf(TEXT("[UnrealVis] no LiDAR component in this world."));
			return;
		}

		const float Size = FMath::Max(0.f, FCString::Atof(*Args[0]));
		const bool bHasBias = Args.Num() > 1;
		const bool bHasGap = Args.Num() > 2;
		const float Bias = bHasBias ? FCString::Atof(*Args[1]) : 0.f;
		const float Gap = bHasGap ? FMath::Clamp(FCString::Atof(*Args[2]), 0.f, 1.f) : 0.f;

		for (ULidarPointCloudComponent* Component : Components)
		{
			Component->PointSize = Size;
			if (bHasBias) { Component->PointSizeBias = Bias; }
			if (bHasGap) { Component->GapFillingStrength = Gap; }

			// BOTH calls, and the order of discovery is worth recording: the sweep of 3 Aug produced eight
			// images in which gap filling changed NOTHING, at any point size, and the tempting reading was
			// "the lever is inert here". It was not inert -- it was never applied. Gap filling reaches the
			// renderer by two separate routes and MarkRenderStateDirty only carries one of them:
			//   * the proxy's SpriteSizeMultiplier gains GapFillingStrength * 0.005
			//     (LidarPointCloudRendering.cpp:322), which a proxy rebuild does pick up -- and which is
			//     0.3 % of a 1.5 point size, i.e. invisible on its own;
			//   * PC__GapFillerFactor on the dynamic material instance
			//     (LidarPointCloudComponent.cpp:246), which is where the actual effect lives and which
			//     ONLY ApplyRenderingParameters writes.
			// The header of VisualPreset.h already warned about this and ApplyAppearance already did it
			// right; this command was the one path that did not, so every gap-filling figure taken through
			// it measured the same configuration twice.
			Component->ApplyRenderingParameters();
			Component->MarkRenderStateDirty();
		}

		Ar.Logf(TEXT("[UnrealVis] splat: size %.3f%s%s on %d component(s)."), Size,
			bHasBias ? *FString::Printf(TEXT(", bias %.3f"), Bias) : TEXT(" (bias unchanged)"),
			bHasGap ? *FString::Printf(TEXT(", gap %.2f"), Gap) : TEXT(" (gap unchanged)"),
			Components.Num());
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GAmbientOcclusionCommand(
	TEXT("unrealvis.AO"),
	TEXT("Screen-space ambient occlusion. Args: <on|off> [intensity 0..1] [radius uu, 0 = derive from the measured molecular scale]. Reports whether Lumen is suppressing the SSAO pass."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		if (Args.Num() < 1)
		{
			Ar.Logf(TEXT("[UnrealVis] usage: unrealvis.AO <on|off> [intensity] [radius uu]"));
			return;
		}
		const bool bOn = Args[0].Equals(TEXT("on"), ESearchCase::IgnoreCase) || Args[0] == TEXT("1");
		const float Intensity = Args.Num() > 1 ? FCString::Atof(*Args[1]) : 0.7f;
		const float Radius = Args.Num() > 2 ? FCString::Atof(*Args[2]) : 0.f;
		Ar.Logf(TEXT("%s"), *UVisualPresetLib::ApplyAmbientOcclusion(World, bOn, Intensity, Radius));
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GLidarPresetCommand(
	TEXT("unrealvis.LidarPreset"),
	TEXT("Install a declared point-cloud configuration on every LiDAR component. Args: <measure|hero>"),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		if (Args.Num() < 1)
		{
			Ar.Logf(TEXT("[UnrealVis] usage: unrealvis.LidarPreset <measure|hero>"));
			return;
		}

		const bool bHero = Args[0].Equals(TEXT("hero"), ESearchCase::IgnoreCase);
		const int32 Num = UVisualPresetLib::ApplyLidarPreset(World,
			bHero ? EUnrealVisRenderPreset::Hero : EUnrealVisRenderPreset::Measure);

		Ar.Logf(TEXT("[UnrealVis] preset '%s' -> %d component(s)"), bHero ? TEXT("hero") : TEXT("measure"), Num);
		Ar.Logf(TEXT("%s"), *UVisualPresetLib::DescribeLidarComponents(World));
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GLidarShowCommand(
	TEXT("unrealvis.LidarShow"),
	TEXT("Print the appearance state of every LiDAR component. This is the line to quote under a figure."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		Ar.Logf(TEXT("%s"), *UVisualPresetLib::DescribeLidarComponents(World));
	}));

// Arms the plugin's stat group, reads it, disarms it. One command instead of "switch the overlay on,
// take a screenshot, read the digits back, switch it off" -- which is four manual steps around a number
// that changes with every camera move, and the step that gets skipped is switching it off again (the
// overlay then sits in the next figure).
//
// If the counters are already armed the group is left exactly as it was: whether the overlay is on is
// the operator's decision, and a reporting command has no business changing it.
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GLidarCountersCommand(
	TEXT("unrealvis.LidarCounters"),
	TEXT("What the LOD selected this frame: points selected vs point budget, resident nodes, draw calls. "
		 "Arms the plugin's stat counters if needed, reads them a second later and disarms them again."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		TMap<FName, int64> Counters;
		if (ReadLidarCounters(Counters))
		{
			Ar.Logf(TEXT("%s"), *UVisualPresetLib::DescribeLidarLoad(World));
			return;
		}

		if (!World || !GEngine)
		{
			Ar.Logf(TEXT("[UnrealVis] no world: counters can only be read from a running session."));
			return;
		}

		GEngine->Exec(World, TEXT("stat lidarpointcloud"));
		Ar.Logf(TEXT("[UnrealVis] counters armed. Reading in 1 s -- the overlay appears and goes away again."));

		// A second, not a frame: the stats thread publishes to the game thread with a lag, and the LOD
		// manager itself selects nodes asynchronously, so an immediate read returns the frame before the
		// group existed. Waiting also lets the adaptive budget settle when r.LidarPointBudget is 0.
		TWeakObjectPtr<UWorld> WeakWorld(World);
		FTimerHandle Handle;
		World->GetTimerManager().SetTimer(Handle, FTimerDelegate::CreateLambda([WeakWorld]()
		{
			UWorld* TimerWorld = WeakWorld.Get();
			if (!TimerWorld || !GEngine)
			{
				return;
			}

			UE_LOG(LogTemp, Log, TEXT("[UnrealVis] LiDAR counters\n%s"), *UVisualPresetLib::DescribeLidarLoad(TimerWorld));
			GEngine->Exec(TimerWorld, TEXT("stat lidarpointcloud"));
		}), 1.0f, false);
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GLidarNormalsCheckCommand(
	TEXT("unrealvis.LidarNormalsCheck"),
	TEXT("How many points carry a baked normal. Answers 'did the bake survive?' with a number, because "
		 "an unbaked cloud silently renders camera-facing and looks exactly like a baked one that changed "
		 "nothing. Loads every node: seconds on a 29 M cloud."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		Ar.Logf(TEXT("%s"), *UVisualPresetLib::DescribeLidarNormalsCoverage(World));
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GLidarSpacingCommand(
	TEXT("unrealvis.LidarSpacing"),
	TEXT("Project the acquisition's sample spacing through the current FOV and resolution, and report the "
		 "distance beyond which one sample covers less than two pixels -- i.e. where to put a hero camera "
		 "so the cloud reads as a surface instead of as discs."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		Ar.Logf(TEXT("%s"), *UVisualPresetLib::DescribeLidarSpacing(World));
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GLidarSetCommand(
	TEXT("unrealvis.LidarSet"),
	TEXT("Set one appearance lever live. Args: <pointsize|bias|gapfill|shape|coloration|orientation|scaling|saturation|contrast|gamma|gain|intensity|castshadow> <value>"),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		if (Args.Num() < 2)
		{
			Ar.Logf(TEXT("[UnrealVis] usage: unrealvis.LidarSet <lever> <value>"));
			return;
		}

		if (!UVisualPresetLib::SetLidarLever(World, FName(*Args[0]), FCString::Atof(*Args[1])))
		{
			Ar.Logf(TEXT("[UnrealVis] lever '%s' not applied - see the log for the list of known levers."), *Args[0]);
		}
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GStillPresetCommand(
	TEXT("unrealvis.StillPreset"),
	TEXT("Still-capture CVar group: supersampling, locked exposure, full lighting. Args: <on|off> [screen percentage, default 150]"),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		const bool bEnable = Args.Num() < 1 || !Args[0].Equals(TEXT("off"), ESearchCase::IgnoreCase);
		const int32 ScreenPercentage = Args.Num() > 1 ? FCString::Atoi(*Args[1]) : 150;

		Ar.Logf(TEXT("%s"), *UVisualPresetLib::ApplyStillCVars(bEnable, ScreenPercentage));
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GShotCommand(
	TEXT("unrealvis.Shot"),
	TEXT("Capture the same pose twice: <label>_NO-OVERLAY.png (figure) and <label>_STATS.png (measurement), in Saved/Screenshots/UnrealVis. Args: <label>"),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		const FString Label = Args.Num() > 0 ? Args[0] : TEXT("capture");
		Ar.Logf(TEXT("%s"), *UVisualPresetLib::CaptureFigurePair(World, Label));
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GStudioLightsCommand(
	TEXT("unrealvis.Lights"),
	TEXT("Scale the studio rig, live. Args: <scale> | (none = report). 1.0 is the authored 16 lux total. "
		 "This is the lever that remains once exposure runs out of travel: AutoExposureBias clamps at 0, "
		 "so below neutral the image cannot be darkened by exposure at all. Ratios between key/fill/rim/"
		 "bounce are preserved -- the rig is a design, and scaling one lamp would change the look."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		if (!World)
		{
			Ar.Logf(TEXT("[UnrealVis] Lights: no world."));
			return;
		}

		if (Args.Num() > 0)
		{
			// Ceiling raised from 20 to 2000 on 4 Aug, and the old one was hiding a result rather than
			// protecting anything. Measured: with the sky restored -- which is how the CT hero pose runs --
			// scaling the rig x1 -> x4 moved the specimen by 0.00 luma levels, and the whole authored rig is
			// 16 lux. A rendered sky delivers orders of magnitude more than that, so every value the old
			// clamp allowed was inaudible, and "the lamps do nothing here" was indistinguishable from "the
			// lamps were never loud enough to be heard". 2000 puts the key at sun scale (16,000 lux), which
			// is what it takes for the rig to be the dominant source instead of a rounding error.
			GStudioLightScale = FMath::Clamp(FCString::Atof(*Args[0]), 0.f, 2000.f);
		}

		// Applied to the LIVE rig rather than by reinstalling it: reinstalling would respawn four actors
		// and re-run the whole preset report for what is a one-number change, and the point of a knob is
		// that it can be turned twice in ten seconds while looking at the result.
		const FName Tag = StudioLightTag();
		int32 Touched = 0;
		float Total = 0.f;
		for (TActorIterator<ADirectionalLight> It(World); It; ++It)
		{
			if (!It->Tags.Contains(Tag))
			{
				continue;
			}
			if (UDirectionalLightComponent* Comp = Cast<UDirectionalLightComponent>(It->GetLightComponent()))
			{
				// The authored value is recovered from the lamp's ROLE TAG, so repeated calls scale the
				// TABLE and not the previous result -- otherwise `Lights 0.5` twice would mean 0.25 and
				// the number in the caption would not describe the picture.
				//
				// It used to be recovered from the actor's NAME, and that never matched: a runtime-spawned
				// actor is DirectionalLight_0..3, never "Key". Every lamp fell through to the skip below,
				// so the rig has never been scaled by this command since it was written. The name is still
				// consulted as a fallback, for lamps installed by a build that predates the role tag.
				const FString Name = It->GetActorNameOrLabel();
				auto AuthoredFor = [&It, &Name](const TCHAR* Role, float Lux) -> float
				{
					return (It->Tags.Contains(FName(Role)) || Name.Contains(Role)) ? Lux : 0.f;
				};

				const float Authored = FMath::Max(FMath::Max(AuthoredFor(TEXT("Key"), 8.0f), AuthoredFor(TEXT("Fill"), 2.5f)),
					FMath::Max(AuthoredFor(TEXT("Rim"), 4.0f), AuthoredFor(TEXT("Bounce"), 1.5f)));

				if (Authored <= 0.f)
				{
					// Warning, not Log: this is the branch that silently disabled the lever, and it did it
					// while reporting into an output device the caller was throwing away.
					UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] Lights: '%s' carries the rig tag but no role tag "
						"(Key/Fill/Rim/Bounce) -- LEFT ALONE. Re-run 'unrealvis.Preset hero' to install a rig "
						"that carries them."), *Name);
					Ar.Logf(TEXT("[UnrealVis] Lights: '%s' carries the rig tag but no role -- left alone."), *Name);
					continue;
				}

				const float Applied = Authored * GStudioLightScale;
				Comp->SetIntensity(Applied);
				Comp->MarkRenderStateDirty();
				Total += Applied;
				++Touched;
				Ar.Logf(TEXT("[UnrealVis]   %-8s %5.2f lux  (authored %.1f)"), *Name, Applied, Authored);
			}
		}

		if (Touched == 0)
		{
			Ar.Logf(TEXT("[UnrealVis] Lights: no studio rig in this world. 'unrealvis.Preset hero' installs one; "
				"the scale %.2f is stored and will apply when it does."), GStudioLightScale);
			return;
		}

		Ar.Logf(TEXT("[UnrealVis] studio rig at scale %.2f -- %.2f lux total (authored 16.0). Cite the scale in the caption."),
			GStudioLightScale, Total);
	}));

// EXPOSURE THAT CAN GO DOWN. Measured 3 Aug (§N.1) and confirmed since: AutoExposureBias brightens and
// does not darken -- -3 EV and +0.06 EV render the same frame. The reason is two lines up in
// LockExposure: min = max = 1.0 pins the adapted luminance, so the bias has nothing left to scale
// downwards. That mattered little while the specimen was thought to be unlit; it matters now, because
// the CT surface's bright wall sits at the TOP of the curve, where no light direction can shape it
// (§N.9), and the only way to give a key something to model is to bring the whole frame down first.
//
// ISO is the knob that works in AEM_Manual, because it feeds the physical-camera EV rather than the
// eye-adaptation clamp: EV100 = log2(aperture^2 / shutter * 100 / ISO), so halving the ISO is exactly
// one stop darker, deterministically and in both directions.
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GExposureIsoCommand(
	TEXT("unrealvis.ExposureISO"),
	TEXT("Darken or brighten by the physical camera's ISO, which works in both directions where "
		 "AutoExposureBias only works upwards. Args: <iso> (100 = neutral, 50 = one stop darker, 25 = two). "
		 "Requires the manual exposure installed by 'unrealvis.Preset hero' / 'unrealvis.Exposure on'."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		if (Args.Num() < 1)
		{
			Ar.Logf(TEXT("[UnrealVis] usage: unrealvis.ExposureISO <iso, 100 = neutral>"));
			return;
		}

		FString Where;
		FPostProcessSettings* PP = FindPostProcessTarget(World, Where);
		if (!PP)
		{
			Ar.Logf(TEXT("[UnrealVis] ExposureISO: nowhere to write post-process settings (%s)"), *Where);
			return;
		}

		const float Iso = FMath::Clamp(FCString::Atof(*Args[0]), 1.f, 6400.f);

		// The other two legs of the exposure triangle are pinned as well. Without them the ISO is one
		// factor of three, and a level that ships a different shutter or aperture would silently make the
		// same ISO mean a different exposure -- which is the class of defect this whole session has been
		// paying for.
		PP->bOverride_AutoExposureMethod = true;
		PP->AutoExposureMethod = EAutoExposureMethod::AEM_Manual;
		PP->bOverride_CameraISO = true;
		PP->CameraISO = Iso;
		PP->bOverride_CameraShutterSpeed = true;
		PP->CameraShutterSpeed = 60.f;
		PP->bOverride_DepthOfFieldFstop = true;
		PP->DepthOfFieldFstop = 4.f;

		const float Stops = FMath::Log2(Iso / 100.f);
		Ar.Logf(TEXT("[UnrealVis] ExposureISO: %.0f on %s (shutter 1/60, f/4) -- %+.2f stops from neutral."),
			Iso, *Where, Stops);
	}));

// THE OTHER CANDIDATE, because ISO turned out not to bite either (4 Aug: ISO 100 -> 50, a full stop,
// moved the specimen by 0.12 of a luma level). AutoExposureMinBrightness/MaxBrightness clamp the ADAPTED
// SCENE LUMINANCE, and LockExposure pins both at 1.0. Exposure is roughly 1/luminance, so raising the
// pinned value is the one direction that darkens: 4.0 is two stops down, 16.0 is four.
//
// Which of the three knobs actually reaches the renderer in this configuration is not something to
// reason about a fourth time -- unrealvis.CtExposureProbe applies them one per cell and measures which
// one moves the image.
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GExposureLevelCommand(
	TEXT("unrealvis.ExposureLevel"),
	TEXT("Pin the adapted scene luminance that the exposure divides by. Args: <level> (1.0 = what "
		 "LockExposure installs, 4.0 = two stops darker, 16.0 = four). Higher is DARKER, which is the "
		 "direction AutoExposureBias refuses to go."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		if (Args.Num() < 1)
		{
			Ar.Logf(TEXT("[UnrealVis] usage: unrealvis.ExposureLevel <level, 1 = neutral, higher = darker>"));
			return;
		}

		FString Where;
		FPostProcessSettings* PP = FindPostProcessTarget(World, Where);
		if (!PP)
		{
			Ar.Logf(TEXT("[UnrealVis] ExposureLevel: nowhere to write post-process settings (%s)"), *Where);
			return;
		}

		const float Level = FMath::Clamp(FCString::Atof(*Args[0]), 0.01f, 1000.f);
		PP->bOverride_AutoExposureMinBrightness = true;
		PP->AutoExposureMinBrightness = Level;
		PP->bOverride_AutoExposureMaxBrightness = true;
		PP->AutoExposureMaxBrightness = Level;

		Ar.Logf(TEXT("[UnrealVis] ExposureLevel: min = max = %.2f on %s (%+.2f stops from the 1.0 the preset installs)."),
			Level, *Where, -FMath::Log2(Level));
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GStudioBackdropCommand(
	TEXT("unrealvis.Studio"),
	TEXT("Suppress or restore fog / sky atmosphere / clouds. Args: <on|off>. 'on' is the object shot (specimen, molecule); 'off' is the landscape shot (LiDAR tile)."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		const bool bStudio = Args.Num() < 1 || !Args[0].Equals(TEXT("off"), ESearchCase::IgnoreCase);
		Ar.Logf(TEXT("%s"), *UVisualPresetLib::SetStudioBackdrop(World, bStudio));
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GExposureCommand(
	TEXT("unrealvis.Exposure"),
	TEXT("Pin the exposure so two stills are comparable. Args: <on|off> [bias in EV STOPS, default 1.0 -- logarithmic and signed: -1 halves the light, +1 doubles it]. 'off' restores the post-process snapshot."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		const bool bOn = Args.Num() < 1 || (!Args[0].Equals(TEXT("off"), ESearchCase::IgnoreCase) && Args[0] != TEXT("0"));
		const float Ev = Args.Num() > 1 ? FCString::Atof(*Args[1]) : 1.f;
		Ar.Logf(TEXT("%s"), *UVisualPresetLib::LockExposure(World, bOn, Ev));
	}));

static FAutoConsoleCommand GLidarNormalsCommand(
	TEXT("unrealvis.LidarNormals"),
	TEXT("Bake per-point normals on the first cloud and light points as surfaces. Slow, asynchronous, and the asset must then be saved."),
	FConsoleCommandDelegate::CreateStatic([]()
	{
		UVisualPresetLib::BakeLidarNormals(FirstGameWorld());
	}));
