#include "DatasetLoader.h"

#include "AtomInstancer.h"
#include "Camera/CameraActor.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Camera/CameraComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/PrimitiveComponent.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/LevelStreaming.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInterface.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Framework/Application/IInputProcessor.h"
#include "Framework/Application/SlateApplication.h"
#include "Misc/CoreDelegates.h"
#include "Widgets/SViewport.h"
#include "GameFramework/Actor.h"
#include "GameFramework/FloatingPawnMovement.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/Paths.h"
#include "OptimizationDispatch.h"
#include "DatasetInfoWidget.h"

// THE PRIMITIVE AS A TREATMENT (30 Nov 2026). The unload that opens every load puts each lever back to the
// measurement baseline, unrealvis.SphereBaseline included, and the instancer reads that CVar when it builds
// the first instance: so `unrealvis.SphereBaseline 1` followed by a load always built impostors, and the
// sphere side of the impostor cell could not be loaded at all. `unrealvis.LoadDataset molecular 1 <file> sphere`
// asks for the sphere meshes explicitly; the request survives the reset, and only for that one load.
static bool GNextMoleculeAsSpheres = false;

namespace
{
	/**
	 * Dataset -> sublevel of Level_1. Molecular has none: it is parsed from a .pdb and spawned into
	 * the persistent level by LoadMolecular below, which owns that path end to end.
	 */
	FName StreamingLevelFor(EUnrealVisDataset Dataset)
	{
		switch (Dataset)
		{
		case EUnrealVisDataset::PointCloud:		return FName(TEXT("Level_LiDAR"));
		case EUnrealVisDataset::NaniteSurface:	return FName(TEXT("Level_Nightmare"));
		default:								return NAME_None;
		}
	}

	const TCHAR* DatasetLabel(EUnrealVisDataset Dataset)
	{
		switch (Dataset)
		{
		case EUnrealVisDataset::Molecular:		return TEXT("molecular (PDB)");
		case EUnrealVisDataset::PointCloud:		return TEXT("point cloud (LiDAR)");
		case EUnrealVisDataset::NaniteSurface:	return TEXT("CT isosurface (Nanite)");
		default:								return TEXT("none");
		}
	}

	/**
	 * Same body as BandDispatch.cpp's world resolver, but it must NOT share its name. An anonymous
	 * namespace only gives internal linkage per translation unit, and the unity build concatenates
	 * several .cpp into one TU -- two identically named helpers then collide, which is exactly what
	 * happened the first time the adaptive build put these two files in the same blob. The name is
	 * file-scoped on purpose; keep it that way.
	 */
	UWorld* ResolveDatasetWorld(UObject* WorldContextObject)
	{
		return GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	}

	ULevelStreaming* FindStreaming(UWorld* World, EUnrealVisDataset Dataset)
	{
		const FName LevelName = StreamingLevelFor(Dataset);
		return LevelName.IsNone() ? nullptr : UGameplayStatics::GetStreamingLevel(World, LevelName);
	}

	/**
	 * Set one sublevel's target state and BLOCK until the world agrees.
	 *
	 * FlushLevelStreaming rather than the latent LoadStreamLevel: the caller has to be able to
	 * measure the next frame without catching a streaming transient, which §3.3 already cost us
	 * once (a rebuild in progress read as a regression). Blocking makes "loaded" mean loaded.
	 */
	void SetSublevelResident(UWorld* World, ULevelStreaming* Streaming, bool bResident)
	{
		if (!World || !Streaming)
		{
			return;
		}

		Streaming->SetShouldBeLoaded(bResident);
		Streaming->SetShouldBeVisible(bResident);
		World->FlushLevelStreaming(EFlushLevelStreamingType::Full);
	}

	bool IsSublevelVisible(UWorld* World, EUnrealVisDataset Dataset)
	{
		const ULevelStreaming* Streaming = FindStreaming(World, Dataset);
		return Streaming && Streaming->IsLevelVisible();
	}

	/** Actors that ARE the dataset -- never the floor, the lights or the camera rig of Level_1. */
	void GatherDatasetActors(UWorld* World, TArray<AActor*>& OutActors)
	{
		if (!World)
		{
			return;
		}

		// Everything inside a resident dataset sublevel counts: those levels hold nothing else.
		for (const EUnrealVisDataset Dataset : { EUnrealVisDataset::PointCloud, EUnrealVisDataset::NaniteSurface })
		{
			if (const ULevelStreaming* Streaming = FindStreaming(World, Dataset))
			{
				if (Streaming->IsLevelVisible())
				{
					if (const ULevel* Level = Streaming->GetLoadedLevel())
					{
						for (AActor* Actor : Level->Actors)
						{
							if (Actor)
							{
								OutActors.Add(Actor);
							}
						}
					}
				}
			}
		}

		// The molecular dataset lives in the persistent level, so it is identified by what it HAS,
		// not by where it is or what it is called: in this project the names do not describe the
		// contents, and BP_Ribosome is one asset among several that could carry the atoms.
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			if (It->FindComponentByClass<UAtomInstancer>())
			{
				OutActors.AddUnique(*It);
			}
		}
	}

	/**
	 * Take collision off the dataset geometry.
	 *
	 * The CT isosurface is a closed shell and the point cloud has a built collision mesh, so a pawn
	 * capsule stops dead at the surface -- which forbids the one thing the materials workflow is
	 * for: getting INSIDE the volume to inspect pores and cracks (§4, Dataset B). The collision is
	 * an artefact of import defaults, not a decision: nothing in this application collides with
	 * anything. Reversible with unrealvis.DatasetCollision on.
	 */
	int32 SetDatasetCollision(UWorld* World, bool bEnable);

	/** Union of the rendered bounds of the dataset. Invalid box if nothing is loaded. */
	/**
	 * Does this component describe the DATA, or the furniture around it?
	 *
	 * GatherDatasetActors takes every actor in the dataset sublevel. Those levels also hold the pose
	 * markers, and a CameraActor carries editor-only primitives -- a billboard sprite and a frustum
	 * visualiser -- whose bounds are real even though nothing of them is ever rendered in game.
	 *
	 * Measured 3 Aug on the CT (unrealvis.FrameCheck): the specimen sits at Y = -1070 with a half-extent
	 * of 9605, and CAM_1 sits at Y = 45980. That one marker dragged the union's centre to Y = 18157 and
	 * its half-extent to 28833 -- so FrameBounds aimed at a point 19 000 uu off the specimen and framed
	 * a sphere three times too wide. The specimen came out at 30 % of the frame, left of centre, while
	 * every number the framing printed stayed correct: it was aiming faithfully at the wrong box.
	 *
	 * Filtered on BEHAVIOUR rather than on class. A blocklist of actor types would have to be extended
	 * every time a level gains a marker, a light probe or a note; "does it render in game" is the
	 * property that actually matters and it needs no maintenance.
	 */
	bool CountsTowardsDatasetBounds(const UPrimitiveComponent* Primitive)
	{
		return Primitive
			&& Primitive->IsRegistered()
			&& !Primitive->bIsEditorOnly
			&& !Primitive->bHiddenInGame
			&& Primitive->IsVisible()
			// Degenerate components would drag the union to the origin and frame empty space.
			&& Primitive->Bounds.SphereRadius > KINDA_SMALL_NUMBER;
	}

	FBox ComputeDatasetBounds(UWorld* World)
	{
		TArray<AActor*> Actors;
		GatherDatasetActors(World, Actors);

		FBox Box(ForceInit);
		for (const AActor* Actor : Actors)
		{
			TArray<UPrimitiveComponent*> Primitives;
			Actor->GetComponents<UPrimitiveComponent>(Primitives);
			for (const UPrimitiveComponent* Primitive : Primitives)
			{
				if (CountsTowardsDatasetBounds(Primitive))
				{
					Box += Primitive->Bounds.GetBox();
				}
			}
		}

		return Box;
	}

	int32 SetDatasetCollision(UWorld* World, bool bEnable)
	{
		TArray<AActor*> Actors;
		GatherDatasetActors(World, Actors);

		int32 Changed = 0;
		for (AActor* Actor : Actors)
		{
			TArray<UPrimitiveComponent*> Primitives;
			Actor->GetComponents<UPrimitiveComponent>(Primitives);
			for (UPrimitiveComponent* Primitive : Primitives)
			{
				Primitive->SetCollisionEnabled(bEnable
					? ECollisionEnabled::QueryAndPhysics
					: ECollisionEnabled::NoCollision);
				++Changed;
			}
		}

		return Changed;
	}

	/**
	 * How many seconds it should take to fly across the whole dataset at full stick. Not a
	 * "feel" constant: it is the only way to make one speed correct for three datasets whose
	 * extents differ by four orders of magnitude (a 2 000 uu molecule vs a 125 000 uu LiDAR tile).
	 */
	constexpr float FlyCrossingSeconds = 8.f;

	/**
	 * Config/DefaultInput.ini scales every movement axis by 0.2, and FloatingPawnMovement clamps
	 * velocity to MaxSpeed * |input|, so the speed a key actually produces is a FIFTH of MaxSpeed.
	 * Ignoring this is what made WASD look broken on the LiDAR tile: 1200 * 0.2 = 240 uu/s, i.e.
	 * ~7 minutes to cross 100 000 uu, which reads as "the keys do nothing".
	 */
	constexpr float AxisScaleFromConfig = 0.2f;

	/** 0 = derive from the dataset. Set by unrealvis.FlySpeed for a repeatable flythrough. */
	float GFlySpeedOverride = 0.f;

	/**
	 * Multiplier the mouse wheel drives, applied on top of whichever base speed is in force.
	 *
	 * It scales rather than replaces on purpose. The base is derived from the dataset bounds (see
	 * FlyCrossingSeconds above) and those bounds span four orders of magnitude across the three
	 * regimes, so a wheel that wrote an absolute speed would be right on one dataset and unusable on
	 * the other two. A multiplier keeps the per-dataset derivation and still lets the pilot ask for
	 * "faster than that" without knowing what "that" is in uu/s.
	 */
	float GFlySpeedScale = 1.f;

	/** One wheel notch. 1.15 doubles the speed in five notches, so a full range is a flick. */
	constexpr float FlySpeedPerNotch = 1.15f;

	/**
	 * Horizontal field of view the app renders at, degrees.
	 *
	 * The authored pawn shipped at 120 deg. That is a first-person-shooter value: at 120 deg the
	 * perspective distortion is fisheye-grade, straight facades bow, and the scale of the scene stops
	 * being readable -- which is fatal here, because "how big is this data" IS the thing the figures
	 * have to communicate (R1.16 already says Fig. 1 does not read as high fidelity).
	 *
	 * 65 deg is inside the 60-75 range that photographic and scientific-figure practice uses, so a
	 * still shot from the app reads like a photograph of the data rather than through a peephole.
	 *
	 * NOT an optimization, and it must not be presented as one: the frame cost difference is a
	 * side effect (a narrower frustum simply contains less), never the reason. It is a corrected
	 * default. Every measured series in Data_Numbers SS C-G was captured with its own declared pose,
	 * so none of them depends on this value -- but every figure shot from the app inherits it.
	 */
	float GFieldOfViewDegrees = 65.f;

	/**
	 * Write the FOV onto the pawn's CameraComponent, not onto the camera manager.
	 *
	 * PlayerCameraManager::SetFOV is transient: the view target's camera component re-imposes its
	 * own FieldOfView on the next update, so a manager-level write looks like it worked and is gone
	 * a frame later. Same class of trap as SS 3.4 -- a setting that fails without an error.
	 *
	 * @return the FOV actually applied, or 0 if this view actor has no camera component.
	 */
	float ApplyFieldOfView(AActor* ViewActor)
	{
		if (!ViewActor)
		{
			return 0.f;
		}

		UCameraComponent* Camera = ViewActor->FindComponentByClass<UCameraComponent>();
		if (!Camera)
		{
			return 0.f;
		}

		Camera->SetFieldOfView(FMath::Clamp(GFieldOfViewDegrees, 10.f, 170.f));
		return Camera->FieldOfView;
	}

	/** Returns the speed applied, or 0 if this pawn has no FloatingPawnMovement to tune. */
	float ApplyFlySpeed(AActor* ViewActor, float DatasetRadius)
	{
		APawn* Pawn = Cast<APawn>(ViewActor);
		UFloatingPawnMovement* Movement = Pawn ? Pawn->FindComponentByClass<UFloatingPawnMovement>() : nullptr;
		if (!Movement)
		{
			return 0.f;
		}

		const float DesiredSpeed = GFlySpeedOverride > 0.f
			? GFlySpeedOverride
			: (2.f * DatasetRadius) / (FlyCrossingSeconds * AxisScaleFromConfig);

		Movement->MaxSpeed = FMath::Clamp(DesiredSpeed * GFlySpeedScale, 200.f, 4.e6f);
		Movement->Acceleration = Movement->MaxSpeed * 4.f;
		Movement->Deceleration = Movement->MaxSpeed * 8.f;

		return Movement->MaxSpeed * AxisScaleFromConfig;
	}

	/**
	 * Give the view back to the pawn the player actually drives.
	 *
	 * Both dataset sublevels contain authored CameraActors (the LiDAR street pose, the CT in/out
	 * poses) and a CameraActor with "Auto Activate for Player" set STEALS the view target the
	 * moment its level streams in. The symptom is brutal to diagnose: the screen shows a perfectly
	 * framed dataset while WASD flies the possessed pawn somewhere off-screen -- input works, the
	 * camera is simply no longer attached to it. Reclaiming the view target unconditionally after
	 * a load is the fix; authored poses stay reachable on purpose through JumpToCamera, which moves
	 * the pawn instead of hijacking the view.
	 */
	void ReclaimViewTarget(APlayerController* Controller)
	{
		if (!Controller)
		{
			return;
		}

		APawn* Pawn = Controller->GetPawn();
		if (Pawn && Controller->GetViewTarget() != Pawn)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] view target was '%s', not the pawn -- reclaiming it for '%s'."),
				Controller->GetViewTarget() ? *Controller->GetViewTarget()->GetName() : TEXT("<none>"),
				*Pawn->GetName());

			Controller->SetViewTarget(Pawn);
		}
	}

	AActor* ResolveViewActor(UWorld* World, APlayerController*& OutController)
	{
		OutController = World ? World->GetFirstPlayerController() : nullptr;
		if (!OutController)
		{
			return nullptr;
		}

		if (APawn* Pawn = OutController->GetPawn())
		{
			return Pawn;
		}

		return OutController->GetViewTarget();
	}

	/**
	 * What every dataset load must do once the data is resident, whatever regime it is.
	 *
	 * Shared rather than repeated because each of these three was a separately diagnosed failure and
	 * none of them is visible when it silently does not happen: a hijacked view target looks like dead
	 * WASD, the authored 120 deg FOV looks like a design choice, and dataset collision looks like a
	 * camera that refuses to enter the volume. A molecular load that skipped them would reintroduce all
	 * three on one regime only, which is the worst way to carry a bug.
	 */
	void ApplyPostLoadViewState(UWorld* World)
	{
		APlayerController* Controller = World ? World->GetFirstPlayerController() : nullptr;
		ReclaimViewTarget(Controller);

		if (Controller)
		{
			ApplyFieldOfView(Controller->GetViewTarget());
		}

		const int32 CollisionComponents = SetDatasetCollision(World, false);
		if (CollisionComponents > 0)
		{
			UE_LOG(LogTemp, Log, TEXT("[UnrealVis] collision disabled on %d dataset component(s) -- the camera flies through the data."),
				CollisionComponents);
		}

		// THE SELECTION FOLLOWS THE DATA. Measured 30 Jul 2026: loading the molecule left the readout
		// listing "Lumen GI (Disable)" while GI was on, because the selection had been applied to an
		// empty world and nothing re-ran it against the data that arrived afterwards. Which lever an
		// entry reaches is a function of the regime, so a dataset switch invalidates the whole
		// selection -- and levers set for the PREVIOUS regime survive it in silence, quietly attributing
		// one dataset's configuration to another dataset's numbers.
		//
		// Here rather than in the Blueprint because "call this after every load" is a rule that holds
		// only as long as everyone remembers it, and it had already been broken once by the time it was
		// written down. ReapplySelection is a no-op when nothing is selected.
		FString SelectionSummary;
		UOptimizationDispatchLib::ReapplySelection(World, SelectionSummary);
	}

	/**
	 * The structure the molecular regime means when no file is named.
	 *
	 * A wildcard, and it has to be: 8B0X ships as a multi-file pdb-bundle and no single file of it is
	 * the ribosome. The one the spawning Blueprint used (bundle2 alone) is one chain out of 26.
	 */
	const TCHAR* const DefaultMolecularStructure = TEXT("8b0x-pdb-bundle*.pdb");
}

int32 UDatasetLoaderLib::UnloadAllDatasets(UObject* WorldContextObject)
{
	UWorld* World = ResolveDatasetWorld(WorldContextObject);
	if (!World)
	{
		return 0;
	}

	int32 Removed = 0;

	// The molecular dataset is spawned, so it has to be destroyed; the other two are streamed, so
	// they are unloaded. Doing both unconditionally is what makes "one dataset at a time" true
	// regardless of which one was showing.
	for (TActorIterator<AActor> It(World); It; ++It)
	{
		if (It->FindComponentByClass<UAtomInstancer>())
		{
			It->Destroy();
			++Removed;
		}
	}

	SetSublevelResident(World, FindStreaming(World, EUnrealVisDataset::PointCloud), false);
	SetSublevelResident(World, FindStreaming(World, EUnrealVisDataset::NaniteSurface), false);

	// LEVERS GO WITH THE DATA THEY WERE SET AGAINST.
	//
	// Reported 31 Jul: end the simulation with Lumen GI (disable) selected, come back, and the card no
	// longer appears to do anything -- because GI was still off from the previous run, so switching it
	// off again changed nothing on screen. Only restarting the editor "fixed" it, which is the signature
	// of state that outlives the run: a CVar is process-wide, the run is not.
	//
	// Unloading is the moment that state stops having a subject. Doing it here rather than in the button
	// means every path out of a dataset -- the panel, the console, a benchmark -- leaves the engine at
	// the measurement baseline, and no run can inherit the previous one's configuration in silence.
	UOptimizationDispatchLib::ResetAllOptimizations(World);

	// The card describing the data goes with the data, by the same every-path argument.
	UDatasetInfoWidget::Hide();

	UE_LOG(LogTemp, Display, TEXT("[UnrealVis][dataset] unloaded (%d actor(s) destroyed); every "
		"optimization lever put back to the measurement baseline."), Removed);

	return Removed;
}

int32 UDatasetLoaderLib::CleanScene(UObject* WorldContextObject, bool bKeepSelection)
{
	const int32 Removed = UnloadAllDatasets(WorldContextObject);

	// Emptied AFTER the unload, never before: the unload's own reset writes through the dispatch, and an
	// already-empty selection is what makes that write a no-op instead of a re-add (see ClearSelection).
	if (!bKeepSelection)
	{
		UOptimizationDispatchLib::ClearSelection(WorldContextObject);
	}

	UE_LOG(LogTemp, Display, TEXT("[UnrealVis][dataset] scene cleaned: %d actor(s) destroyed, sublevels "
		"unloaded, levers at baseline, selection %s."),
		Removed, bKeepSelection ? TEXT("kept") : TEXT("dropped"));

	return Removed;
}

FDatasetLoadResult UDatasetLoaderLib::LoadDataset(UObject* WorldContextObject, EUnrealVisDataset Dataset, bool bFrameCamera)
{
	// The molecular regime is not a sublevel, so it does not share a single line of the streaming path.
	// Delegating rather than branching keeps ONE entry point for "make this dataset the resident one",
	// which is what lets the panel, the console and a benchmark script drive the same code.
	if (Dataset == EUnrealVisDataset::Molecular)
	{
		return LoadMolecular(WorldContextObject, DefaultMolecularStructure, bFrameCamera);
	}

	FDatasetLoadResult Result;
	Result.Dataset = Dataset;

	UWorld* World = ResolveDatasetWorld(WorldContextObject);
	if (!World)
	{
		Result.Note = TEXT("no world context");
		return Result;
	}

	const double StartSeconds = FPlatformTime::Seconds();

	Result.ActorsRemoved = UnloadAllDatasets(WorldContextObject);

	if (Dataset == EUnrealVisDataset::PointCloud || Dataset == EUnrealVisDataset::NaniteSurface)
	{
		ULevelStreaming* Streaming = FindStreaming(World, Dataset);
		if (!Streaming)
		{
			// Named rather than silently ignored: this is what a missing sublevel looks like, and
			// without the message it is indistinguishable from "the dataset is empty".
			Result.Note = FString::Printf(
				TEXT("sublevel '%s' is not a streaming level of this world -- add it in Window > Levels with the Blueprint streaming method"),
				*StreamingLevelFor(Dataset).ToString());
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] %s"), *Result.Note);
			return Result;
		}

		SetSublevelResident(World, Streaming, true);

		if (!Streaming->IsLevelVisible())
		{
			Result.Note = FString::Printf(TEXT("sublevel '%s' did not become visible"), *StreamingLevelFor(Dataset).ToString());
			return Result;
		}
	}
	// Molecular needs no load here: unloading the others is the whole job, and the existing UI
	// path parses the .pdb and spawns it. This library deliberately does not duplicate that.

	Result.LoadMilliseconds = (float)((FPlatformTime::Seconds() - StartSeconds) * 1000.0);
	Result.bLoaded = true;

	// Unconditional, not only when framing: a benchmark that holds a fixed pose (bFrameCamera=false)
	// still must not end up rendering from a camera the sublevel brought with it, nor silently render
	// at the authored 120 deg while the rest of the session renders at 65.
	ApplyPostLoadViewState(World);

	const FBox Bounds = ComputeDatasetBounds(World);
	if (Bounds.IsValid)
	{
		Result.BoundsOrigin = Bounds.GetCenter();
		Result.BoundsExtent = Bounds.GetExtent();
	}

	if (bFrameCamera && Bounds.IsValid)
	{
		// The point cloud opens at street level, not at the framing pose.
		//
		// Framing derives its distance from the sphere circumscribing the bounds, and on a tile
		// ~125 000 uu across that puts the eye far enough above the data to read as an aerial photo:
		// a facade seen from there is a few pixels of roof, so the regime whose whole point is that
		// the camera sits INSIDE the data opens by showing the one view where it does not. CAM_Street
		// is the authored pose the culling numbers of §C/§F/§G were measured from, so the first frame
		// a user sees is also the view those results describe.
		//
		// Only the LOAD pose. A measured run passes bFrameCamera=false and never reaches this branch,
		// and the ablation resolves its own pose (AblationRunner.cpp:313) -- the two must not be tied
		// together, because a load convenience that moved a measurement pose would silently change
		// what the numbers mean.
		bool bPosed = false;
		if (Dataset == EUnrealVisDataset::PointCloud)
		{
			static const FName StreetPoseNames[] = { TEXT("CAM_Street"), TEXT("Cam_Street"), TEXT("CAM_STREET") };
			for (const FName& PoseName : StreetPoseNames)
			{
				if (JumpToCamera(WorldContextObject, PoseName))
				{
					bPosed = true;
					break;
				}
			}

			if (!bPosed)
			{
				UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] CAM_Street not found in the point-cloud sublevel "
					"-- opening at the overview framing instead."));
			}
		}

		if (!bPosed)
		{
			FrameLoadedDataset(WorldContextObject);
		}
		else
		{
			// The pose comes from the camera; the SPEED still has to come from the data.
			//
			// Deriving it lived inside FrameLoadedDataset, which the jump above skips, so since the
			// street pose landed the pawn has been flying at the authored FloatingPawnMovement default
			// -- 1200 uu/s, 240 at the keys, on a tile 125 000 uu across, about nine minutes to cross
			// the data. Read back from a session log rather than reasoned about: MaxSpeed after a load
			// was exactly the component default, which no derivation can produce.
			//
			// Speed only. The pose stays the camera's, and a measured run never reaches this branch.
			APlayerController* PoseController = nullptr;
			AActor* PoseViewActor = ResolveViewActor(World, PoseController);
			const float Radius = FMath::Max((float)Bounds.GetExtent().Size(), 1.f);

			// Outside the macro: Shipping's UE_LOG does not evaluate its arguments, and in the study
			// package the speed stayed at the 240 uu/s default on a 1 km tile (20 Oct 2026).
			const float FlySpeed = ApplyFlySpeed(PoseViewActor, Radius);
			UE_LOG(LogTemp, Log, TEXT("[UnrealVis] posed at the authored camera; fly speed derived from the data: %.0f uu/s at the keys."),
				FlySpeed);
		}
	}

	Result.Note = FString::Printf(TEXT("%s loaded in %.0f ms (%d actor(s) removed)"),
		DatasetLabel(Dataset), Result.LoadMilliseconds, Result.ActorsRemoved);

	UE_LOG(LogTemp, Log, TEXT("[UnrealVis] %s | bounds extent (%.0f, %.0f, %.0f)"),
		*Result.Note, Result.BoundsExtent.X, Result.BoundsExtent.Y, Result.BoundsExtent.Z);

	UDatasetInfoWidget::ShowForLoad(WorldContextObject, Result);

	return Result;
}

FDatasetLoadResult UDatasetLoaderLib::LoadMolecular(UObject* WorldContextObject, const FString& FileOrWildcard,
	bool bFrameCamera, const FString& ColourMode)
{
	FDatasetLoadResult Result;
	Result.Dataset = EUnrealVisDataset::Molecular;

	UWorld* World = ResolveDatasetWorld(WorldContextObject);
	if (!World)
	{
		Result.Note = TEXT("no world context");
		return Result;
	}

	// Resolved BEFORE anything is destroyed. A wildcard that matches nothing is a typo in a list entry,
	// and unloading first would answer it by emptying the screen -- which reads as "the dataset loaded
	// and it is empty" rather than "that name matches no file".
	const FString Directory = FPaths::ProjectDir() / TEXT("Data/Molecular");

	// THE CALLER MAY HAND US A FULL PATH. The UI list stores absolute paths, not file names, so
	// prefixing the directory unconditionally produced ".../Data/Molecular/C:/.../Data/Molecular/1equ.pdb"
	// -- a path that cannot be opened, reported as "no usable ATOM/HETATM records", which reads as a
	// broken FILE rather than a broken PATH. 8B0X hid the bug by accident: its bundle branch rebuilds the
	// name from the basename, so it washed the prefix out on the way through.
	// Reducing to the file name is right for both: this loader owns one directory, and a caller naming a
	// file somewhere else is asking for something this function does not offer.
	const FString Requested = FPaths::GetCleanFilename(FileOrWildcard);

	TArray<FString> Files;
	if (Requested.Contains(TEXT("*")) || Requested.Contains(TEXT("?")))
	{
		// SUBDIRECTORIES TOO. A multi-file structure is ONE dataset but N rows in a list populated from
		// disk, and the extra rows all load the same thing -- so the parts that are not the entry point
		// live in a subfolder to keep the list honest. The structure must still load whole, which it can
		// only do if the search follows them there.
		IFileManager::Get().FindFilesRecursive(Files, *Directory, *Requested,
			/*Files=*/true, /*Directories=*/false, /*bClearFileNames=*/false);

		// Deliberately out of scope, not merely unlisted: `unused/` holds structures the paper does not
		// describe, and a wildcard must not quietly drag them back in.
		Files.RemoveAll([](const FString& Path)
		{
			return Path.Replace(TEXT("\\"), TEXT("/")).Contains(TEXT("/unused/"));
		});

		// Sorted so bundle1 precedes bundle2: the chain-id prefix is derived from the filename, but the
		// instance order is the load order, and a figure caption that cites instance counts per file
		// must not depend on what the file system happened to return first.
		Files.Sort();
	}
	else if (!Requested.IsEmpty())
	{
		Files.Add(Directory / Requested);
	}

	if (Files.Num() == 0)
	{
		Result.Note = FString::Printf(TEXT("no .pdb matches '%s' in %s -- nothing was unloaded"),
			*Requested, *Directory);
		UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] %s"), *Result.Note);
		return Result;
	}

	// A BUNDLE THAT RESOLVES TO ONE FILE IS A HALF STRUCTURE, AND A HALF STRUCTURE LOOKS FINE.
	// This is the failure this loader has to be loud about. The bundle split exists because the entry
	// exceeds the 99,999-atom ceiling of the legacy format, so any single part is by construction an
	// arbitrary fraction -- for 8B0X, bundle2 alone is 85,443 of 140,046 atoms and 26 of 53 chains. It
	// renders, it frames, it colours, it reports a load time: nothing about the picture says it is a
	// fragment. Every per-atom measurement taken against it is then quietly wrong by ~40 %, which is
	// exactly how a published number goes bad. So the check is on the PATTERN, not on the count: if the
	// caller asked for a bundle and the disk yielded one part, say so at Error and put it in the Note
	// the panel shows, rather than trusting anyone to notice that "1/1" should have read "2/2".
	const bool bWantsBundle = Requested.Contains(TEXT("bundle")) && Requested.Contains(TEXT("*"));
	if (bWantsBundle && Files.Num() < 2)
	{
		UE_LOG(LogTemp, Error,
			TEXT("[UnrealVis] INCOMPLETE STRUCTURE: '%s' is a multi-part bundle but only %d part was found "
				 "under %s (searched recursively, '/unused/' excluded). What loads is a FRACTION of the "
				 "entry -- do not measure against it. Check that every part sits under that directory."),
			*Requested, Files.Num(), *Directory);
	}

	const double StartSeconds = FPlatformTime::Seconds();

	// One dataset at a time, always -- including the previous molecule. Its instances, its per-atom
	// scalar and its legend are all indexed by instance, so they have to die together or the band
	// would re-align onto a different structure and still look entirely plausible.
	Result.ActorsRemoved = UnloadAllDatasets(WorldContextObject);

	if (GNextMoleculeAsSpheres)
	{
		GNextMoleculeAsSpheres = false;
		if (IConsoleVariable* Sphere = IConsoleManager::Get().FindConsoleVariable(TEXT("unrealvis.SphereBaseline")))
		{
			Sphere->Set(1, ECVF_SetByConsole);
		}
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis][dataset] this molecule is built from sphere meshes, as requested."));
	}

	// A bare actor carrying the instancer, spawned rather than authored: everything the molecule needs
	// (quad mesh, impostor material, sphere-baseline pair) is resolved by UAtomInstancer's own
	// constructor, so a Blueprint adds nothing here except a second place for the presentation to drift.
	FActorSpawnParameters SpawnParameters;
	SpawnParameters.Name = TEXT("UnrealVis_Molecule");
	SpawnParameters.NameMode = FActorSpawnParameters::ESpawnActorNameMode::Requested;
	SpawnParameters.ObjectFlags = RF_Transient;

	AActor* Carrier = World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, SpawnParameters);
	if (!Carrier)
	{
		Result.Note = TEXT("could not spawn the molecule carrier actor");
		return Result;
	}

	UAtomInstancer* Instancer = NewObject<UAtomInstancer>(Carrier, UAtomInstancer::StaticClass(), TEXT("AtomInstancer"));
	Carrier->SetRootComponent(Instancer);
	Carrier->AddInstanceComponent(Instancer);

	// RegisterAllComponents, NOT Instancer->RegisterComponent().
	//
	// The two HierarchicalISMs that actually draw are subobjects of the INSTANCER, not of the actor:
	// UAtomInstancer's constructor makes them with CreateDefaultSubobject and attaches them with
	// SetupAttachment. Registering the instancer alone registers exactly one component and leaves both
	// ISMs unregistered -- and an unregistered ISM accepts instances, reports its counts, and yields
	// correct bounds, while submitting nothing to the renderer. So the load "succeeds" in every number
	// it prints and puts nothing on screen, with the camera dutifully framed on geometry that does not
	// render. Measured 30 Jul 2026: that is exactly what happened.
	//
	// The actor's registration path is the one that walks OwnedComponents, and the ISMs are in there
	// (UActorComponent::PostInitProperties resolves its owner with GetTypedOuter<AActor>, which climbs
	// through the instancer to the carrier). Components already registered are skipped, so this is safe
	// on an actor the spawn has already been through.
	Carrier->RegisterAllComponents();

	int32 FilesLoaded = 0;
	for (int32 FileIndex = 0; FileIndex < Files.Num(); ++FileIndex)
	{
		FString Info;
		// bAppend from the second file on: that is how a multi-file bundle becomes ONE structure.
		// Waters excluded (8,092 records of pure occlusion on this bundle), HETATM kept (on a ribosome
		// the Mg2+ and K+ ions are structural).
		// Files already hold full paths -- FindFilesRecursive returns them that way, and the single-file
		// branch above builds one. Joining the directory again is the very bug this block just fixed.
		if (Instancer->LoadFromPdb(Files[FileIndex], Info, /*VdwFraction=*/1.f,
			/*UuPerAngstrom=*/0.f, /*bIncludeWater=*/false, /*bIncludeHetatm=*/true, /*bAppend=*/FileIndex > 0))
		{
			++FilesLoaded;
		}
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis] molecular [%d/%d] %s"), FileIndex + 1, Files.Num(), *Info);
	}

	int32 VisibleAtoms = 0, TotalAtoms = 0;
	Instancer->GetAtomCounts(VisibleAtoms, TotalAtoms);
	Result.PrimitiveCount = TotalAtoms;

	if (TotalAtoms == 0)
	{
		Carrier->Destroy();
		Result.Note = FString::Printf(TEXT("%d file(s) matched '%s' but yielded no usable ATOM/HETATM records"),
			Files.Num(), *Requested);
		UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] %s"), *Result.Note);
		return Result;
	}

	// Colouring. A refusal here is a statement about the STRUCTURE, not a failed load: ColourBySubunit
	// measures the lobe separation against the within-lobe spread and declines when the structure does
	// not separate, rather than painting it in two arbitrary colours. The CPK colours the parse already
	// wrote stay on screen in that case, so the molecule is never left unencoded -- and the reason
	// travels back in Note instead of into a log nobody has open in Standalone.
	FString ColourInfo;
	const FString Mode = ColourMode.ToLower();
	bool bColoured = false;
	if (Mode == TEXT("chain"))
	{
		bColoured = Instancer->ColourByChain(ColourInfo);
	}
	else if (Mode == TEXT("element") || Mode == TEXT("cpk"))
	{
		bColoured = Instancer->ColourByElement(ColourInfo);
	}
	else
	{
		bColoured = Instancer->ColourBySubunit(ColourInfo);
	}

	Result.LoadMilliseconds = (float)((FPlatformTime::Seconds() - StartSeconds) * 1000.0);
	Result.bLoaded = true;

	ApplyPostLoadViewState(World);

	// The MEASURED bounding sphere, never the component bounds. Every impostor instance carries the
	// engine Plane, whose own half-extent is 50 uu against a ~1.6 uu atom, so the component bounds are
	// inflated by ~50 uu on two axes and framing on them leaves a wide empty margin. On this regime
	// that margin is the expensive kind: how much of the frame the structure fills is the only lever
	// besides resolution on how many pixels one atom gets, and that is what decides whether the van der
	// Waals surface reads as a surface at all.
	FVector Centre = FVector::ZeroVector;
	float Radius = 0.f;
	if (Instancer->GetMolecularSphere(Centre, Radius) && Radius > 0.f)
	{
		Result.BoundsOrigin = Centre;
		// FrameBounds frames the sphere circumscribing the box it is given, which is the right rule for
		// an arbitrary box and sqrt(3) too large for a globular one. Handing over the cube whose
		// circumscribing sphere IS the measured sphere cancels that exactly.
		Result.BoundsExtent = FVector(Radius / FMath::Sqrt(3.f));

		if (bFrameCamera)
		{
			// 0.95 keeps the silhouette off the frame edge; 10 deg because a ribosome is looked at, not
			// flown over, and the two subunits separate on a near-level view.
			FrameBounds(WorldContextObject, Result.BoundsOrigin, Result.BoundsExtent, /*FillFraction=*/0.95f, /*PitchDegrees=*/10.f);
		}
	}

	Result.Note = FString::Printf(
		TEXT("molecular: %d atoms from %d/%d file(s) matching '%s' in %.0f ms, space-filling (vdW 100 %%), %s"),
		TotalAtoms, FilesLoaded, Files.Num(), *Requested, Result.LoadMilliseconds,
		bColoured ? *ColourInfo : *FString::Printf(TEXT("CPK colours kept -- %s"), *ColourInfo));

	if (bWantsBundle && Files.Num() < 2)
	{
		Result.Note += TEXT(" | INCOMPLETE: one part of a multi-part bundle -- this is a FRACTION of the structure.");
	}

	// THE SUBMISSION CHECK. Every number above can be right while the screen stays empty, because an
	// unregistered ISM accepts instances, counts them and bounds them without ever submitting a draw.
	// Counting atoms therefore does not answer "is it on screen"; asking the component whether the
	// renderer knows about it does. It is one line, and without it the failure mode is a load that
	// reports success into an empty frame -- which is the one class of bug this project keeps paying for.
	const UHierarchicalInstancedStaticMeshComponent* AtomIsm = Instancer->AtomISM;
	const bool bDrawable = AtomIsm && AtomIsm->IsRegistered() && AtomIsm->GetStaticMesh() != nullptr;
	if (!bDrawable)
	{
		Result.Note += FString::Printf(
			TEXT(" | NOT DRAWABLE: atom ISM registered=%s, mesh=%s, material=%s -- the atoms exist and "
				 "nothing will render."),
			(AtomIsm && AtomIsm->IsRegistered()) ? TEXT("yes") : TEXT("NO"),
			(AtomIsm && AtomIsm->GetStaticMesh()) ? *AtomIsm->GetStaticMesh()->GetName() : TEXT("NONE"),
			(AtomIsm && AtomIsm->GetMaterial(0)) ? *AtomIsm->GetMaterial(0)->GetName() : TEXT("NONE"));
		UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] %s"), *Result.Note);
	}

	UE_LOG(LogTemp, Log, TEXT("[UnrealVis] %s | bounding sphere radius %.1f uu, camera framed on centre (%.0f, %.0f, %.0f)"),
		*Result.Note, Radius, Centre.X, Centre.Y, Centre.Z);

	UDatasetInfoWidget::ShowForLoad(WorldContextObject, Result, Requested);

	return Result;
}

FDatasetLoadResult UDatasetLoaderLib::LoadDatasetByName(UObject* WorldContextObject, const FString& EntryName,
	bool bFrameCamera)
{
	const FString Entry = EntryName.TrimStartAndEnd();
	const FString Lower = Entry.ToLower();

	// Streamed regimes first: they are named by label, never by file, so a match here is unambiguous.
	if (Lower.Contains(TEXT("lidar")) || Lower.Contains(TEXT("point")))
	{
		return LoadDataset(WorldContextObject, EUnrealVisDataset::PointCloud, bFrameCamera);
	}
	if (Lower.Contains(TEXT("ct_iso")) || Lower.Contains(TEXT("xct")) || Lower.Contains(TEXT("nightmare"))
		|| Lower.Contains(TEXT("isosurface")) || Lower == TEXT("ct"))
	{
		return LoadDataset(WorldContextObject, EUnrealVisDataset::NaniteSurface, bFrameCamera);
	}
	if (Lower.IsEmpty() || Lower == TEXT("molecular"))
	{
		return LoadMolecular(WorldContextObject, DefaultMolecularStructure, bFrameCamera);
	}

	// A .pdb entry. If it is one file of a pdb-BUNDLE, the row names a fragment of a structure, and the
	// only sensible reading of clicking it is "load the structure this belongs to": the bundle format
	// exists because the entry exceeds the 99,999-atom limit of the legacy PDB format, so the split is an
	// artefact of the file format and never a scientific unit. Loading the clicked file alone is what
	// showed one chain out of 26.
	//
	// Rewritten by trimming the digits after "bundle" and putting a wildcard there, so it works for any
	// bundled entry rather than for the one we happen to ship.
	FString Resolved = Entry;
	const FString Base = FPaths::GetBaseFilename(Entry);
	const int32 BundleWordAt = Base.ToLower().Find(TEXT("bundle"), ESearchCase::CaseSensitive, ESearchDir::FromEnd);

	if (BundleWordAt != INDEX_NONE)
	{
		const int32 SuffixAt = BundleWordAt + 6; // past "bundle"

		// Rewrite only when what follows "bundle" is digits and nothing else: "bundle" appearing inside
		// some other word, or followed by more name, is not a bundle index and must be left alone.
		bool bIndexSuffix = SuffixAt < Base.Len();
		for (int32 i = SuffixAt; i < Base.Len() && bIndexSuffix; ++i)
		{
			bIndexSuffix = FChar::IsDigit(Base[i]);
		}

		if (bIndexSuffix)
		{
			Resolved = Base.Left(SuffixAt) + TEXT("*.pdb");
			UE_LOG(LogTemp, Display,
				TEXT("[UnrealVis] '%s' is one file of a pdb-bundle -- loading the whole structure as '%s'."),
				*Entry, *Resolved);
		}
	}

	return LoadMolecular(WorldContextObject, Resolved, bFrameCamera);
}

EUnrealVisDataset UDatasetLoaderLib::GetLoadedDataset(UObject* WorldContextObject)
{
	UWorld* World = ResolveDatasetWorld(WorldContextObject);
	if (!World)
	{
		return EUnrealVisDataset::None;
	}

	if (IsSublevelVisible(World, EUnrealVisDataset::PointCloud))
	{
		return EUnrealVisDataset::PointCloud;
	}

	if (IsSublevelVisible(World, EUnrealVisDataset::NaniteSurface))
	{
		return EUnrealVisDataset::NaniteSurface;
	}

	for (TActorIterator<AActor> It(World); It; ++It)
	{
		if (It->FindComponentByClass<UAtomInstancer>())
		{
			return EUnrealVisDataset::Molecular;
		}
	}

	return EUnrealVisDataset::None;
}

bool UDatasetLoaderLib::GetDatasetBounds(UObject* WorldContextObject, FVector& OutOrigin, FVector& OutExtent)
{
	OutOrigin = FVector::ZeroVector;
	OutExtent = FVector::ZeroVector;

	const FBox Bounds = ComputeDatasetBounds(ResolveDatasetWorld(WorldContextObject));
	if (!Bounds.IsValid)
	{
		return false;
	}

	OutOrigin = Bounds.GetCenter();
	OutExtent = Bounds.GetExtent();
	return true;
}

bool UDatasetLoaderLib::FrameLoadedDataset(UObject* WorldContextObject, float FillFraction, float PitchDegrees,
	float YawDegrees)
{
	const FBox Bounds = ComputeDatasetBounds(ResolveDatasetWorld(WorldContextObject));
	if (!Bounds.IsValid)
	{
		return false;
	}

	return FrameBounds(WorldContextObject, Bounds.GetCenter(), Bounds.GetExtent(), FillFraction, PitchDegrees, YawDegrees);
}

bool UDatasetLoaderLib::FrameBounds(UObject* WorldContextObject, FVector Origin, FVector Extent,
	float FillFraction, float PitchDegrees, float YawDegrees)
{
	UWorld* World = ResolveDatasetWorld(WorldContextObject);
	const FBox Bounds(Origin - Extent, Origin + Extent);
	if (!Bounds.IsValid || Extent.IsNearlyZero())
	{
		return false;
	}

	APlayerController* Controller = nullptr;
	AActor* ViewActor = ResolveViewActor(World, Controller);
	if (!ViewActor || !Controller)
	{
		return false;
	}

	// Framing an actor the camera is not looking through would move nothing visible.
	ReclaimViewTarget(Controller);

	// Before the distance is computed, not after: the framing distance is a function of the FOV, so
	// correcting the FOV afterwards would leave the camera at a distance framed for a wider lens.
	const float AppliedFov = ApplyFieldOfView(ViewActor);

	// Distance from the bounding SPHERE and the FOV, never a constant: the CT isosurface and a city
	// tile differ by orders of magnitude, so any fixed distance frames one and loses the other.
	//
	// The value just applied wins over PlayerCameraManager::GetFOVAngle(), which still reports the
	// PREVIOUS frame's angle at this point (the manager updates on tick, after this call). Trusting
	// it here would frame every dataset for the old 120 deg lens and place the camera too far back --
	// the setting would have been applied and the geometry would still be wrong.
	const float Radius = FMath::Max((float)Bounds.GetExtent().Size(), 1.f);
	const float FovDegrees = AppliedFov > 0.f
		? AppliedFov
		: (Controller->PlayerCameraManager ? Controller->PlayerCameraManager->GetFOVAngle() : 90.f);
	const float HalfFovRadians = FMath::DegreesToRadians(FMath::Clamp(FovDegrees, 10.f, 170.f) * 0.5f);

	// The FOV a camera reports is HORIZONTAL. On any viewport wider than it is tall the vertical field
	// is narrower, and framing on the horizontal one puts the camera too close: the dataset overflows
	// top and bottom while the numbers claim it fits. Measured 29 Jul on 1423x889 (aspect 1.60): the
	// vertical field is 43.3 deg against 65 deg horizontal, the distance came out 53 % short, and
	// MolDiag read back "structure fills 124 % of frame height" with the structure visibly clipped.
	// This affected EVERY automatic framing, on all three regimes, not only the molecular one.
	float Aspect = 16.f / 9.f;
	if (GEngine && GEngine->GameViewport)
	{
		FVector2D ViewportSize;
		GEngine->GameViewport->GetViewportSize(ViewportSize);
		if (ViewportSize.X > 0.f && ViewportSize.Y > 0.f)
		{
			Aspect = (float)(ViewportSize.X / ViewportSize.Y);
		}
	}
	// tan(halfVertical) = tan(halfHorizontal) / aspect. The narrower of the two is what actually clips.
	const float HalfVerticalRadians = FMath::Atan(FMath::Tan(HalfFovRadians) / FMath::Max(Aspect, KINDA_SMALL_NUMBER));
	const float LimitingHalfAngle = FMath::Min(HalfFovRadians, HalfVerticalRadians);

	const float Distance = (Radius / FMath::Max(FMath::Sin(LimitingHalfAngle), KINDA_SMALL_NUMBER))
		* FMath::Max(FillFraction, 0.05f);

	// The existing yaw is kept unless one is asked for: a dataset switch that also spins the view costs
	// the user their bearings for no benefit, so the default stays put. A figure is the other case --
	// its caption has to name the pose that rendered it, and a yaw inherited from wherever the mouse
	// was left is not a pose that can be cited or repeated.
	const FRotator Current = Controller->GetControlRotation();
	const float Yaw = (YawDegrees > KeepCurrentYaw * 0.5f) ? YawDegrees : Current.Yaw;
	const FRotator LookRotation(-FMath::Abs(PitchDegrees), Yaw, 0.f);
	const FVector NewLocation = Bounds.GetCenter() - LookRotation.Vector() * Distance;

	ViewActor->SetActorLocation(NewLocation, false, nullptr, ETeleportType::TeleportPhysics);
	Controller->SetControlRotation(LookRotation);

	// Same reasoning as the distance: a constant that suits one dataset is wrong for the others.
	const float EffectiveSpeed = ApplyFlySpeed(ViewActor, Radius);

	// The pose is printed in the form that reproduces it, because this is what a caption has to carry.
	UE_LOG(LogTemp, Log, TEXT("[UnrealVis] framed dataset: radius %.0f uu, fov %.1f deg horizontal / %.1f vertical (aspect %.2f) -> distance %.0f uu, fly %.0f uu/s"),
		Radius, FovDegrees, FMath::RadiansToDegrees(HalfVerticalRadians) * 2.f, Aspect, Distance, EffectiveSpeed);
	UE_LOG(LogTemp, Log, TEXT("[UnrealVis] pose: fill %.2f, pitch %.1f, yaw %.1f -> `unrealvis.FrameDataset %.2f %.1f %.1f`"),
		FillFraction, FMath::Abs(PitchDegrees), Yaw, FillFraction, FMath::Abs(PitchDegrees), Yaw);

	return true;
}

float UDatasetLoaderLib::GetFlySpeed(UObject* WorldContextObject)
{
	UWorld* World = ResolveDatasetWorld(WorldContextObject);
	if (!World)
	{
		return 0.f;
	}

	APlayerController* Controller = nullptr;
	APawn* Pawn = Cast<APawn>(ResolveViewActor(World, Controller));
	UFloatingPawnMovement* Movement = Pawn ? Pawn->FindComponentByClass<UFloatingPawnMovement>() : nullptr;

	return Movement ? Movement->MaxSpeed * AxisScaleFromConfig : 0.f;
}

float UDatasetLoaderLib::GetFlySpeedScale()
{
	return GFlySpeedScale;
}

bool UDatasetLoaderLib::JumpToCamera(UObject* WorldContextObject, FName CameraActorName)
{
	UWorld* World = ResolveDatasetWorld(WorldContextObject);
	if (!World)
	{
		return false;
	}

	// THE LABELS ARE NOT THE NAMES, AND ONLY THE NAMES ARE COOKED.
	//
	// Found 2 Oct on a packaged build: the point cloud opened at the overview framing, three times
	// "no CameraActor named 'CAM_Street'", while every editor session had logged "jumped to camera". The
	// poses were labelled in the Outliner and never renamed, so the objects are still CameraActor_N and
	// the label is editor-only data that the cook drops. Read from the editor with
	// `getall CameraActor ActorLabel` on Level_LiDAR. The level is part of the key because the names are
	// not unique across levels: Level_1 has its own CameraActor_0.
	//
	// If a pose is re-created or renamed in the editor this table goes stale silently in the editor and
	// loudly in the package -- re-read it with the same command.
	struct FCookedPoseName { const TCHAR* Label; const TCHAR* Level; const TCHAR* Object; };
	static const FCookedPoseName CookedPoseNames[] =
	{
		{ TEXT("CAM_Street"),   TEXT("Level_LiDAR"), TEXT("CameraActor_1") },
		{ TEXT("CAM_Hero"),     TEXT("Level_LiDAR"), TEXT("CameraActor_0") },
		{ TEXT("CAM_Overview"), TEXT("Level_LiDAR"), TEXT("CameraActor_3") },
	};

	const FCookedPoseName* CookedAlias = nullptr;
	for (const FCookedPoseName& Alias : CookedPoseNames)
	{
		if (CameraActorName.ToString().Equals(Alias.Label, ESearchCase::IgnoreCase))
		{
			CookedAlias = &Alias;
			break;
		}
	}

	for (TActorIterator<ACameraActor> It(World); It; ++It)
	{
		// GetActorLabel is WITH_EDITOR only: the World Outliner label is authoring data and is not
		// cooked, so a packaged run can match the object's FName and nothing else -- hence the alias
		// table above.
		bool bNameMatches = It->GetFName() == CameraActorName;
#if WITH_EDITOR
		bNameMatches = bNameMatches || It->GetActorLabel() == CameraActorName.ToString();
#endif
		if (!bNameMatches && CookedAlias && It->GetFName() == FName(CookedAlias->Object))
		{
			const ULevel* Level = It->GetLevel();
			bNameMatches = Level && Level->GetOutermost()->GetName().EndsWith(CookedAlias->Level);
		}
		if (bNameMatches)
		{
			APlayerController* Controller = nullptr;
			AActor* ViewActor = ResolveViewActor(World, Controller);
			if (!ViewActor || !Controller)
			{
				return false;
			}

			ViewActor->SetActorLocation(It->GetActorLocation(), false, nullptr, ETeleportType::TeleportPhysics);
			Controller->SetControlRotation(It->GetActorRotation());

			UE_LOG(LogTemp, Log, TEXT("[UnrealVis] jumped to camera '%s'."), *CameraActorName.ToString());
			return true;
		}
	}

	UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] no CameraActor named '%s' in this world."), *CameraActorName.ToString());
	return false;
}

// ---------------------------------------------------------------------------------------------
// Console access. The dataset switch has to be drivable without the UI: a benchmark run scripted
// from the console must be able to put the world in the same state the panel would, or the panel
// and the ablation stop exercising the same code path -- which is the defect §A3 exists to remove.
// ---------------------------------------------------------------------------------------------

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GLoadDatasetCommand(
	TEXT("unrealvis.LoadDataset"),
	TEXT("Make one dataset resident and frame the camera on it. Args: <molecular|lidar|ct|none> [frame 0|1] "
		 "[pdb file or wildcard, molecular only -- default 8b0x-pdb-bundle*.pdb] [sphere: build the atoms as "
		 "sphere meshes instead of impostors, molecular only]"),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		if (Args.Num() < 1)
		{
			Ar.Logf(TEXT("[UnrealVis] usage: unrealvis.LoadDataset <molecular|lidar|ct|none> [frame 0|1] [pdb file|wildcard]"));
			return;
		}

		EUnrealVisDataset Dataset = EUnrealVisDataset::None;
		if (Args[0].Equals(TEXT("molecular"), ESearchCase::IgnoreCase))		Dataset = EUnrealVisDataset::Molecular;
		else if (Args[0].Equals(TEXT("lidar"), ESearchCase::IgnoreCase))	Dataset = EUnrealVisDataset::PointCloud;
		else if (Args[0].Equals(TEXT("ct"), ESearchCase::IgnoreCase))		Dataset = EUnrealVisDataset::NaniteSurface;
		else if (!Args[0].Equals(TEXT("none"), ESearchCase::IgnoreCase))
		{
			Ar.Logf(TEXT("[UnrealVis] unknown dataset '%s'. Known: molecular lidar ct none"), *Args[0]);
			return;
		}

		const bool bFrame = Args.Num() < 2 || FCString::Atoi(*Args[1]) != 0;

		// Fourth argument, molecular only: `sphere` builds the atoms as sphere meshes (see GNextMoleculeAsSpheres).
		GNextMoleculeAsSpheres = Dataset == EUnrealVisDataset::Molecular && Args.Num() > 3
			&& Args[3].Equals(TEXT("sphere"), ESearchCase::IgnoreCase);

		// Naming a structure is molecular-only on purpose: the other two regimes ARE their level, so a
		// third argument there would look like a choice that exists and be silently ignored.
		const FDatasetLoadResult Result = (Dataset == EUnrealVisDataset::Molecular && Args.Num() > 2)
			? UDatasetLoaderLib::LoadMolecular(World, Args[2], bFrame)
			: UDatasetLoaderLib::LoadDataset(World, Dataset, bFrame);
		GNextMoleculeAsSpheres = false;

		Ar.Logf(TEXT("[UnrealVis] %s"), *Result.Note);
	}));

// The authored poses were reachable only from C++ until now, which is why every runner carries its own
// copy of the CAM_Street lookup and why a figure taken "at street level" could not be reproduced from
// the console. The pose is part of the identity of a measurement (§C.3: the same lever reads 2.96x from
// the street and 1.00x from above), so it needs to be as easy to set as the levers it qualifies.
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GJumpToCameraCommand(
	TEXT("unrealvis.Camera"),
	TEXT("Jump the view to an authored camera actor. Args: <actor name>, e.g. CAM_Street. "
		 "Reports whether it was found -- a pose that silently did not happen invalidates whatever follows."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		if (Args.Num() < 1)
		{
			Ar.Logf(TEXT("[UnrealVis] usage: unrealvis.Camera <actor name>   (e.g. CAM_Street)"));
			return;
		}

		const FName Wanted(*Args[0]);
		if (UDatasetLoaderLib::JumpToCamera(World, Wanted))
		{
			Ar.Logf(TEXT("[UnrealVis] camera: jumped to '%s'."), *Args[0]);
			return;
		}

		// Names the alternatives rather than only the failure: on this project the same pose exists
		// under three spellings, and "not found" without a list sends the operator to the outliner.
		TArray<FString> Available;
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			const FString Name = It->GetName();
			if (Name.Contains(TEXT("CAM")) || Name.Contains(TEXT("Cam")))
			{
				Available.Add(Name);
			}
		}
		Ar.Logf(TEXT("[UnrealVis] camera: '%s' not found. Candidates in this world: %s"),
			*Args[0], Available.Num() ? *FString::Join(Available, TEXT(", ")) : TEXT("(none)"));
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GCleanSceneCommand(
	TEXT("unrealvis.Clean"),
	TEXT("End the run without leaving the application: unload every dataset, drop the optimization "
		 "selection, put every lever back to the measurement baseline. Args: [keep selection 0|1]"),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		const bool bKeep = Args.Num() > 0 && FCString::Atoi(*Args[0]) != 0;
		const int32 Removed = UDatasetLoaderLib::CleanScene(World, bKeep);
		Ar.Logf(TEXT("[UnrealVis] scene cleaned (%d actor(s) destroyed, selection %s)."),
			Removed, bKeep ? TEXT("kept") : TEXT("dropped"));
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GFrameDatasetCommand(
	TEXT("unrealvis.FrameDataset"),
	TEXT("Frame the camera on whatever dataset is loaded. Args: [fill fraction, default 1.0] [pitch degrees, default 25] [yaw degrees, default = keep the current one]"),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		const float Fill = Args.Num() > 0 ? FCString::Atof(*Args[0]) : 1.f;
		const float Pitch = Args.Num() > 1 ? FCString::Atof(*Args[1]) : 25.f;
		const float Yaw = Args.Num() > 2 ? FCString::Atof(*Args[2]) : UDatasetLoaderLib::KeepCurrentYaw;

		if (!UDatasetLoaderLib::FrameLoadedDataset(World, Fill, Pitch, Yaw))
		{
			Ar.Logf(TEXT("[UnrealVis] nothing to frame -- no dataset loaded."));
		}
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GFlySpeedCommand(
	TEXT("unrealvis.FlySpeed"),
	TEXT("Camera fly speed in uu/s as felt at the keyboard. Args: <uu/s | auto>. No arg prints the current value."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		APlayerController* Controller = nullptr;
		AActor* ViewActor = ResolveViewActor(World, Controller);
		APawn* Pawn = Cast<APawn>(ViewActor);
		UFloatingPawnMovement* Movement = Pawn ? Pawn->FindComponentByClass<UFloatingPawnMovement>() : nullptr;

		if (!Movement)
		{
			Ar.Logf(TEXT("[UnrealVis] the view pawn has no FloatingPawnMovement -- nothing to set."));
			return;
		}

		if (Args.Num() >= 1)
		{
			// A fixed speed is what makes a flythrough repeatable across an A/B pair: the same
			// keypresses have to cover the same ground in both runs, or the two series are not
			// comparable and the measured delta is partly the pilot.
			GFlySpeedOverride = Args[0].Equals(TEXT("auto"), ESearchCase::IgnoreCase)
				? 0.f
				: FCString::Atof(*Args[0]) / AxisScaleFromConfig;

			// An explicit speed has to mean that speed. Whatever the wheel was left on during free
			// flying is cleared here, or a measured run started after someone scrolled would be off
			// by a factor nothing in the log records.
			GFlySpeedScale = 1.f;

			FVector Origin, Extent;
			const float Radius = UDatasetLoaderLib::GetDatasetBounds(World, Origin, Extent)
				? FMath::Max((float)Extent.Size(), 1.f)
				: 1000.f;

			ApplyFlySpeed(ViewActor, Radius);
		}

		Ar.Logf(TEXT("[UnrealVis] fly speed %.0f uu/s at the keys (MaxSpeed %.0f, axis scale %.2f, mode %s)"),
			Movement->MaxSpeed * AxisScaleFromConfig, Movement->MaxSpeed, AxisScaleFromConfig,
			GFlySpeedOverride > 0.f ? TEXT("fixed") : TEXT("auto from bounds"));
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GDatasetStatusCommand(
	TEXT("unrealvis.DatasetStatus"),
	TEXT("Print which dataset is resident and its measured bounds."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		FVector Origin, Extent;
		const bool bHasBounds = UDatasetLoaderLib::GetDatasetBounds(World, Origin, Extent);

		Ar.Logf(TEXT("[UnrealVis] loaded: %s"), DatasetLabel(UDatasetLoaderLib::GetLoadedDataset(World)));
		if (bHasBounds)
		{
			Ar.Logf(TEXT("[UnrealVis] bounds origin (%.0f, %.0f, %.0f) extent (%.0f, %.0f, %.0f)"),
				Origin.X, Origin.Y, Origin.Z, Extent.X, Extent.Y, Extent.Z);
		}
	}));

/**
 * Where the dataset actually lands on screen, measured rather than eyeballed.
 *
 * FrameBounds aims at the centre of the bounding box and derives the distance from the bounding
 * SPHERE, so on paper the dataset is centred and fills the limiting field. On the CT specimen it came
 * out small and left of centre (3 Aug), and the two candidate causes are indistinguishable by eye:
 *
 *   1. the view point is not the actor origin -- FrameBounds moves the PAWN, but the frame is rendered
 *      from a CameraComponent that a Blueprint may place at an offset, so aiming the actor at the
 *      centre aims the camera somewhere else;
 *   2. the radius is the box DIAGONAL, which circumscribes the object rather than touching it, so a
 *      flat or elongated specimen is framed for a sphere much larger than its silhouette.
 *
 * The first shifts the subject, the second shrinks it. This prints both: the eye offset with its
 * decomposition, and the on-screen bounding rectangle of the projected corners. A framing that is
 * right reads centre (0.50, 0.50) and a fill close to the requested fraction.
 */
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GFrameCheckCommand(
	TEXT("unrealvis.FrameCheck"),
	TEXT("Measure where the loaded dataset lands on screen: eye offset from the pawn origin, projected centre, and fill fraction. Run after unrealvis.FrameDataset to see what it actually did."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		FVector Origin, Extent;
		if (!UDatasetLoaderLib::GetDatasetBounds(World, Origin, Extent))
		{
			Ar.Logf(TEXT("[UnrealVis] FrameCheck: no dataset bounds -- nothing loaded, or every primitive is degenerate."));
			return;
		}

		APlayerController* Controller = World ? World->GetFirstPlayerController() : nullptr;
		if (!Controller)
		{
			Ar.Logf(TEXT("[UnrealVis] FrameCheck: no player controller."));
			return;
		}

		AActor* ViewTarget = Controller->GetViewTarget();
		APawn* Pawn = Controller->GetPawn();
		AActor* Framed = Pawn ? (AActor*)Pawn : ViewTarget;

		Ar.Logf(TEXT("[UnrealVis] FrameCheck"));
		Ar.Logf(TEXT("  bounds     centre (%.0f, %.0f, %.0f)  extent (%.0f, %.0f, %.0f)"),
			Origin.X, Origin.Y, Origin.Z, Extent.X, Extent.Y, Extent.Z);
		Ar.Logf(TEXT("  radius     %.0f uu diagonal (what FrameBounds uses)  vs %.0f uu longest half-axis"),
			Extent.Size(), Extent.GetMax());
		Ar.Logf(TEXT("             ratio %.2fx -- the factor by which a diagonal radius over-frames this shape."),
			Extent.GetMax() > KINDA_SMALL_NUMBER ? Extent.Size() / Extent.GetMax() : 0.f);

		// The eye. FrameBounds moves `Framed`; the render happens at the camera component, and the gap
		// between the two is the first candidate cause. Reported in the actor's own frame as well,
		// because a purely lateral component offset shifts the subject horizontally and nothing else --
		// which is exactly the symptom on the CT shot.
		if (Framed)
		{
			const FVector ActorLocation = Framed->GetActorLocation();
			UCameraComponent* Camera = Framed->FindComponentByClass<UCameraComponent>();
			const FVector EyeLocation = Camera ? Camera->GetComponentLocation() : ActorLocation;
			const FVector OffsetWorld = EyeLocation - ActorLocation;
			const FVector OffsetLocal = Framed->GetActorTransform().InverseTransformVector(OffsetWorld);

			Ar.Logf(TEXT("  framed     '%s'%s"), *Framed->GetName(),
				(ViewTarget && ViewTarget != Framed) ? TEXT("  -- WARNING: this is NOT the view target") : TEXT(""));
			Ar.Logf(TEXT("  actor      (%.0f, %.0f, %.0f)  rot (%.1f, %.1f, %.1f)"),
				ActorLocation.X, ActorLocation.Y, ActorLocation.Z,
				Framed->GetActorRotation().Pitch, Framed->GetActorRotation().Yaw, Framed->GetActorRotation().Roll);
			if (Camera)
			{
				Ar.Logf(TEXT("  eye        (%.0f, %.0f, %.0f) on '%s'"),
					EyeLocation.X, EyeLocation.Y, EyeLocation.Z, *Camera->GetName());
				Ar.Logf(TEXT("  EYE OFFSET %.1f uu   world (%.1f, %.1f, %.1f)   local fwd %.1f right %.1f up %.1f"),
					OffsetWorld.Size(), OffsetWorld.X, OffsetWorld.Y, OffsetWorld.Z,
					OffsetLocal.X, OffsetLocal.Y, OffsetLocal.Z);
				Ar.Logf(TEXT("             %s"), OffsetWorld.Size() < 1.f
					? TEXT("zero -- the camera sits on the actor origin, so this is NOT what moved the subject.")
					: TEXT("non-zero -- FrameBounds placed the ACTOR here, so the camera is this far from where it aimed."));
			}
			else
			{
				Ar.Logf(TEXT("  eye        no CameraComponent found -- the view point is the actor origin."));
			}
			Ar.Logf(TEXT("  control    rot (%.1f, %.1f, %.1f)"),
				Controller->GetControlRotation().Pitch, Controller->GetControlRotation().Yaw,
				Controller->GetControlRotation().Roll);
		}

		// Where it lands. The eight corners are projected and reduced to a screen-space rectangle: the
		// centre answers "is it aimed right", the size answers "is it the right distance". Both are
		// fractions of the viewport, so they are comparable across resolutions and across regimes.
		FVector2D ViewportSize(0.f, 0.f);
		if (GEngine && GEngine->GameViewport)
		{
			GEngine->GameViewport->GetViewportSize(ViewportSize);
		}
		if (ViewportSize.X < 1.f || ViewportSize.Y < 1.f)
		{
			Ar.Logf(TEXT("  screen     no viewport -- cannot project."));
			return;
		}

		const FBox Box(Origin - Extent, Origin + Extent);
		FVector2D Min(TNumericLimits<float>::Max(), TNumericLimits<float>::Max());
		FVector2D Max(-TNumericLimits<float>::Max(), -TNumericLimits<float>::Max());
		int32 Projected = 0;
		for (int32 Corner = 0; Corner < 8; ++Corner)
		{
			const FVector World3D(
				(Corner & 1) ? Box.Max.X : Box.Min.X,
				(Corner & 2) ? Box.Max.Y : Box.Min.Y,
				(Corner & 4) ? Box.Max.Z : Box.Min.Z);

			FVector2D Screen;
			if (Controller->ProjectWorldLocationToScreen(World3D, Screen, /*bPlayerViewportRelative=*/false))
			{
				Min.X = FMath::Min(Min.X, Screen.X); Min.Y = FMath::Min(Min.Y, Screen.Y);
				Max.X = FMath::Max(Max.X, Screen.X); Max.Y = FMath::Max(Max.Y, Screen.Y);
				++Projected;
			}
		}

		// Who is actually in the box.
		//
		// GatherDatasetActors takes EVERY actor in the dataset sublevel, on the stated assumption that
		// "those levels hold nothing else". If the assumption is false the union is dragged wider than
		// the specimen, FrameBounds aims at the centre of something larger than what is on screen, and
		// the subject lands off-centre and small -- while every number the framing prints stays correct.
		// Measured 3 Aug on the CT: the box read 42k x 58k x 29k uu and the specimen covered 30 % of its
		// width. So the contributors are listed, largest first, and the union is printed again without
		// the biggest one: if that second figure suddenly matches the specimen, the culprit is named.
		{
			TArray<AActor*> Actors;
			GatherDatasetActors(World, Actors);

			// The same predicate ComputeDatasetBounds uses, so the diagnostic cannot disagree with the
			// thing it diagnoses. Rejected components are counted and reported: an actor that vanishes
			// from this list because it was filtered out has to be visible as a filtered-out actor, not
			// simply absent -- otherwise the next person reads "2 contributors" and wonders where the
			// third went.
			struct FContributor { FString Name; FString Class; FBox Box; int32 Counted; int32 Skipped; };
			TArray<FContributor> Contributors;
			TArray<FContributor> Excluded;
			for (const AActor* Actor : Actors)
			{
				TArray<UPrimitiveComponent*> Primitives;
				Actor->GetComponents<UPrimitiveComponent>(Primitives);

				FBox ActorBox(ForceInit);
				FBox SkippedBox(ForceInit);
				int32 Counted = 0, Skipped = 0;
				for (const UPrimitiveComponent* Primitive : Primitives)
				{
					if (CountsTowardsDatasetBounds(Primitive))
					{
						ActorBox += Primitive->Bounds.GetBox();
						++Counted;
					}
					else if (Primitive->IsRegistered() && Primitive->Bounds.SphereRadius > KINDA_SMALL_NUMBER)
					{
						SkippedBox += Primitive->Bounds.GetBox();
						++Skipped;
					}
				}

				if (ActorBox.IsValid)
				{
					Contributors.Add({ Actor->GetName(), Actor->GetClass()->GetName(), ActorBox, Counted, Skipped });
				}
				else if (SkippedBox.IsValid)
				{
					Excluded.Add({ Actor->GetName(), Actor->GetClass()->GetName(), SkippedBox, 0, Skipped });
				}
			}

			Contributors.Sort([](const FContributor& A, const FContributor& B)
			{
				return A.Box.GetExtent().Size() > B.Box.GetExtent().Size();
			});

			Ar.Logf(TEXT("  contributors to the box: %d actor(s) with rendering geometry"), Contributors.Num());
			for (int32 Index = 0; Index < Contributors.Num(); ++Index)
			{
				const FContributor& C = Contributors[Index];
				const FVector CExtent = C.Box.GetExtent();
				const FVector CCentre = C.Box.GetCenter();
				Ar.Logf(TEXT("    %2d. %-34s %-24s r %8.0f  extent (%.0f, %.0f, %.0f)  centre (%.0f, %.0f, %.0f)"),
					Index + 1, *C.Name, *C.Class, CExtent.Size(),
					CExtent.X, CExtent.Y, CExtent.Z, CCentre.X, CCentre.Y, CCentre.Z);
			}

			Excluded.Sort([](const FContributor& A, const FContributor& B)
			{
				return A.Box.GetExtent().Size() > B.Box.GetExtent().Size();
			});
			if (Excluded.Num() > 0)
			{
				Ar.Logf(TEXT("  excluded (editor-only, hidden, or invisible -- they have bounds but render nothing): %d"),
					Excluded.Num());
				for (const FContributor& C : Excluded)
				{
					const FVector CExtent = C.Box.GetExtent();
					const FVector CCentre = C.Box.GetCenter();
					Ar.Logf(TEXT("        %-34s %-24s r %8.0f  centre (%.0f, %.0f, %.0f)  [%d component(s)]"),
						*C.Name, *C.Class, CExtent.Size(), CCentre.X, CCentre.Y, CCentre.Z, C.Skipped);
				}
			}

			if (Contributors.Num() > 1)
			{
				FBox WithoutBiggest(ForceInit);
				for (int32 Index = 1; Index < Contributors.Num(); ++Index)
				{
					WithoutBiggest += Contributors[Index].Box;
				}
				const FVector RemainingExtent = WithoutBiggest.GetExtent();
				const FVector RemainingCentre = WithoutBiggest.GetCenter();
				Ar.Logf(TEXT("  without '%s': centre (%.0f, %.0f, %.0f) extent (%.0f, %.0f, %.0f), radius %.0f uu"),
					*Contributors[0].Name, RemainingCentre.X, RemainingCentre.Y, RemainingCentre.Z,
					RemainingExtent.X, RemainingExtent.Y, RemainingExtent.Z, RemainingExtent.Size());
				Ar.Logf(TEXT("             If THAT is the specimen, the framing is aiming at scenery."));
			}
		}

		FVector2D CentreScreen;
		const bool bCentreOnScreen = Controller->ProjectWorldLocationToScreen(Origin, CentreScreen, false);

		Ar.Logf(TEXT("  viewport   %.0f x %.0f"), ViewportSize.X, ViewportSize.Y);
		if (bCentreOnScreen)
		{
			Ar.Logf(TEXT("  CENTRE at  (%.3f, %.3f) of the frame -- a correct aim reads (0.500, 0.500)."),
				CentreScreen.X / ViewportSize.X, CentreScreen.Y / ViewportSize.Y);
		}
		else
		{
			Ar.Logf(TEXT("  CENTRE     behind the camera or off-projection -- the aim is wrong, not merely off."));
		}

		if (Projected == 8)
		{
			Ar.Logf(TEXT("  FILL       %.1f %% of width, %.1f %% of height  (rect %.0f,%.0f -> %.0f,%.0f)"),
				100.f * (Max.X - Min.X) / ViewportSize.X, 100.f * (Max.Y - Min.Y) / ViewportSize.Y,
				Min.X, Min.Y, Max.X, Max.Y);
			Ar.Logf(TEXT("             This is the BOX, not the silhouette: a cylinder inscribed in it reads smaller."));
		}
		else
		{
			Ar.Logf(TEXT("  FILL       only %d of 8 corners project -- the dataset is partly behind the camera."), Projected);
		}
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GDatasetCollisionCommand(
	TEXT("unrealvis.DatasetCollision"),
	TEXT("Collision on the loaded dataset geometry. Args: <on|off>. Load turns it off so the camera can enter the volume."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		const bool bEnable = Args.Num() > 0 && Args[0].Equals(TEXT("on"), ESearchCase::IgnoreCase);
		const int32 Changed = SetDatasetCollision(World, bEnable);
		Ar.Logf(TEXT("[UnrealVis] dataset collision %s on %d component(s)."),
			bEnable ? TEXT("ENABLED") : TEXT("disabled"), Changed);
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GFieldOfViewCommand(
	TEXT("unrealvis.FOV"),
	TEXT("Field of view in degrees. Args: <deg>. App default is 65 (the authored pawn shipped at 120, which reads as fisheye). Reports the value so a figure can cite it."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		if (Args.Num() > 0)
		{
			GFieldOfViewDegrees = FMath::Clamp(FCString::Atof(*Args[0]), 10.f, 170.f);
		}

		APlayerController* Controller = World ? World->GetFirstPlayerController() : nullptr;
		const float Applied = Controller ? ApplyFieldOfView(Controller->GetViewTarget()) : 0.f;

		if (Applied > 0.f)
		{
			// Reporting what the camera component holds, not what was requested: the two differ if the
			// view target has no camera component, and a figure must cite the value that rendered it.
			Ar.Logf(TEXT("[UnrealVis] FOV %.1f deg on '%s'."), Applied,
				*Controller->GetViewTarget()->GetName());
		}
		else
		{
			Ar.Logf(TEXT("[UnrealVis] FOV set to %.1f deg, but the current view target has no CameraComponent -- nothing applied."),
				GFieldOfViewDegrees);
		}
	}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GPawnStatusCommand(
	TEXT("unrealvis.PawnStatus"),
	TEXT("Print who the controller possesses, who it views, and every pawn that can fly -- for diagnosing dead movement input."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		if (!World)
		{
			Ar.Logf(TEXT("[UnrealVis] no world."));
			return;
		}

		APlayerController* Controller = World->GetFirstPlayerController();
		if (!Controller)
		{
			Ar.Logf(TEXT("[UnrealVis] no player controller."));
			return;
		}

		APawn* Possessed = Controller->GetPawn();
		AActor* ViewTarget = Controller->GetViewTarget();

		// Movement dies silently in three different ways, and they look identical on screen:
		// the axis event targets a pawn nobody views, the controller ignores move input, or the
		// movement component is inactive. Printing all three side by side is the only way to tell.
		Ar.Logf(TEXT("[UnrealVis] controller '%s' | possessed pawn '%s' | view target '%s'"),
			*Controller->GetName(),
			Possessed ? *Possessed->GetName() : TEXT("<none>"),
			ViewTarget ? *ViewTarget->GetName() : TEXT("<none>"));

		Ar.Logf(TEXT("[UnrealVis] move input ignored: %s | look input ignored: %s"),
			Controller->IsMoveInputIgnored() ? TEXT("YES") : TEXT("no"),
			Controller->IsLookInputIgnored() ? TEXT("YES") : TEXT("no"));

		int32 Count = 0;
		for (TActorIterator<APawn> It(World); It; ++It)
		{
			APawn* Pawn = *It;
			UFloatingPawnMovement* Movement = Pawn->FindComponentByClass<UFloatingPawnMovement>();

			Ar.Logf(TEXT("[UnrealVis] pawn[%d] '%s' (%s) at (%.0f, %.0f, %.0f)%s%s"),
				Count++,
				*Pawn->GetName(),
				*Pawn->GetClass()->GetName(),
				Pawn->GetActorLocation().X, Pawn->GetActorLocation().Y, Pawn->GetActorLocation().Z,
				Pawn == Possessed ? TEXT("  [POSSESSED]") : TEXT(""),
				Pawn == ViewTarget ? TEXT("  [VIEWED]") : TEXT(""));

			if (Movement)
			{
				Ar.Logf(TEXT("             FloatingPawnMovement: MaxSpeed %.0f | Accel %.0f | active %s | updated component %s | last input (%.2f, %.2f, %.2f)"),
					Movement->MaxSpeed, Movement->Acceleration,
					Movement->IsActive() ? TEXT("yes") : TEXT("NO"),
					Movement->UpdatedComponent ? *Movement->UpdatedComponent->GetName() : TEXT("<NONE>"),
					Movement->GetLastInputVector().X, Movement->GetLastInputVector().Y, Movement->GetLastInputVector().Z);
			}
			else
			{
				Ar.Logf(TEXT("             no FloatingPawnMovement on this pawn"));
			}
		}

		if (Count == 0)
		{
			Ar.Logf(TEXT("[UnrealVis] there are no pawns in this world at all."));
		}
	}));

/**
 * Mouse wheel -> fly speed, read at the Slate layer instead of through an input binding.
 *
 * An axis binding would have to live in the pawn Blueprint, and every .uasset in this project is
 * hand-edited in the editor; a pre-processor keeps the whole behaviour in text, so it ships with a
 * compile and can be reviewed in a diff. It also sits where a wheel belongs conceptually: the wheel
 * is a tool setting here, not a movement axis, and nothing else in the app binds it.
 *
 * The event is never consumed. When the UMG panel holds the focus the guard below stands down and
 * the wheel scrolls the panel exactly as before.
 */

/**
 * The world a Slate input event belongs to.
 *
 * NOT GEngine->GetCurrentPlayWorld(): in the editor that function only returns a PIE world while
 * GPlayInEditorID is set, which the engine does inside the PIE world's own scope (tick, exec, gameplay
 * callbacks). A Slate pre-processor runs at application level, outside every such scope, so
 * GPlayInEditorID is -1 there and the function returns null for a PIE session that is plainly running.
 * The symptom is a listener that works in Standalone and is silently dead in PIE -- measured, not
 * reasoned: 66 wheel events all declined with "no play world" while the console, one second later and
 * inside the scope, printed the same world by name.
 *
 * The game viewport is the right source instead: it is the object the event was aimed at, and it is
 * the same one the focus guard below interrogates, so the two cannot disagree about which session
 * this is.
 */
UWorld* ResolveWheelWorld(UGameViewportClient*& OutViewportClient)
{
	OutViewportClient = GEngine ? GEngine->GameViewport : nullptr;
	UWorld* World = OutViewportClient ? OutViewportClient->GetWorld() : nullptr;
	if (World && World->IsGameWorld())
	{
		return World;
	}

	// A viewport that has not been wired up yet still leaves the context list correct.
	if (GEngine)
	{
		for (const FWorldContext& Context : GEngine->GetWorldContexts())
		{
			if ((Context.WorldType == EWorldType::PIE || Context.WorldType == EWorldType::Game) && Context.World())
			{
				return Context.World();
			}
		}
	}

	return nullptr;
}

/**
 * Is the pilot flying, or reading the panel?
 *
 * Mouse capture alone was the test and it does not survive PIE: the editor viewport runs in
 * CaptureDuringMouseDown, so capture is held only while a button is pressed and a free-flying pilot
 * holds none. Focus on the viewport widget itself is the durable form of the same question. UMG
 * widgets are descendants of that widget, so focus moving to a panel button takes it off the viewport
 * -- which is exactly the moment the wheel should go back to meaning "scroll".
 *
 * Residual, stated rather than hidden: with the viewport focused and the cursor over a scrollable
 * panel, both happen -- the speed changes and the panel scrolls. The event is never consumed, so that
 * is unavoidable without inspecting what lies under the cursor.
 */
bool ViewportIsFlying(UGameViewportClient* ViewportClient, bool& bOutHasCapture, bool& bOutHasFocus)
{
	const TSharedPtr<SViewport> ViewportWidget = ViewportClient ? ViewportClient->GetGameViewportWidget() : nullptr;
	bOutHasCapture = ViewportWidget.IsValid() && ViewportWidget->HasMouseCapture();
	bOutHasFocus = ViewportWidget.IsValid() && ViewportWidget->HasAnyUserFocus().IsSet();
	return bOutHasCapture || bOutHasFocus;
}

/**
 * What the listener last saw. Written on every path out, read by unrealvis.FlyWheel.
 *
 * The listener has four ways to decline a notch and on screen they are one symptom: nothing happens.
 * The case worth separating from the other three is "no event ever arrived", because that one is not
 * a guard standing down -- it means the listener is not attached, and that is a different repair.
 */
struct FFlyWheelTrace
{
	double LastEventSeconds = -1.0;
	float LastDelta = 0.f;
	int32 EventCount = 0;
	const TCHAR* LastVerdict = TEXT("no wheel event has reached the listener");
};
static FFlyWheelTrace GFlyWheelTrace;

class FUnrealVisFlySpeedWheel : public IInputProcessor
{
public:
	virtual void Tick(const float /*DeltaTime*/, FSlateApplication& /*SlateApp*/, TSharedRef<ICursor> /*Cursor*/) override {}

	virtual bool HandleMouseWheelOrGestureEvent(FSlateApplication& /*SlateApp*/, const FPointerEvent& WheelEvent,
		const FPointerEvent* /*GestureEvent*/) override
	{
		const float Delta = WheelEvent.GetWheelDelta();

		GFlyWheelTrace.LastEventSeconds = FPlatformTime::Seconds();
		GFlyWheelTrace.LastDelta = Delta;
		++GFlyWheelTrace.EventCount;

		if (FMath::IsNearlyZero(Delta))
		{
			GFlyWheelTrace.LastVerdict = TEXT("delta was zero (a gesture, not a notch)");
			return false;
		}

		UGameViewportClient* ViewportClient = nullptr;
		UWorld* World = ResolveWheelWorld(ViewportClient);
		if (!World)
		{
			GFlyWheelTrace.LastVerdict = TEXT("no game world -- the wheel only steers speed while playing");
			return false;
		}

		bool bHasCapture = false;
		bool bHasFocus = false;
		if (!ViewportIsFlying(ViewportClient, bHasCapture, bHasFocus))
		{
			GFlyWheelTrace.LastVerdict = TEXT("the 3D view has neither the mouse nor the focus -- a widget does, so the wheel scrolls the UI");
			return false;
		}

		APlayerController* Controller = nullptr;
		AActor* ViewActor = ResolveViewActor(World, Controller);
		if (!Cast<APawn>(ViewActor))
		{
			GFlyWheelTrace.LastVerdict = TEXT("the view target is not a pawn -- nothing to give a speed to");
			return false;
		}

		// Geometric, not additive: one notch is a fixed *ratio*, so the control feels the same at
		// 200 uu/s on a molecule and at 200 000 uu/s on the LiDAR tile. The clamp bounds the session
		// at 1/100x .. 100x so a stuck wheel cannot leave the pawn unable to move or off the tile.
		GFlySpeedScale = FMath::Clamp(GFlySpeedScale * FMath::Pow(FlySpeedPerNotch, Delta), 0.01f, 100.f);

		FVector Origin, Extent;
		const float Radius = UDatasetLoaderLib::GetDatasetBounds(World, Origin, Extent)
			? FMath::Max((float)Extent.Size(), 1.f)
			: 1000.f;

		const float Applied = ApplyFlySpeed(ViewActor, Radius);
		GFlyWheelTrace.LastVerdict = Applied > 0.f
			? TEXT("applied")
			: TEXT("the pawn has no FloatingPawnMovement -- there is nothing to set a speed on");
		UE_LOG(LogTemp, Log, TEXT("[UnrealVis] fly speed %.0f uu/s at the keys (wheel scale %.2fx)."), Applied, GFlySpeedScale);
		return false;
	}
};

static TSharedPtr<FUnrealVisFlySpeedWheel> GFlySpeedWheel;
static FDelegateHandle GFlySpeedWheelDeferredHandle;

static void AttachFlySpeedWheel()
{
	if (GFlySpeedWheel.IsValid() || !FSlateApplication::IsInitialized())
	{
		return;
	}

	GFlySpeedWheel = MakeShared<FUnrealVisFlySpeedWheel>();
	FSlateApplication::Get().RegisterInputPreProcessor(GFlySpeedWheel);
}

void UnrealVisRegisterFlySpeedWheel()
{
	AttachFlySpeedWheel();

	// A cooked build loads this module before the Slate application exists, so a startup-time
	// attach silently does nothing there. Retrying once the engine is up covers both cases without
	// having to know which one is running.
	if (!GFlySpeedWheel.IsValid())
	{
		GFlySpeedWheelDeferredHandle = FCoreDelegates::OnPostEngineInit.AddStatic(&AttachFlySpeedWheel);
	}
}

void UnrealVisUnregisterFlySpeedWheel()
{
	if (GFlySpeedWheelDeferredHandle.IsValid())
	{
		FCoreDelegates::OnPostEngineInit.Remove(GFlySpeedWheelDeferredHandle);
		GFlySpeedWheelDeferredHandle.Reset();
	}

	if (GFlySpeedWheel.IsValid() && FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().UnregisterInputPreProcessor(GFlySpeedWheel);
	}
	GFlySpeedWheel.Reset();
}

/**
 * Why the wheel is, or is not, steering the speed -- printed rather than guessed at.
 *
 * The lines are the steps a notch has to pass, in the order it passes them, so the first one that
 * reads wrong is the answer. The build stamp comes first on purpose: a listener that is not in the
 * running binary produces exactly the same silence as a guard that declined, and nothing else in
 * this report separates those two.
 */
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GFlyWheelStatusCommand(
	TEXT("unrealvis.FlyWheel"),
	TEXT("Report why the mouse wheel is or is not steering the fly speed. Pass 'reset' to put the multiplier back to 1."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		Ar.Logf(TEXT("[UnrealVis] fly wheel report -- module built %s %s"), TEXT(__DATE__), TEXT(__TIME__));

		Ar.Logf(TEXT("  listener attached: %s | Slate up: %s"),
			GFlySpeedWheel.IsValid() ? TEXT("yes") : TEXT("NO -- the wheel is not being watched at all"),
			FSlateApplication::IsInitialized() ? TEXT("yes") : TEXT("no"));

		if (GFlyWheelTrace.EventCount == 0)
		{
			Ar.Logf(TEXT("  events seen: 0 -- scroll once, run this again. Still 0 means nothing reaches the listener."));
		}
		else
		{
			Ar.Logf(TEXT("  events seen: %d | last one %.1f s ago, delta %+.2f -> %s"),
				GFlyWheelTrace.EventCount,
				FPlatformTime::Seconds() - GFlyWheelTrace.LastEventSeconds,
				GFlyWheelTrace.LastDelta,
				GFlyWheelTrace.LastVerdict);
		}

		UGameViewportClient* ViewportClient = nullptr;
		UWorld* WheelWorld = ResolveWheelWorld(ViewportClient);
		Ar.Logf(TEXT("  world the listener resolves: %s | world this command ran in: %s"),
			WheelWorld ? *WheelWorld->GetName() : TEXT("<none> -- not playing"),
			World ? *World->GetName() : TEXT("<none>"));

		UWorld* Target = WheelWorld ? WheelWorld : World;
		if (!Target)
		{
			return;
		}

		bool bHasCapture = false;
		bool bHasFocus = false;
		const bool bFlying = ViewportIsFlying(ViewportClient, bHasCapture, bHasFocus);

		const TCHAR* CaptureMode = TEXT("<no viewport>");
		if (ViewportClient)
		{
			switch (ViewportClient->GetMouseCaptureMode())
			{
			case EMouseCaptureMode::NoCapture:									CaptureMode = TEXT("NoCapture"); break;
			case EMouseCaptureMode::CapturePermanently:							CaptureMode = TEXT("CapturePermanently"); break;
			case EMouseCaptureMode::CapturePermanently_IncludingInitialMouseDown:	CaptureMode = TEXT("CapturePermanently_IncludingInitialMouseDown"); break;
			case EMouseCaptureMode::CaptureDuringMouseDown:						CaptureMode = TEXT("CaptureDuringMouseDown"); break;
			case EMouseCaptureMode::CaptureDuringRightMouseDown:					CaptureMode = TEXT("CaptureDuringRightMouseDown"); break;
			default:															CaptureMode = TEXT("<unknown>"); break;
			}
		}

		// Reading this state from inside a console command reads the CONSOLE's state: typing the
		// command is what took the focus off the 3D view. The authoritative line for a wheel that
		// does nothing is the verdict on the last event above, captured while the wheel was turning.
		Ar.Logf(TEXT("  3D view now: mouse captured %s | focused %s -> %s   [capture mode %s]"),
			bHasCapture ? TEXT("yes") : TEXT("no"),
			bHasFocus ? TEXT("yes") : TEXT("no"),
			bFlying ? TEXT("wheel would steer the speed") : TEXT("wheel would scroll the UI"),
			CaptureMode);
		Ar.Logf(TEXT("  (this line reads the state WITH the console open, which is never the flying state -- judge by the verdict above.)"));

		APlayerController* Controller = nullptr;
		AActor* ViewActor = ResolveViewActor(Target, Controller);
		APawn* Pawn = Cast<APawn>(ViewActor);
		UFloatingPawnMovement* Movement = Pawn ? Pawn->FindComponentByClass<UFloatingPawnMovement>() : nullptr;

		Ar.Logf(TEXT("  view target: %s | is a pawn: %s | FloatingPawnMovement: %s"),
			ViewActor ? *ViewActor->GetName() : TEXT("<none>"),
			Pawn ? TEXT("yes") : TEXT("NO"),
			Movement ? TEXT("yes") : TEXT("NO"));

		if (Args.Num() > 0 && Args[0].Equals(TEXT("reset"), ESearchCase::IgnoreCase))
		{
			GFlySpeedScale = 1.f;

			FVector Origin, Extent;
			const float Radius = UDatasetLoaderLib::GetDatasetBounds(Target, Origin, Extent)
				? FMath::Max((float)Extent.Size(), 1.f)
				: 1000.f;

			ApplyFlySpeed(ViewActor, Radius);
			Ar.Logf(TEXT("  multiplier reset to 1.00x."));
		}

		if (Movement)
		{
			// The clamp is the failure that looks exactly like a dead wheel: the multiplier keeps
			// climbing, MaxSpeed does not, and the screen shows nothing either way. One line names it.
			const bool bPinned = Movement->MaxSpeed <= 200.f + KINDA_SMALL_NUMBER
				|| Movement->MaxSpeed >= 4.e6f - 1.f;

			Ar.Logf(TEXT("  multiplier %.2fx | MaxSpeed %.0f uu/s%s | at the keys %.0f uu/s"),
				GFlySpeedScale,
				Movement->MaxSpeed,
				bPinned ? TEXT("  [PINNED AT THE CLAMP -- more notches change nothing]") : TEXT(""),
				Movement->MaxSpeed * AxisScaleFromConfig);
		}
		else
		{
			Ar.Logf(TEXT("  multiplier %.2fx | no movement component to read a speed from"), GFlySpeedScale);
		}
	}));
