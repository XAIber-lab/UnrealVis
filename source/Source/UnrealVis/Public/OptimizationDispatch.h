// UnrealVis -- regime-aware dispatch for the SELECT OPTIMIZATION panel.
//
// WHY THIS EXISTS (Findings §A3, audit 25 Jul 2026).
// The panel (WB_AdvancedSettings -> PC_UnrealVis::ApplyGameOptimization) dispatches with a
// SwitchString on the ENUM'S DISPLAY NAME, and emits one fixed console command per card. Two
// consequences, both measured, both fatal to the paper's claim that the tool "lets you measure
// and choose":
//
//   1. WRONG SUBSYSTEM. Three of the five wired cards never reach the code path that governs
//      the optimization on the dataset that is actually loaded:
//        Occlusion -> r.AllowOcclusionQueries is the NON-Nanite hardware-query path; on the CT
//                     isosurface the lever that moves is r.Nanite.Culling.HZB (§D.5).
//        Frustum   -> r.FrustumCull is the renderer's culling; the point cloud does its frustum
//                     test inside the octree (bUseFrustumCulling on the component) and that is
//                     where the measured 2.96x comes from (§C.3).
//        LOD       -> r.ForceLOD drives the static-mesh LOD chain; Nanite has none, and the point
//                     cloud uses octree MaxDepth (§G.3).
//      A card that reports "ON" while the subsystem was never touched LIES to its user, and makes
//      "it did not bite" indistinguishable from "it did not arrive".
//
//   2. FRAGILE KEY. Switching on the display name means renaming an entry in the editor silently
//      drops dispatch to Default -- a no-op that still reports success. The graph already carries
//      the evidence: a stray switch pin named "e", and entry 15's display name has a LEADING SPACE.
//
// WHAT THIS FILE DOES DIFFERENTLY.
//   - Keys on the enum INDEX, never on the display name. Display names stay free to edit.
//   - Verifies the C++ mirror against the asset at runtime (VerifyEnumMirror). If the enum is
//      reordered, the tool SAYS SO instead of dispatching to the wrong lever.
//   - Detects the regime from what is actually in the world, and picks the lever accordingly.
//   - Returns applicability as data: a card that does not apply to the loaded dataset is reported
//      as such, with the reason. THIS IS THE TAXONOMY MADE OPERATIONAL -- the tool knows which
//      optimization bites in which regime and says it before the user spends an afternoon.
//   - Reports the exact lever string it touched, so the UI can show it and a reviewer can check it.
//
// Levers are composed from the console commands that were used for the MEASUREMENTS
// (unrealvis.LumenGI, unrealvis.CullDistance, unrealvis.LidarMaxDepth, ...) rather than
// reimplemented, so the panel and the ablation exercise the same code path by construction.

#pragma once

#include "CoreMinimal.h"
#include "Components/SlateWrapperTypes.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "OptimizationDispatch.generated.h"

/** What kind of data is loaded. Decides which lever an optimization maps onto. */
UENUM(BlueprintType)
enum class EUnrealVisRegime : uint8
{
	/** Nothing recognised in the world. */
	None			UMETA(DisplayName = "None"),
	/** UAtomInstancer present -- HISM impostors. Lighting-bound (§A0). */
	Molecular		UMETA(DisplayName = "Molecular (lighting-bound)"),
	/** Nanite static mesh present -- the CT isosurface. Geometry-build-bound (§D). */
	NaniteSurface	UMETA(DisplayName = "Nanite surface (geometry-build-bound)"),
	/** LiDAR point cloud present. Visibility-bound (§C, §G). */
	PointCloud		UMETA(DisplayName = "Point cloud (visibility-bound)"),
	/** More than one of the above. Global CVars would hit all of them -- reported, not hidden. */
	Mixed			UMETA(DisplayName = "Mixed (global CVars affect everything)")
};

/** Why a card can or cannot be applied. The panel greys/labels cards from this. */
UENUM(BlueprintType)
enum class EOptApplicability : uint8
{
	/** Reaches a real lever for this regime. */
	Applies				UMETA(DisplayName = "Applies"),
	/** Reaches its lever, but is MEASURED to buy nothing here. Still dispatched -- the null result is a result. */
	InertHere			UMETA(DisplayName = "Applies but measured inert"),
	/** The loaded data has no such subsystem (e.g. Nanite with no Nanite mesh). Not dispatched. */
	NotApplicable		UMETA(DisplayName = "Not applicable to loaded data"),
	/** A rendering REPRESENTATION or a category, not an optimization. Taxonomy defect, surfaced. */
	NotAnOptimization	UMETA(DisplayName = "Not an optimization (representation/category)"),
	/** In the catalogue, no implementation behind it yet. Declared, never faked. */
	NotImplemented		UMETA(DisplayName = "Catalogued, not implemented")
};

/** Outcome of one dispatch. Everything here is reportable in the UI and checkable by a reviewer. */
USTRUCT(BlueprintType)
struct FOptimizationDispatchResult
{
	GENERATED_BODY()

	/** True only if a lever was actually touched. False for every non-applicable case. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Dispatch")
	bool bDispatched = false;

	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Dispatch")
	EOptApplicability Applicability = EOptApplicability::NotImplemented;

	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Dispatch")
	EUnrealVisRegime Regime = EUnrealVisRegime::None;

	/** Exact lever touched, e.g. "r.Nanite.Culling.HZB 0" or "bUseFrustumCulling=false on 1 component(s)". */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Dispatch")
	FString Lever;

	/** Human-readable reason. Shown on the card when it does not apply. Never empty. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Dispatch")
	FString Note;

	/** Display name of the optimization, resolved from the asset (not hardcoded). */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Dispatch")
	FString OptimizationName;
};

/**
 * Replaces the SwitchString in PC_UnrealVis::ApplyGameOptimization.
 * The Blueprint keeps its ForEachLoop over the OptUsed array and calls ApplyOptimization once per
 * element, passing the enum byte straight through -- one node per card, no string comparison.
 */
UCLASS()
class UNREALVIS_API UOptimizationDispatchLib : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/** What is loaded right now. Cheap enough to call per dispatch; not cached, so it cannot go stale. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static EUnrealVisRegime DetectRegime(UObject* WorldContextObject);

	/**
	 * The last regime that was resident this session, which an unload does NOT clear.
	 *
	 * `DetectRegime` answers about the world as it is; ending a run empties the world, so it correctly
	 * returns None and every applicability answer collapses with it. That is right for a lever -- there
	 * is nothing left to pull -- and wrong for a MEASUREMENT, which was taken against data that existed
	 * and does not stop having existed because the actors were destroyed. Read this where the question
	 * is "what was measured", and label the answer with the regime it came from.
	 */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Dispatch")
	static EUnrealVisRegime GetLastResidentRegime();

	// --- WHICH REGIME THE PANEL IS READING ------------------------------------------------------
	//
	// Two different questions had one owner, and the owner was the world:
	//
	//   "which measured cell do I show"  is a property of the MATRIX. The cell exists whether or not
	//                                    anything is loaded, and reading it is not an action on data.
	//   "can I switch this on right now" is a property of the WORLD, and stays with DetectRegime.
	//
	// Tying the first to the world forced a fallback that had to announce itself on every card, and
	// left the matrix unreadable unless the user first loaded a 1.5 GB asset for the regime they wanted
	// to look at. The panel therefore carries a regime of its OWN, browsable with nothing loaded.
	//
	// It cannot contradict the world: while a dataset is resident the panel regime IS the resident one
	// and the override is refused. Without that lock the user could browse the point cloud matrix, press
	// Select, and have the lever land on the molecular scene that is actually loaded -- a mismatch that
	// nothing on screen would reveal.

	/**
	 * The regime the panel reads from: resident if anything is loaded, otherwise the browsed override,
	 * otherwise the last resident one. Never None unless nothing was ever loaded and nothing was chosen.
	 */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static EUnrealVisRegime GetPanelRegime(UObject* WorldContextObject);

	/**
	 * Browse another regime's measured column with nothing loaded.
	 *
	 * @return false, with the reason in OutReport, when a dataset is resident: the panel must agree with
	 *         the world, so the world wins. Refused rather than silently ignored.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static bool SetPanelRegime(UObject* WorldContextObject, EUnrealVisRegime Regime, FString& OutReport);

	/** One line for the panel header: the regime, and whether it is loaded or only being browsed. */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static FString GetPanelRegimeLabel(UObject* WorldContextObject);

	/**
	 * Which pose the panel prefers when a (regime, card) pair was measured from more than one.
	 *
	 * Empty = the first cell found, which is what the panel showed before this existed. "default" names
	 * the cell measured with no pose recorded. See UAblationRunnerLib::GetMeasuredCellsFor.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dispatch")
	static void SetPanelPose(const FString& PoseName);

	UFUNCTION(BlueprintPure, Category = "UnrealVis|Dispatch")
	static FString GetPanelPose();

	/**
	 * The in-run header line: which regime the scene ACTUALLY holds, phrased in the menu's vocabulary
	 * ("DOMAIN : POINT CLOUD").
	 *
	 * Exists because the menu's DomainSelection enum records what the user PICKED, and nothing writes it
	 * back when a dataset is unloaded or another one takes its place -- so a header driven by the enum
	 * states an intention while claiming to state a fact. This reads the world instead.
	 *
	 * Safe as a Text binding: DetectRegime sweeps the actor list three times, which is not something to
	 * run once per frame in a system whose subject is frame cost, so the answer is cached and refreshed
	 * at most every RefreshSeconds.
	 */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static FString GetResidentDomainLabel(UObject* WorldContextObject, float RefreshSeconds = 0.5f);

	/**
	 * Apply (or undo) one optimization, routed to the lever that governs it in the current regime.
	 * @param OptIndex  Value of /Game/SaveData/OptimizationNames. Declared as a BYTE so the enum pin
	 *                  from the panel connects straight in -- UserDefinedEnums are byte-backed, and
	 *                  an int32 here would force a conversion node into every call site.
	 * @param bEnable   true = optimization ON.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static FOptimizationDispatchResult ApplyOptimization(UObject* WorldContextObject, uint8 OptIndex, bool bEnable);

	/**
	 * Same decision, without touching anything. Bind the card's "NOT AVAILABLE" overlay to this
	 * instead of to the DB's `Available` flag: the flag is a static bool that was being read
	 * inverted, this is computed from the data that is actually loaded. §A3.4.2.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static FOptimizationDispatchResult GetApplicability(UObject* WorldContextObject, uint8 OptIndex);

	/** Restore every lever this library can touch to its measurement baseline. Replaces DefaultGameOptimization. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static void ResetAllOptimizations(UObject* WorldContextObject);

	/**
	 * Apply a whole selection at once, against the regime that is resident RIGHT NOW.
	 *
	 * WHY IT IS ONE NODE AND NOT A ForEachLoop THE GRAPH OWNS. The selection has to be reset to the
	 * measurement baseline before it is applied, or a card left over from a previous run keeps acting;
	 * and the reset re-enables Lumen (unrealvis.LumenGI 1), so a graph that resets AFTER applying wipes
	 * the selection and still reports success -- which is indistinguishable, from the outside, from a
	 * card that never worked. Putting both halves behind one call makes that order impossible to get
	 * wrong, and impossible to get wrong differently in the two graphs that need it.
	 *
	 * CALL IT AFTER EVERY DATASET SWITCH, not only at simulation start. Applicability is a function of
	 * what is loaded: a card that reached a lever on the point cloud may reach nothing on a molecule,
	 * and levers set against the previous regime survive the switch silently.
	 *
	 * @param bResetFirst  Leave true unless the caller has just reset by other means.
	 * @param OutSummary   One line per entry, the same text the on-screen trace prints. Show it: this is
	 *                     the difference between "two optimizations applied" and naming which lever each
	 *                     one touched in this regime.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static TArray<FOptimizationDispatchResult> ApplySelection(UObject* WorldContextObject,
		const TArray<uint8>& OptIndices, bool bResetFirst, FString& OutSummary);

	/**
	 * Record what the panel has declared, without touching a lever. Call it when the panel saves.
	 *
	 * The selection has to live somewhere the LOADER can read, and until now it lived only in the UI.
	 * That is the whole of the defect measured on 30 Jul: the readout listed "Lumen GI (Disable)" while
	 * GI was on, because the dataset was loaded after the selection was applied and nothing re-ran it.
	 * A panel that names a lever nobody pulled is worse than one that names nothing -- it is the §A3
	 * failure in its purest form, and it is invisible unless you already know the frame time by heart.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dispatch")
	static void SetSelectedOptimizations(const TArray<uint8>& OptIndices);

	/** What the panel has declared. Empty means baseline, and means it truthfully. */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Dispatch")
	static TArray<uint8> GetSelectedOptimizations();

	/**
	 * Read the panel's selection straight off the PlayerController, by reflection.
	 *
	 * WHY REFLECTION AND NOT A NODE. Measured from the log on 30 Jul: `ApplyGameOptimization` never runs
	 * on the path the user actually takes -- `DefaultGameOptimization` does, so every lever is reset to
	 * baseline and nothing is ever applied. The selection is not lost, though: the panel keeps it, the
	 * HUD reads it back and prints "Opt Used: Lumen GI (Disable)". So the state exists and only the
	 * announcement is missing, which is the one thing this code cannot make the graph do.
	 *
	 * Reading it directly removes the dependency on WHEN, or WHETHER, a Blueprint says anything. It is
	 * a last resort and behaves like one: it never guesses. If the property is absent, or is not an
	 * array of enum bytes, it reports exactly what it found and returns false, rather than
	 * reinterpreting whatever is at that address.
	 *
	 * @param OutReport  What was searched and what was found. Always filled, success or not.
	 * @return true when a selection was recovered and recorded.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static bool HarvestSelectionFromUI(UObject* WorldContextObject, FString& OutReport);

	/**
	 * Re-run the recorded selection against the regime resident NOW.
	 *
	 * Called automatically at the end of every dataset load (UDatasetLoaderLib), which is what makes
	 * "the panel says it, therefore it is set" true by construction instead of by discipline. Exposed
	 * because a Blueprint that changes the world some other way needs the same guarantee.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static TArray<FOptimizationDispatchResult> ReapplySelection(UObject* WorldContextObject, FString& OutSummary);

	/**
	 * Whether the optimization panel can say anything true yet, and why not when it cannot.
	 *
	 * Bind the SELECT OPTIMIZATION button's enabled state to this. Every answer this panel gives is a
	 * function of the loaded regime, so with an empty world it is not merely unhelpful -- it is a wall
	 * of 23 cards reporting NOT AVAILABLE, which reads as a broken tool rather than as an unmet
	 * precondition. The precondition is the taxonomy's own claim: which optimization bites is a
	 * property of the DATA, so the data has to come first.
	 */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static bool CanChooseOptimizations(UObject* WorldContextObject, FString& OutReason);

	/**
	 * The card's "NOT AVAILABLE" overlay, as one call.
	 *
	 * It exists because the previous binding read the DB's `Available` bool WITHOUT NEGATING IT, so
	 * a ticked box hid the card: the panel told the user the opposite of the truth. Returning the
	 * visibility directly leaves no polarity for a graph to get wrong, and no second source of truth
	 * to keep in sync -- the answer comes from the loaded data, not from a static flag.
	 *
	 * @param OutReason  Why it is unavailable. Show it on the card: "it does not apply" is only
	 *                   useful to a domain user together with "because ...".
	 */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static ESlateVisibility GetUnavailableOverlayVisibility(UObject* WorldContextObject, uint8 OptIndex, FString& OutReason);

	/** Same decision as a plain bool, for callers that are not a Visibility binding. */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static bool IsOptimizationAvailable(UObject* WorldContextObject, uint8 OptIndex);

	// -------------------------------------------------------------------------------------------
	// SELECTION OWNERSHIP.
	//
	// Measured on the running app, 31 Jul: the panel showed "Selected" on Nanite Virtualized Geometry
	// while that same card carried its own NOT AVAILABLE overlay, and Start Simulation announced four
	// optimizations -- Lumen, Occlusion, Nanite, Frustum -- of which the regime could pull at most two.
	// Deselecting a card changed neither.
	//
	// The cause is that the selection had two owners. The Blueprint kept it in DB_Optimization (a
	// SaveGame, so it also PERSISTS BETWEEN SESSIONS and accumulates), while dispatch kept its own
	// mirror, and neither was ever pruned against the loaded regime. Two arrays that disagree produce
	// exactly this: a panel that announces levers nobody will pull.
	//
	// These functions make the C++ the single owner and write the answer BACK into the property the
	// widgets already read, so the existing Blueprints keep working and start telling the truth
	// without being rewired.
	// -------------------------------------------------------------------------------------------

	/**
	 * Flip one card and apply the consequence immediately. Returns the state the card is now in.
	 *
	 * Replaces a Select/Deselect pair whose "deselect" branch was writing to an array the panel never
	 * read back. One node on the button, one binding on the label, no polarity left to get wrong.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static bool ToggleOptimization(UObject* WorldContextObject, uint8 OptIndex, FString& OutReport);

	/** Bind the card's Selected/Select label to this. It is the same array dispatch will apply. */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Dispatch")
	static bool IsOptimizationSelected(uint8 OptIndex);

	/** Empty the selection, everywhere it is held, and put every lever back to baseline. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static void ClearSelection(UObject* WorldContextObject);

	/**
	 * Drop every selected card that cannot reach a lever in the regime loaded right now.
	 *
	 * Runs automatically at the end of ReapplySelection, i.e. after every dataset load. This is what
	 * stops a choice made against the point cloud from being announced over a molecule -- the entry is
	 * removed and the reason is reported, rather than being carried forward and silently skipped.
	 *
	 * @return how many entries were dropped.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static int32 PruneSelectionToRegime(UObject* WorldContextObject, FString& OutReport);

	/**
	 * The Start Simulation line, built from what will ACTUALLY be pulled.
	 *
	 * The widget's own version reads the SaveGame array and prints names. This prints name -> lever for
	 * the entries that apply, and names the ones that will be skipped together with why, so the caution
	 * line stops being a list of intentions and becomes a list of consequences.
	 */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static FString GetSelectionSummaryText(UObject* WorldContextObject);

	/**
	 * Write the C++ selection back into whatever property the widgets read.
	 *
	 * The inverse of HarvestSelectionFromUI, and equally defensive: it writes only into properties whose
	 * shape it recognises, and reports every object it touched. Called by the functions above; exposed
	 * because a Blueprint that rebuilds its list wants to re-sync afterwards.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static bool PushSelectionToUI(UObject* WorldContextObject, FString& OutReport);

	/**
	 * One short line for the card: what this optimization would do to the data loaded right now.
	 *
	 * With NOTHING loaded it says applicability is unknown -- not unavailable. The distinction is the
	 * whole fix for the panel being unusable before a dataset exists: an unmet precondition is not a
	 * missing feature, and a choice made now is recorded and applied when the data arrives.
	 */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Dispatch", meta = (WorldContext = "WorldContextObject"))
	static FString GetCardStatusText(UObject* WorldContextObject, uint8 OptIndex);

	/**
	 * Compare the C++ mirror table against /Game/SaveData/OptimizationNames.
	 * Returns false and fills OutReport if any index disagrees -- i.e. the enum was reordered or
	 * renamed and dispatch can no longer be trusted. Call it once at panel construction: a tool
	 * that silently misdispatches is exactly the failure this file exists to remove.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Dispatch")
	static bool VerifyEnumMirror(FString& OutReport);

	/** Display name for an index, read from the asset. Empty if out of range. */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Dispatch")
	static FString GetOptimizationName(int32 OptIndex);
};
