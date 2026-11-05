// UnrealVis — whisker/band -> optimization coupling for the point-cloud regime.
//
// The two-way whisker selects a BAND on a per-element confidence/relevance scalar.
// Inside the band  -> keep at full fidelity.
// Outside the band -> drop from the render entirely.
//
// On the LiDAR regime the engine already exposes per-point visibility, so the band
// maps directly onto rendering cost: hidden points leave the octree node selection,
// which lowers Visible Points, draw calls and submission time. The delta is therefore
// MEASURABLE (stat LidarPointCloud) instead of merely visual.
//
// MAPPING (measured 25 Jul 2026, and the reason this file has two modes):
// a LINEAR map from the [0,1] handle onto [ScalarMin, ScalarMax] is useless on skewed
// data. On the Amsterdam AHN tile the upper HALF of the elevation range holds 9.636 of
// 29.219.688 points (0,03 %) because a single church spire sets the maximum: half the
// whisker's travel changed nothing. PERCENTILE mode maps the handles onto the empirical
// CDF instead, so the band width IS the fraction of data kept. Default = percentile.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "LidarBandFilter.generated.h"

class AActor;
class ULidarPointCloud;

/** Per-point scalar the band is applied to. */
UENUM(BlueprintType)
enum class ELidarBandScalar : uint8
{
	/** World-space Z of the point. Proxy for "height above ground". */
	Elevation		UMETA(DisplayName = "Elevation (Z)"),
	/** LAS return intensity, stored by the importer in Color.A (bit-shifted to 0-255). */
	Intensity		UMETA(DisplayName = "Intensity (Color.A)"),
	/** Perceptual luminance of the RGB colour. */
	Luminance		UMETA(DisplayName = "Luminance (RGB)"),
	/** ASPRS classification id, 0-31. */
	Classification	UMETA(DisplayName = "Classification ID")
};

/** How the [0,1] handles are mapped onto scalar values. */
UENUM(BlueprintType)
enum class ELidarBandMapping : uint8
{
	/** Handle 0.25 -> the value at 25 % of the scalar's RANGE. Fails on skewed data. */
	Linear			UMETA(DisplayName = "Linear (range)"),
	/** Handle 0.25 -> the value at the 25th PERCENTILE. Band width = fraction of data. */
	Percentile		UMETA(DisplayName = "Percentile (CDF)")
};

/** What a band application actually cost and delivered. Everything here is measured. */
USTRUCT(BlueprintType)
struct FLidarBandResult
{
	GENERATED_BODY()

	/** Points left visible after the band. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	int64 VisiblePoints = 0;

	/** Points in the cloud, visible or not. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	int64 TotalPoints = 0;

	/** VisiblePoints / TotalPoints, 0..1. This is the fidelity actually delivered. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	float VisibleFraction = 0.f;

	/** Wall-clock cost of applying the band, milliseconds. Reported, never hidden. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	float ApplyMilliseconds = 0.f;

	/** Absolute scalar values the normalised band resolved to. */
	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	float BandMinAbsolute = 0.f;

	UPROPERTY(BlueprintReadOnly, Category = "UnrealVis|Band")
	float BandMaxAbsolute = 0.f;
};

/**
 * Couples a normalised [0,1] band -- the output of the whisker (URangeSlider) -- to
 * per-point visibility on a LiDAR point cloud.
 */
UCLASS()
class UNREALVIS_API ULidarBandFilterLib : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/**
	 * Apply a band. Points whose scalar falls inside [NormMin, NormMax] stay visible,
	 * the rest are hidden. NormMin/NormMax are 0..1; how they map onto scalar values is
	 * decided by Mapping (percentile by default -- see the note at the top of this file).
	 *
	 * @param bInvert  Keep the points OUTSIDE the band instead (the materials workflow
	 *                 wants the ambiguous middle; a biologist wants one extreme).
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Band", meta = (DefaultToSelf = "PointCloudActor"))
	static FLidarBandResult ApplyBand(AActor* PointCloudActor, ELidarBandScalar Scalar,
		float NormMin = 0.f, float NormMax = 1.f, bool bInvert = false,
		ELidarBandMapping Mapping = ELidarBandMapping::Percentile);

	/** Make every point visible again. Resets to the baseline used by the benchmarks. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Band", meta = (DefaultToSelf = "PointCloudActor"))
	static void ClearBand(AActor* PointCloudActor);

	/**
	 * WIDGET ENTRY POINT -- the whole OnValueChanged handler of the whisker, in one node.
	 *
	 * Exists because ApplyBand takes the point-cloud ACTOR and a widget has no sensible way to hold
	 * one: DefaultToSelf resolves to the widget itself, and asking the Blueprint to iterate actors
	 * turns a two-node handler into a graph nobody will maintain. This resolves the cloud from the
	 * world, applies the band, and formats the readout the panel has to display.
	 *
	 * OutReadout is not decoration. The band IS the fidelity/cost tradeoff of SS 4-bis, so the panel
	 * must state the fidelity actually delivered (kept / total, and the absolute band) next to the
	 * cost -- otherwise the user moves a handle and the tool tells them nothing they can report.
	 *
	 * @param MinIntervalSeconds  Throttle. ApplyBand scans EVERY point (29,2 M on the AHN tile), and
	 *        OnValueChanged fires once per mouse-move frame, so an unthrottled drag scans hundreds of
	 *        millions of points and the slider feels welded. Below this interval the call is skipped
	 *        and the LAST result is returned unchanged -- bApplied says which happened, so a skip can
	 *        never be mistaken for a measurement (SS 3.4). Pass 0 to force, which is what a benchmark
	 *        or a scripted A/B must do.
	 * @param bApplied  false = throttled, the returned struct is the previous one.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Band", meta = (WorldContext = "WorldContextObject", AdvancedDisplay = "Scalar,bInvert,Mapping,MinIntervalSeconds"))
	static FLidarBandResult ApplyBandFromWhisker(UObject* WorldContextObject, float NormMin, float NormMax,
		FText& OutReadout, bool& bApplied,
		ELidarBandScalar Scalar = ELidarBandScalar::Elevation, bool bInvert = false,
		ELidarBandMapping Mapping = ELidarBandMapping::Percentile, float MinIntervalSeconds = 0.15f);

	/** Companion to ApplyBandFromWhisker: clears the band on the cloud in this world. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Band", meta = (WorldContext = "WorldContextObject"))
	static void ClearBandInWorld(UObject* WorldContextObject, FText& OutReadout);

	/**
	 * Measured min/max of the scalar over the whole cloud (X = min, Y = max).
	 * Needed to report the band in physical units, not just 0..1.
	 */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Band", meta = (DefaultToSelf = "PointCloudActor"))
	static FVector2D GetScalarRange(AActor* PointCloudActor, ELidarBandScalar Scalar);

	/** Scalar value at percentile Q (0..1) of the empirical distribution. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Band", meta = (DefaultToSelf = "PointCloudActor"))
	static float GetScalarQuantile(AActor* PointCloudActor, ELidarBandScalar Scalar, float Q);

	/** Visible / total, without touching anything. For telemetry read-back. */
	UFUNCTION(BlueprintPure, Category = "UnrealVis|Band", meta = (DefaultToSelf = "PointCloudActor"))
	static void GetPointCounts(AActor* PointCloudActor, int64& OutVisible, int64& OutTotal);

	/** Drops the cached distributions. Call after editing the cloud's points. */
	UFUNCTION(BlueprintCallable, Category = "UnrealVis|Band")
	static void InvalidateDistributionCache();

private:
	/** Resolves actor -> cloud, whatever the actor type, and makes sure nodes are resident. */
	static ULidarPointCloud* ResolveCloud(AActor* PointCloudActor, bool bLoadAllNodes);
};
