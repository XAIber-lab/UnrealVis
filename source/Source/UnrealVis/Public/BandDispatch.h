// UnrealVis -- regime-aware dispatch for the TWO-WAY WHISKER (the band on a per-element scalar).
//
// WHY THIS EXISTS.
// The whisker already exists in WB_SimulationHUD, labelled "Data Quality 0.0-1.0". Its
// OnValueChanged drives FilterMin/FilterMax of the FPS chart -- a TEMPORAL BRUSH on telemetry.
// So the label says DATA and the behaviour is TIME. That mismatch is R1.13 in the flesh: the
// reviewer could not tell whether the whisker selected a region of the molecule or a window of
// the frame trace, because the paper described both and the widget did the second.
// This library gives that widget the behaviour its label promises, on ALL THREE regimes, through
// one node. The chart brush stays where it belongs (on the chart widget), separately labelled.
//
// WHAT THE BAND IS FOR (SS 4-bis).
// Spend rendering fidelity where the data has fidelity to spend. Two handles select a BAND on a
// per-element confidence/relevance scalar; inside the band -> full fidelity, outside -> dropped.
//
// THE PART THAT MAKES IT USEFUL TO A DOMAIN EXPERT: REALLOCATION.
// A band that only REMOVES is species "reduction" and buys the expert nothing but frame rate they
// did not ask for. When bReallocate is on, the budget freed by the discarded elements is handed
// BACK to the elements inside the band, so the frame time stays roughly constant and what the user
// is actually looking at gets DENSER. That is species "allocation" -- the third species of the
// taxonomy, until now demonstrated only by the engine's own native dial (ScreenCenterImportance,
// whose importance function is SCREEN POSITION). The whisker is the same device with importance =
// a scalar of the DATA, which the engine cannot know. Narrowing the question makes the system
// faster, not slower.
//
// HONESTY, PER REGIME -- do not flatten this, it IS a finding (same shape as R1.2):
//   PointCloud  the band REMOVES DATA        -> measurable frame delta (measured: 1.57x at 9.3 %)
//   NaniteSurface the band LIGHTS PIXELS     -> delta ~ 0 until the mask path is measured
//   Molecular   the band buys NO FRAME       -> base pass is 0.15 ms; it is selection, not speed
// One gesture, three outcomes. The tool reports which one it just did instead of implying a gain.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "OptimizationDispatch.h"   // EUnrealVisRegime
#include "BandDispatch.generated.h"

/**
 * Which per-element scalar the band applies to. Auto picks the canonical scalar of the regime
 * that is loaded, which is what the single HUD slider needs (the user does not pick a channel,
 * they drag two handles).
 */
UENUM(BlueprintType)
enum class EBandScalar : uint8
{
	/**
	 * Canonical scalar of the loaded regime: elevation (LiDAR), |grad I| (CT), B-factor (molecular).
	 *
	 * CT NOTE -- Auto resolves to the GRADIENT, not the intensity, and that is deliberate. On an
	 * isosurface every vertex sits near the isovalue by construction, so the intensity is degenerate:
	 * measured, it keeps 61.53 % of vertices at BandWidth 0.02 and 89.82 % at 0.05
	 * (code/materials/XCT_material_setup.md). A band on it cannot isolate anything, it just tints the
	 * whole specimen -- which is exactly what the panel produced before this default was corrected.
	 * Ask for CtIntensity explicitly if you want it; nothing silently routes there any more.
	 */
	Auto			UMETA(DisplayName = "Auto (canonical for regime)"),

	// --- point cloud ---
	Elevation		UMETA(DisplayName = "LiDAR: elevation (Z)"),
	Intensity		UMETA(DisplayName = "LiDAR: return intensity"),
	Luminance		UMETA(DisplayName = "LiDAR: luminance"),
	Classification	UMETA(DisplayName = "LiDAR: ASPRS class"),

	// --- CT isosurface ---
	/** Normalised CT intensity baked in vertex colour .R by ct_export_mesh.py. */
	CtIntensity		UMETA(DisplayName = "CT: intensity (vertex .R)"),
	/** |grad I| baked in vertex colour .G. Needs the re-bake; this is the fibre-break detector. */
	CtGradient		UMETA(DisplayName = "CT: gradient |grad I| (vertex .G)"),

	// --- molecular ---
	/** Crystallographic temperature factor: per-atom positional disorder. */
	BFactor			UMETA(DisplayName = "Molecular: B-factor"),
	/** Per-atom occupancy, 0..1. */
	Occupancy		UMETA(DisplayName = "Molecular: occupancy")
};

/** What the band did. Every field is measured or resolved -- nothing here is asserted. */
USTRUCT(BlueprintType)
struct FBandDispatchResult
{
	GENERATED_BODY()

	/** True only if a mechanism was actually driven. False for throttled and for unsupported. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	bool bApplied = false;

	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	EUnrealVisRegime Regime = EUnrealVisRegime::None;

	/** Resolved scalar name, e.g. "elevation" / "CT intensity" / "B-factor". Shown in the readout. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	FString ScalarName;

	/**
	 * What the band does in THIS regime, in the taxonomy's own words:
	 * "removes data" / "lights pixels" / "selects, no frame cost". Never a generic "applied".
	 */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	FString Effect;

	/** Elements kept / total. Zero total means the regime does not count elements CPU-side (CT). */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	int64 KeptElements = 0;

	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	int64 TotalElements = 0;

	/** KeptElements / TotalElements, 0..1. The fidelity the band is actually delivering. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	float KeptFraction = 1.f;

	/** The normalised handles resolved into the scalar's own units. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	float BandMinAbsolute = 0.f;

	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	float BandMaxAbsolute = 0.f;

	/** Wall-clock cost of applying the band, ms. Reported, never hidden (it is not free). */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	float ApplyMilliseconds = 0.f;

	/** True when freed budget was handed back to the surviving elements (species: allocation). */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	bool bReallocated = false;

	/**
	 * Detail gain inside the band from the reallocation, as a multiplier on the per-element budget
	 * (1.0 = nothing given back). This is the number the expert cares about: "the thing I am looking
	 * at is now Nx denser at the same frame time".
	 */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	float DetailGain = 1.f;

	/**
	 * True when the handles were mapped through the empirical distribution (percentiles), false when
	 * they are raw normalised scalar values. Only the point-cloud and molecular paths do the former.
	 * The readout MUST NOT print "p10-p90" for a path that never computed a percentile: claiming a
	 * semantics the code does not implement is the same defect the panel audit found in the cards.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	bool bPercentileHandles = false;

	/**
	 * How many mechanisms the band actually reached: material slots (CT), components (point cloud),
	 * instancers (molecular). Zero with bApplied true is impossible by construction; showing it is what
	 * makes "the toggle did not arrive" distinguishable from "the toggle did not bite" -- the exact
	 * confusion the optimization cards were criticised for (Findings SS A3).
	 */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	int32 TargetsTouched = 0;

	/** Why, when something did not happen. Never empty on failure. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	FString Note;
};

/**
 * One node for the whisker's OnValueChanged, whatever dataset is loaded.
 * Mirrors UOptimizationDispatchLib deliberately: detect the regime from the world, route to the
 * mechanism that governs the band THERE, and return what it did as data the panel can display.
 */
UCLASS()
class UNREALVIS_API UBandDispatchLib : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/**
	 * WIDGET ENTRY POINT. Wire the whisker's OnValueChanged straight into this.
	 *
	 * @param NormMin/NormMax  The two handles, 0..1. On the point cloud these are PERCENTILES of the
	 *        empirical distribution, not fractions of the range: a linear map is useless on skewed
	 *        data (measured -- half the travel of the handle changed 0.03 % of the AHN tile because
	 *        one church spire set the maximum).
	 * @param bIsolate  Outside the band is hidden (true) or merely de-emphasised (false). The CT
	 *        material can do both; hiding is what "find the broken fibres" needs.
	 * @param HighlightStrength  CT only, 0..1: how hard the hot colour is blended over the colormap
	 *        inside the band. THIS WAS HARD-CODED TO 1 AND IS WHY THE SPECIMEN READ PINK: the
	 *        defect highlighter was on at full strength in every capture, including the ones meant to
	 *        show the data faithfully. 0 = faithful view (perceptual colormap on a lit surface, what a
	 *        materials scientist expects); 1 = defect-hunt view, which is an ANALYTIC view and has to be
	 *        captioned as one. Ignored by the other two regimes.
	 * @param bReallocate  Hand the freed budget back inside the band. TRUE is what an expert wants.
	 *        MUST BE FALSE IN A BENCHMARK: the measured series of Data_Numbers SS F are pure
	 *        reduction at a fixed budget, and silently raising the budget would make them
	 *        irreproducible while still looking like a valid reading (SS 3.4).
	 * @param MinIntervalSeconds  Throttle. The point-cloud path scans every point (29.2 M on the AHN
	 *        tile) and OnValueChanged fires once per drag frame. Below this interval the call is
	 *        SKIPPED and the previous result returned; bApplied distinguishes the two, so a skip can
	 *        never be read as "the band kept nothing". Pass 0 to force (benchmarks, scripted A/B).
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Band",
		meta = (WorldContext = "WorldContextObject",
			AdvancedDisplay = "Scalar,bInvert,bIsolate,HighlightStrength,bReallocate,MinIntervalSeconds"))
	static FBandDispatchResult ApplyBand(UObject* WorldContextObject, float NormMin, float NormMax,
		FText& OutReadout,
		EBandScalar Scalar = EBandScalar::Auto, bool bInvert = false, bool bIsolate = true,
		float HighlightStrength = 1.f,
		bool bReallocate = true, float MinIntervalSeconds = 0.15f);

	/** Restore every element and undo any reallocation. This is the benchmark baseline. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Band", meta = (WorldContext = "WorldContextObject"))
	static FBandDispatchResult ClearBand(UObject* WorldContextObject, FText& OutReadout);

	/**
	 * What the whisker will act on if dragged right now, for the label next to the slider.
	 * Answers before the user touches anything -- same contract as GetApplicability on the panel.
	 */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Band", meta = (WorldContext = "WorldContextObject"))
	static void DescribeBandTarget(UObject* WorldContextObject, EBandScalar Scalar,
		FString& OutScalarName, FString& OutEffect, bool& bOutSupported);

	/**
	 * The slider's caption for the dataset that is loaded RIGHT NOW: scalar, unit, and how the two
	 * handles are mapped. Bind the HUD label to this instead of typing a string into the Designer.
	 *
	 * A fixed caption is wrong on two regimes out of three, and wrong in a way nobody would catch by
	 * looking: the handles keep moving and the numbers keep updating, they are simply describing the
	 * wrong quantity. Worse, the mapping itself differs -- the point-cloud and molecular paths run the
	 * handles through the empirical distribution (percentiles), the CT path does not (raw normalised
	 * gradient), and printing "percentile" over a path that never computed one is a claim about the
	 * data that the code does not make. Same rule as FBandDispatchResult::bPercentileMapped.
	 */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Band", meta = (WorldContext = "WorldContextObject"))
	static FText GetBandAxisLabel(UObject* WorldContextObject, EBandScalar Scalar = EBandScalar::Auto);

	/** Last result, without re-applying. For telemetry rows and for the CSV exporter. */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Band")
	static FBandDispatchResult GetLastBandResult();

private:
	static FBandDispatchResult DispatchPointCloud(UObject* World, float NormMin, float NormMax,
		EBandScalar Scalar, bool bInvert, bool bReallocate);
	static FBandDispatchResult DispatchNaniteSurface(UObject* World, float NormMin, float NormMax,
		EBandScalar Scalar, bool bInvert, bool bIsolate, float HighlightStrength);
	static FBandDispatchResult DispatchMolecular(UObject* World, float NormMin, float NormMax,
		EBandScalar Scalar, bool bInvert);

	/** Formats the readout. A fidelity control that shows only handle positions is not reportable. */
	static FText BuildReadout(const FBandDispatchResult& R, float NormMin, float NormMax);
};
