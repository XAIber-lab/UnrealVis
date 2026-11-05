// UnrealVis -- dataset switching for the three regimes, from inside the running app.
//
// WHY THIS EXISTS. The app world is Level_1 (GM_UnrealVis). The molecular datasets are PARSED
// FROM FILES and spawned into it, which is why the "Load Data Set" list is a list of .pdb paths.
// The other two regimes are not files: the LiDAR tile is a cooked octree asset and the CT
// isosurface is a 1.53 GB Nanite mesh, both already authored into their own levels
// (Level_LiDAR, Level_Nightmare). Neither can be re-imported at runtime.
//
// So the second path is level streaming, not parsing: the two levels are streaming sublevels of
// Level_1 with the Blueprint method, and exactly one is resident at a time. Consequences that
// matter beyond convenience:
//
//   1. DetectRegime (OptimizationDispatch) reads the world. With the dataset streamed INTO the
//      app world, the panel's per-regime dispatch and its applicability answers become correct
//      by construction -- before this, the panel in Level_1 saw an empty world and correctly, but
//      uselessly, reported that nothing was loaded.
//   2. The figures and the app render the SAME authored scene. Lighting a level once serves both.
//      Spawning bare actors instead would make the app look worse than its own paper figures.
//   3. It is the catalogue's own "Streaming Level" entry (index 18), used for real rather than
//      catalogued and never demonstrated.
//
// The load BLOCKS on purpose. A 1.53 GB mesh takes what it takes, and hiding that behind an async
// fade would hide the one I/O number the paper is missing (R1.11 / R1.5): FDatasetLoadResult
// reports the measured milliseconds instead.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "DatasetLoader.generated.h"

/** Which dataset the app is showing. One at a time, always. */
UENUM(BlueprintType)
enum class EUnrealVisDataset : uint8
{
	/** Nothing loaded. Panel cards will correctly report that they have nothing to apply to. */
	None			UMETA(DisplayName = "None"),
	/** PDB parsed from disk and spawned into the persistent level. Lighting-bound (§A0). */
	Molecular		UMETA(DisplayName = "Molecular (PDB)"),
	/** Level_LiDAR streamed in. Visibility-bound (§C, §G). */
	PointCloud		UMETA(DisplayName = "Point cloud (LiDAR)"),
	/** Level_Nightmare streamed in. Geometry-build-bound (§D). */
	NaniteSurface	UMETA(DisplayName = "CT isosurface (Nanite)")
};

/** What a dataset switch actually cost and produced. Every field is measured or counted. */
USTRUCT(BlueprintType)
struct FDatasetLoadResult
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Dataset")
	bool bLoaded = false;

	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Dataset")
	EUnrealVisDataset Dataset = EUnrealVisDataset::None;

	/** Wall-clock cost of the switch, milliseconds. This is the loader throughput number (R1.11). */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Dataset")
	float LoadMilliseconds = 0.f;

	/** Actors destroyed to make room (the previously spawned molecular dataset). */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Dataset")
	int32 ActorsRemoved = 0;

	/** World-space centre of what is now loaded. Zero if nothing was found. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Dataset")
	FVector BoundsOrigin = FVector::ZeroVector;

	/** Half-size of what is now loaded. The camera framing is derived from this, not from a constant. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Dataset")
	FVector BoundsExtent = FVector::ZeroVector;

	/**
	 * Elements the load actually put in the world: atoms for the molecular regime. 0 where the count
	 * is owned by the asset rather than by this call (a cooked octree, a Nanite mesh) -- reporting a
	 * guess there would put an unmeasured number next to measured ones.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Dataset")
	int32 PrimitiveCount = 0;

	/** Human-readable outcome. Never empty -- shown in the UI and printed to the log. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Dataset")
	FString Note;
};

/**
 * Loads one dataset and unloads every other, then puts the camera where the data is.
 * Everything here is world-level: no knowledge of the UI, so the panel, the console and a
 * benchmark script all drive the same code path.
 */
UCLASS()
class UNREALVIS_API UDatasetLoaderLib : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/**
	 * Make Dataset the only one resident, then frame the camera on it.
	 *
	 * Blocking: returns when the level is loaded AND visible, so the caller can measure the frame
	 * that follows without catching a streaming transient (Implementation_Protocol §3.3).
	 *
	 * @param bFrameCamera  false leaves the camera alone -- for a benchmark that must keep a fixed
	 *                      pose across datasets.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dataset", meta = (WorldContext = "WorldContextObject"))
	static FDatasetLoadResult LoadDataset(UObject* WorldContextObject, EUnrealVisDataset Dataset, bool bFrameCamera = true);

	/**
	 * The molecular dataset, built from the .pdb and presented the way the figures present it, in ONE
	 * call: parse -> space-filling van der Waals radii -> subunit colouring -> camera framed on the
	 * measured bounding sphere.
	 *
	 * WHY IT IS ONE CALL AND NOT A SEQUENCE THE UI PERFORMS. Every one of those steps already existed
	 * as a console command, and the app ran NONE of them: the spawn path was a Blueprint that instances
	 * 55,604 atoms of one bundle -- ONE CHAIN OUT OF 26, no RNA backbone -- at 18.8 % of the van der
	 * Waals radius, in white. So the application has been rendering a different structure from its own
	 * paper figures, and the gap was closed by hand, per session, from the console. A presentation that
	 * has to be retyped is a presentation that will eventually be photographed wrong; this makes the
	 * intended state the DEFAULT state, reachable by a list-item button with no further wiring.
	 *
	 * It also closes the ordering defect the optimization panel suffers from. The panel asks the WORLD
	 * which regime is loaded (OptimizationDispatch::DetectRegime), so until something is in the world it
	 * correctly answers "nothing", and every card reports NOT AVAILABLE. With the dataset resident
	 * before the panel opens, per-regime applicability becomes true by construction -- which is the
	 * order the UI must impose: dataset first, optimizations second.
	 *
	 * @param FileOrWildcard  Name under <Project>/Data/Molecular. A WILDCARD is the point, not a
	 *        convenience: 8B0X ships as a multi-file pdb-bundle and no single file of it is the
	 *        ribosome, so "8b0x-pdb-bundle*.pdb" is the only argument that loads the structure. Chain
	 *        ids are prefixed per file, because the bundle format relabels them.
	 * @param ColourMode  "subunit" (default) | "chain" | "element". Subunit is the only one of the
	 *        three that a legend can enumerate on a 53-chain assembly. A structure that does not
	 *        separate into two lobes is REFUSED by the colouring pass and keeps the CPK colours the
	 *        parse already wrote -- reported in Note, never silently painted in two arbitrary colours.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dataset",
		meta = (WorldContext = "WorldContextObject", AdvancedDisplay = "bFrameCamera,ColourMode"))
	static FDatasetLoadResult LoadMolecular(UObject* WorldContextObject, const FString& FileOrWildcard,
		bool bFrameCamera = true, const FString& ColourMode = TEXT("subunit"));

	/**
	 * Load whatever the UI list entry names. ONE node behind every row of "Load Data Set".
	 *
	 * WHY IT TAKES A STRING. The list is populated from what is on disk, so the Blueprint already holds
	 * the entry's text and nothing else -- an enum pin would force the list to be rebuilt before a single
	 * dataset could be loaded correctly. Taking the text it already has makes the fix one node per list,
	 * not one node per row and a redesign of the row.
	 *
	 * WHAT IT RESOLVES, and this is the part that repairs the molecular case:
	 *   "8b0x-pdb-bundle2.pdb"  -> 8b0x-pdb-bundle*.pdb   THE WHOLE STRUCTURE, not the file clicked
	 *   "1equ.pdb"              -> 1equ.pdb               single-file entries are already whole
	 *   "LiDar" / "point cloud" -> Level_LiDAR
	 *   "CT_Iso" / "ct"         -> Level_Nightmare
	 *
	 * A pdb-bundle file is a FRAGMENT of a deposited entry, and 8B0X's bundle-2 alone is one chain out of
	 * 26 with no RNA backbone -- which is exactly what the application has been showing. Clicking a
	 * fragment can only sensibly mean "load the structure this belongs to", so the bundle suffix is
	 * resolved to its wildcard here rather than left for every caller to remember.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dataset",
		meta = (WorldContext = "WorldContextObject", AdvancedDisplay = "bFrameCamera"))
	static FDatasetLoadResult LoadDatasetByName(UObject* WorldContextObject, const FString& EntryName,
		bool bFrameCamera = true);

	/** Unload both streaming datasets and destroy any spawned molecular actor. Returns actors destroyed. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dataset", meta = (WorldContext = "WorldContextObject"))
	static int32 UnloadAllDatasets(UObject* WorldContextObject);

	/**
	 * End a run: empty the scene, drop the optimization selection, put every lever back to baseline.
	 *
	 * ONE node, because the sequence has an order that must not be got wrong and a missing half that is
	 * invisible from the outside. Reported 31 Jul: ending a simulation left the dataset on screen AND
	 * left `unrealvis.LumenGI 0` installed, so the next run started from the previous run's lighting
	 * while reporting the baseline -- and only relaunching the application appeared to fix it.
	 *
	 * "Destroy and quit" is two verbs of which the first was never implemented. This is the first verb.
	 *
	 * @param bKeepSelection  true keeps the chosen cards for the next dataset (the panel's own meaning of
	 *                        "end this run"); false is a full return to the measurement baseline.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dataset", meta = (WorldContext = "WorldContextObject"))
	static int32 CleanScene(UObject* WorldContextObject, bool bKeepSelection = false);

	/** What is resident right now, read from the world -- not cached, so it cannot go stale. */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Dataset", meta = (WorldContext = "WorldContextObject"))
	static EUnrealVisDataset GetLoadedDataset(UObject* WorldContextObject);

	/**
	 * Put the view where the whole dataset fits on screen, whatever its scale -- the CT isosurface
	 * and a city tile differ by orders of magnitude, so a fixed distance frames one and loses the
	 * other. Derived from the union of the dataset's primitive bounds and the live camera FOV.
	 *
	 * @param FillFraction  1.0 = the bounding sphere just fits. Lower zooms in.
	 * @param PitchDegrees  Downward angle of the approach. 0 = level with the centre.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dataset", meta = (WorldContext = "WorldContextObject"))
	static bool FrameLoadedDataset(UObject* WorldContextObject, float FillFraction = 1.f, float PitchDegrees = 25.f,
		float YawDegrees = -1.0e9f);

	/**
	 * Same framing, on bounds the CALLER supplies. Exists because the union of primitive bounds is not
	 * always the extent of the data: an impostor cloud is drawn on quads whose own bounds are far larger
	 * than the atom they carry (the engine Plane has a 50 uu half-extent per instance, against a ~1.6 uu
	 * atom), so framing on them leaves a wide empty margin -- and on the molecular figure that margin is
	 * paid twice, because how many pixels one atom covers is exactly what decides whether the surface
	 * reads as a surface. The caller that knows the true extent passes it.
	 *
	 * @param FillFraction  1.0 = the bounding sphere of Extent just fits the view. Lower zooms in.
	 * @param YawDegrees    The approach azimuth. Leave at the sentinel to keep whatever yaw the view
	 *                      already has -- the default, because a dataset switch that also spins the
	 *                      view costs the user their bearings. Pass a value when the pose has to be
	 *                      REPRODUCIBLE: a figure caption has to name the pose that rendered it, and
	 *                      "wherever the mouse happened to be" is not a pose one can cite or repeat.
	 *
	 * NOTE: the sentinel is spelled out as a LITERAL in both default arguments. UnrealHeaderTool does
	 * not resolve a named constant in a UFUNCTION default ("C++ Default parameter not parsed"), so the
	 * constant and the two literals have to agree by hand.
	 */
	static constexpr float KeepCurrentYaw = -1.0e9f;

	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dataset", meta = (WorldContext = "WorldContextObject"))
	static bool FrameBounds(UObject* WorldContextObject, FVector Origin, FVector Extent,
		float FillFraction = 1.f, float PitchDegrees = 25.f, float YawDegrees = -1.0e9f);

	/**
	 * Jump to an authored CameraActor by name (Cam_CT_In / Cam_CT_Out are the poses of §A1-ter).
	 * Kept separate from framing on purpose: an authored pose is a decision worth reproducing, but
	 * a name can be edited, whereas bounds cannot -- so framing stays the default and this is opt-in.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dataset", meta = (WorldContext = "WorldContextObject"))
	static bool JumpToCamera(UObject* WorldContextObject, FName CameraActorName);

	/** Union of the bounds of every dataset primitive in the world. False if nothing is loaded. */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Dataset", meta = (WorldContext = "WorldContextObject"))
	static bool GetDatasetBounds(UObject* WorldContextObject, FVector& OutOrigin, FVector& OutExtent);

	/**
	 * Current fly speed in uu/s **as felt at the keyboard**, for the panel to display. 0 if there is
	 * no pawn to read.
	 *
	 * Not MaxSpeed. The input config scales every movement axis by 0.2 and FloatingPawnMovement
	 * clamps to MaxSpeed * |input|, so MaxSpeed is five times what holding W actually produces. A
	 * readout of the raw value would be a number the user cannot reconcile with what they feel, which
	 * is worse than no readout: it invites tuning against a figure that is wrong by a factor.
	 */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Navigation", meta = (WorldContext = "WorldContextObject"))
	static float GetFlySpeed(UObject* WorldContextObject);

	/**
	 * The multiplier the wheel has applied on top of the dataset's derived base speed, 1.0 untouched.
	 *
	 * Separate from GetFlySpeed because the two answer different questions. uu/s says how fast you
	 * are; the multiplier says how far from the dataset's own derivation you have pushed it, which is
	 * what distinguishes "the wheel is doing nothing" from "the wheel is turning and the speed is
	 * pinned against a clamp" -- two failures that look identical from the uu/s readout alone.
	 */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Navigation")
	static float GetFlySpeedScale();
};

/**
 * Start and stop listening for the mouse wheel as a fly-speed control (DatasetLoader.cpp).
 *
 * Called from module startup rather than from a static initializer: the listener has to attach to
 * FSlateApplication, and whether that exists yet at static-init time depends on the order two
 * translation units happen to be initialized in, which is not something to leave to chance.
 */
void UnrealVisRegisterFlySpeedWheel();
void UnrealVisUnregisterFlySpeedWheel();
