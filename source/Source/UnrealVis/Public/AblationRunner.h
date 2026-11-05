// UnrealVis -- the ablation runs itself.
//
// WHY THIS EXISTS. Every number in Data_Numbers was taken by hand: load, type a console command,
// hold the camera still, read an overlay, screenshot it, transcribe it. That protocol produced good
// data and it does not scale -- it is the reason ~48 of the 69 (optimization x regime) cells are
// still empty, and the reason the ones that exist carry a "one reading per configuration, not three"
// caveat (Data_Numbers §A.3). It is also where the measurement traps live: a frame rate capped at 60
// hides a doubling of GPU cost (§C.1), a reading taken right after a toggle measures the point cloud
// rebuilding its vertex buffers rather than the optimization (§F.5a), and a single sample cannot tell
// an effect from run-to-run noise.
//
// So the protocol is moved into code. One command walks the catalogue against the loaded regime,
// and for EACH applicable card measures a fresh baseline and the optimization back to back, with the
// engine's own per-thread split. The output is the JSON the radar reads and a markdown table ready to
// paste into Data_Numbers, so nothing is transcribed by hand.
//
// WHAT IT GUARANTEES, and each of these is a trap it exists to close:
//   - The frame cap is removed for the duration and restored afterwards. A capped run cannot measure.
//   - Every phase discards WarmupFrames before it samples anything. Toggling a lever dirties render
//     state; the frames that follow measure the rebuild, not the steady state.
//   - The baseline is re-measured BEFORE EVERY CARD, not once for the whole run. Thermal drift and
//     streaming settle then cancel out of each ratio instead of accumulating into the last card.
//   - It reports median, min and max over the sampled frames. A single number cannot be checked
//     against the 8.4 % noise threshold; three can.
//   - It refuses to run when the applicability of the loaded regime says nothing applies, instead of
//     producing a table of zeros.
//
// WHAT IT DOES NOT CAPTURE, deliberately: draw calls, primitives and points kept. Those counters are
// blind on two of the three regimes (impostors §A.3.4, Nanite §D.3.1) and stale right after a toggle
// on the third (§F.5b), so a number here would be wrong in exactly the cases that matter. They stay
// with the curated cells in data/numbers/ablation.json, where each one carries its own instrument.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "OptimizationDispatch.h"
#include "AblationRunner.generated.h"

/** One metric over a sampled window. Three numbers, because one cannot be checked against noise. */
USTRUCT(BlueprintType)
struct FAblationStat
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") float Median = 0.f;
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") float Min = 0.f;
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") float Max = 0.f;

	/** (Max - Min) / Median, percent. Above the 8.4 % noise threshold the window itself is unstable. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") float SpreadPct = 0.f;
};

/** One measured configuration: the engine's own thread split, which is the honest decomposition. */
USTRUCT(BlueprintType)
struct FAblationSample
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") FAblationStat Frame;
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") FAblationStat Game;
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") FAblationStat Render;
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") FAblationStat RHI;
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") FAblationStat GPU;

	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") int32 FramesSampled = 0;
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") bool bValid = false;
};

/** One cell of the optimization x regime matrix, measured. This is what the radar draws. */
USTRUCT(BlueprintType)
struct FAblationCell
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") EUnrealVisRegime Regime = EUnrealVisRegime::None;
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") int32 OptIndex = -1;
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") FString OptName;

	/** Applies / InertHere, as the dispatch judged it BEFORE measuring. Kept so the two can disagree. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") EOptApplicability Applicability = EOptApplicability::NotImplemented;

	/** The exact lever string that was pulled. A reviewer can retype it. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") FString Lever;

	/**
	 * Where the camera was. Part of the identity of the cell, not a caption.
	 *
	 * §C.3 measured frustum culling at 2.96x from street level and at exactly zero from overview: same
	 * lever, same data, same settings, opposite verdicts. Two cells that differ only by pose are two
	 * different results, so the pose is part of the key -- without it the second run silently replaces
	 * the first and the interaction that IS the finding disappears.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") FString Pose;

	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") FAblationSample Baseline;
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") FAblationSample Optimized;

	/** baseline / optimized on the median. > 1 is a gain. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") float FrameRatio = 1.f;
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") float GpuRatio = 1.f;

	/** Change in frame time, percent. Negative = faster. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") float FrameDeltaPct = 0.f;

	/**
	 * How far the scene drifted while this cell was measured, percent.
	 *
	 * The baseline is sampled BEFORE and AFTER the optimized window, and Baseline holds their mean; this
	 * is the disagreement between the two. Measured on the first full run (31 Jul): the point cloud's
	 * baseline climbed 7.20 -> 18.07 ms across five consecutive cards, because the octree keeps loading
	 * nodes for the first minute. With a one-sided baseline that rise lands entirely on the optimized
	 * window and prints an optimization as a REGRESSION -- which is what +22.4 % on the LOD card was.
	 *
	 * Bracketing cancels a linear drift exactly. This field is what is left: report it, and treat a cell
	 * whose drift is comparable to its own effect as not yet measured.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") float BaselineDriftPct = 0.f;

	/**
	 * False when |FrameDeltaPct| is inside the 8.4 % run-to-run threshold of §C.2.
	 *
	 * This is the field that keeps the tool honest: an optimization whose effect does not clear the
	 * noise floor has not been shown to do anything, and the panel must say so rather than draw a
	 * polygon slightly different from the baseline's.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") bool bAboveNoise = false;

	/**
	 * True when the optimization was measured to remove essentially all of the frame's work.
	 *
	 * Set at 20x or better, because that is the signature of the failure mode measured on 29 Jul:
	 * CullDistance 200 on the molecular regime "won" 14.2x by emptying the screen. A ratio that large
	 * is a prompt to LOOK at the render, not a result -- and the flag travels with the cell so nobody
	 * has to remember which afternoon it was.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Ablation") bool bVerifyVisually = false;
};

/**
 * Runs the ablation for whatever is loaded, or for all three datasets in sequence.
 *
 * The run is asynchronous by necessity -- it spans hundreds of frames -- so it is driven from the
 * core ticker and reports through the log. Start it and leave the machine alone.
 */
UCLASS()
class UNREALVIS_API UAblationRunnerLib : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/**
	 * Measure every applicable card of the CURRENT regime.
	 *
	 * @param SampleFrames  Frames averaged per phase. 60 is enough at 100 fps; raise it on a slow scene.
	 * @param WarmupFrames  Frames discarded after each toggle. Do not lower it below ~30 on the point
	 *                      cloud: ExecuteActionOnAllPoints dirties every node and the rebuild reads as
	 *                      an anti-result (§F.5a).
	 * @param bAllDatasets  Load molecular, then point cloud, then CT, measuring each. The whole matrix
	 *                      from one command; the loader blocks, so the sequence is safe to chain.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Ablation", meta = (WorldContext = "WorldContextObject"))
	static bool StartAblation(UObject* WorldContextObject, int32 SampleFrames, int32 WarmupFrames,
		bool bAllDatasets, FString& OutReason);

	/** Abort. Levers are restored to the measurement baseline and whatever was measured is written out. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Ablation")
	static void StopAblation();

	UFUNCTION(BlueprintPure, Category = "UnrealVis|Ablation")
	static bool IsAblationRunning();

	/** Progress, for a UI that wants to show it: "3 / 11 (Frustum Culling, sampling)". */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Ablation")
	static FString GetAblationProgress();

	/** Everything measured so far, this session. */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Ablation")
	static TArray<FAblationCell> GetMeasuredCells();

	/**
	 * The one cell the radar needs. False when that (regime, card) pair has never been measured --
	 * which the widget must render as "not measured", never as zeros.
	 *
	 * Returns the FIRST match. When a pair carries more than one pose, prefer GetMeasuredCellsFor and
	 * say which one is being shown -- see the comment there for why picking silently is not an option.
	 */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Ablation")
	static bool GetMeasuredCell(EUnrealVisRegime Regime, int32 OptIndex, FAblationCell& OutCell);

	/**
	 * EVERY cell measured for that (regime, card) pair -- normally one, sometimes several.
	 *
	 * A pair is not a unique key: the pose is part of the identity of a cell (see FAblationCell::Pose).
	 * Frustum culling on the point cloud is measured twice, and the two cells disagree completely --
	 * 43.98 -> 43.00 ms from the default overview, 19.41 -> 6.44 ms from CAM_Street. Same lever, same
	 * data, opposite verdicts, because the culling result is a property of the pose as much as of the
	 * data; that interaction is one of the paper's findings.
	 *
	 * A lookup that returns one of them without naming it would therefore publish "frustum culling does
	 * nothing here" or "frustum culling triples the frame rate" depending on which run happened to be
	 * written first. The plural form exists so the caller is forced to notice, name the pose it draws,
	 * and say how many others exist.
	 *
	 * @return how many were found.
	 */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Ablation")
	static int32 GetMeasuredCellsFor(EUnrealVisRegime Regime, int32 OptIndex, TArray<FAblationCell>& OutCells);

	/**
	 * Load previously measured cells from an ablation JSON.
	 *
	 * Called automatically on first use with data/numbers/ablation.json, so the panel shows the numbers
	 * already in the repository without anyone having to re-run anything. Cells measured this session
	 * take precedence over loaded ones: a fresh measurement beats a stored one, always.
	 *
	 * @param JsonPath  Empty = the default repository path, then the Saved fallback.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Ablation")
	static int32 LoadMeasuredCells(const FString& JsonPath);

	/** Where the last run was written. Empty if nothing has been written this session. */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Ablation")
	static FString GetLastReportPath();
};
