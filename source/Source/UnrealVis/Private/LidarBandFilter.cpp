#include "LidarBandFilter.h"

#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "LidarPointCloud.h"
#include "LidarPointCloudActor.h"
#include "LidarPointCloudComponent.h"
#include "LidarPointCloudShared.h"
#include "HAL/IConsoleManager.h"
#include "Templates/TypeHash.h"

// CONTEXT OUTSIDE THE INTERVAL (30 Nov 2026). Without it the module removes every point outside the
// interval, which is a data-driven filter: the review of 30 Nov reads it as filtering, not as an
// allocation of fidelity. With N > 1, one point in N outside the interval stays visible, so the region
// the task needs keeps full detail and the rest of the tile stays on screen as a sparse context. The
// sample is picked by a hash of the point's position: spatially uniform (it does not follow scan order)
// and stable, so the same points come back every time the band is applied.
static TAutoConsoleVariable<int32> CVarBandContext(
	TEXT("unrealvis.BandContext"),
	0,
	TEXT("Points kept outside the band: 0 = none (the band removes them all), N > 1 = one point in N, "
		 "picked by a hash of its position. Applies the next time a band is applied."),
	ECVF_Default);

namespace
{
	/** True for one point in Stride, decided by the point's position only. */
	bool IsContextPoint(const FLidarPointCloudPoint* Point, int32 Stride)
	{
		if (Stride <= 1)
		{
			return Stride == 1;
		}
		const uint32 H = HashCombineFast(HashCombineFast(GetTypeHash(Point->Location.X), GetTypeHash(Point->Location.Y)),
			GetTypeHash(Point->Location.Z));
		// Multiplicative mix: the raw float bits of neighbouring points share their high bits.
		return ((H * 2654435761u) >> 7) % (uint32)Stride == 0;
	}

	/** Bins of the cached histogram. 4096 gives a quantile resolution of 1/4096 of the range. */
	constexpr int32 NumHistogramBins = 4096;

	float GetScalar(const FLidarPointCloudPoint* Point, ELidarBandScalar Scalar)
	{
		switch (Scalar)
		{
		case ELidarBandScalar::Elevation:		return Point->Location.Z;
		case ELidarBandScalar::Intensity:		return (float)Point->Color.A;
		case ELidarBandScalar::Luminance:		return 0.299f * Point->Color.R + 0.587f * Point->Color.G + 0.114f * Point->Color.B;
		case ELidarBandScalar::Classification:	return (float)Point->ClassificationID;
		default:								return 0.f;
		}
	}

	/**
	 * Empirical distribution of one scalar over one cloud: range + histogram.
	 * Cached because dragging the whisker must not rescan 29 M points per frame.
	 */
	struct FScalarDistribution
	{
		float Min = 0.f;
		float Max = 0.f;
		int64 Count = 0;
		TArray<int64> Bins;

		bool IsValid() const { return Count > 0 && Max > Min; }

		/** Inverse CDF. Q in 0..1 -> scalar value, linearly interpolated inside the bin. */
		float Quantile(float Q) const
		{
			if (!IsValid())
			{
				return Min;
			}

			Q = FMath::Clamp(Q, 0.f, 1.f);
			const int64 Target = (int64)(Q * (double)Count);
			const float BinWidth = (Max - Min) / NumHistogramBins;

			int64 Cumulative = 0;
			for (int32 BinIndex = 0; BinIndex < NumHistogramBins; ++BinIndex)
			{
				const int64 Next = Cumulative + Bins[BinIndex];
				if (Next >= Target)
				{
					const float WithinBin = Bins[BinIndex] > 0
						? (float)((double)(Target - Cumulative) / (double)Bins[BinIndex])
						: 0.f;
					return Min + (BinIndex + WithinBin) * BinWidth;
				}
				Cumulative = Next;
			}

			return Max;
		}
	};

	/** Key: cloud + scalar. The octree iteration is single-threaded, so no locking needed. */
	TMap<TPair<TWeakObjectPtr<ULidarPointCloud>, ELidarBandScalar>, FScalarDistribution> GDistributionCache;

	const FScalarDistribution& GetDistribution(ULidarPointCloud* Cloud, ELidarBandScalar Scalar)
	{
		const TPair<TWeakObjectPtr<ULidarPointCloud>, ELidarBandScalar> Key(Cloud, Scalar);
		if (const FScalarDistribution* Cached = GDistributionCache.Find(Key))
		{
			return *Cached;
		}

		FScalarDistribution Distribution;

		// Pass 1 - range.
		float Min = TNumericLimits<float>::Max();
		float Max = TNumericLimits<float>::Lowest();
		int64 Count = 0;

		Cloud->ExecuteActionOnAllPoints([&Min, &Max, &Count, Scalar](FLidarPointCloudPoint* Point)
		{
			const float Value = GetScalar(Point, Scalar);
			Min = FMath::Min(Min, Value);
			Max = FMath::Max(Max, Value);
			++Count;
		}, false);

		Distribution.Min = Count > 0 ? Min : 0.f;
		Distribution.Max = Count > 0 ? FMath::Max(Max, Min + KINDA_SMALL_NUMBER) : 0.f;
		Distribution.Count = Count;

		// Pass 2 - histogram.
		Distribution.Bins.SetNumZeroed(NumHistogramBins);
		if (Distribution.IsValid())
		{
			const float Span = Distribution.Max - Distribution.Min;
			const float DistMin = Distribution.Min;
			TArray<int64>& Bins = Distribution.Bins;

			Cloud->ExecuteActionOnAllPoints([&Bins, DistMin, Span, Scalar](FLidarPointCloudPoint* Point)
			{
				const float Normalised = (GetScalar(Point, Scalar) - DistMin) / Span;
				const int32 BinIndex = FMath::Clamp((int32)(Normalised * NumHistogramBins), 0, NumHistogramBins - 1);
				++Bins[BinIndex];
			}, false);
		}

		return GDistributionCache.Add(Key, MoveTemp(Distribution));
	}
}

ULidarPointCloud* ULidarBandFilterLib::ResolveCloud(AActor* PointCloudActor, bool bLoadAllNodes)
{
	if (!PointCloudActor)
	{
		return nullptr;
	}

	ULidarPointCloud* Cloud = nullptr;

	if (const ALidarPointCloudActor* CloudActor = Cast<ALidarPointCloudActor>(PointCloudActor))
	{
		Cloud = CloudActor->GetPointCloud();
	}

	if (!Cloud)
	{
		if (const ULidarPointCloudComponent* Component = PointCloudActor->FindComponentByClass<ULidarPointCloudComponent>())
		{
			Cloud = Component->GetPointCloud();
		}
	}

	// Points living in unloaded octree nodes are not reachable by ExecuteActionOnAllPoints,
	// so a band applied while streaming is active would silently miss part of the cloud.
	if (Cloud && bLoadAllNodes)
	{
		Cloud->LoadAllNodes();
	}

	return Cloud;
}

FVector2D ULidarBandFilterLib::GetScalarRange(AActor* PointCloudActor, ELidarBandScalar Scalar)
{
	ULidarPointCloud* Cloud = ResolveCloud(PointCloudActor, true);
	if (!Cloud)
	{
		return FVector2D::ZeroVector;
	}

	const FScalarDistribution& Distribution = GetDistribution(Cloud, Scalar);
	return FVector2D(Distribution.Min, Distribution.Max);
}

float ULidarBandFilterLib::GetScalarQuantile(AActor* PointCloudActor, ELidarBandScalar Scalar, float Q)
{
	ULidarPointCloud* Cloud = ResolveCloud(PointCloudActor, true);
	return Cloud ? GetDistribution(Cloud, Scalar).Quantile(Q) : 0.f;
}

FLidarBandResult ULidarBandFilterLib::ApplyBand(AActor* PointCloudActor, ELidarBandScalar Scalar,
	float NormMin, float NormMax, bool bInvert, ELidarBandMapping Mapping)
{
	FLidarBandResult Result;

	ULidarPointCloud* Cloud = ResolveCloud(PointCloudActor, true);
	if (!Cloud)
	{
		return Result;
	}

	const FScalarDistribution& Distribution = GetDistribution(Cloud, Scalar);

	// The whisker emits a normalised [0,1] band; it knows nothing about the dataset.
	const float Lo = FMath::Min(NormMin, NormMax);
	const float Hi = FMath::Max(NormMin, NormMax);

	float AbsMin, AbsMax;
	if (Mapping == ELidarBandMapping::Percentile)
	{
		AbsMin = Distribution.Quantile(Lo);
		AbsMax = Distribution.Quantile(Hi);
	}
	else
	{
		const float Span = FMath::Max(Distribution.Max - Distribution.Min, KINDA_SMALL_NUMBER);
		AbsMin = Distribution.Min + Lo * Span;
		AbsMax = Distribution.Min + Hi * Span;
	}

	const double StartSeconds = FPlatformTime::Seconds();

	// Counted here rather than read back from the octree: GetNumVisiblePoints() is still
	// stale at this point (measured 25 Jul 2026 - it reported 100 % right after a band that
	// had just hidden 90 % of the cloud). This count is exact and costs nothing extra.
	int64 VisibleCount = 0;
	int64 ContextCount = 0;
	const int32 ContextStride = FMath::Max(0, CVarBandContext.GetValueOnGameThread());

	Cloud->ExecuteActionOnAllPoints([AbsMin, AbsMax, Scalar, bInvert, ContextStride, &VisibleCount, &ContextCount](FLidarPointCloudPoint* Point)
	{
		const float Value = GetScalar(Point, Scalar);
		const bool bInside = Value >= AbsMin && Value <= AbsMax;
		const bool bSelected = bInvert ? !bInside : bInside;
		const bool bContext = !bSelected && ContextStride > 0 && IsContextPoint(Point, ContextStride);
		Point->bVisible = bSelected || bContext;
		VisibleCount += Point->bVisible ? 1 : 0;
		ContextCount += bContext ? 1 : 0;
	}, false);

	if (ContextStride > 0)
	{
		UE_LOG(LogTemp, Log, TEXT("[UnrealVis] Band context 1/%d: %lld of the visible points lie outside the band"),
			ContextStride, ContextCount);
	}

	Cloud->MarkPointVisibilityDirty();
	Cloud->RefreshRendering();

	Result.ApplyMilliseconds = (float)((FPlatformTime::Seconds() - StartSeconds) * 1000.0);
	Result.VisiblePoints = VisibleCount;
	Result.TotalPoints = Cloud->GetNumPoints();
	Result.VisibleFraction = Result.TotalPoints > 0 ? (float)((double)Result.VisiblePoints / (double)Result.TotalPoints) : 0.f;
	Result.BandMinAbsolute = AbsMin;
	Result.BandMaxAbsolute = AbsMax;

	UE_LOG(LogTemp, Log, TEXT("[UnrealVis] Band [%.3f, %.3f] %s -> abs [%.2f, %.2f] | visible %lld / %lld (%.2f%%) | apply %.1f ms"),
		Lo, Hi, Mapping == ELidarBandMapping::Percentile ? TEXT("percentile") : TEXT("linear"),
		AbsMin, AbsMax, Result.VisiblePoints, Result.TotalPoints, Result.VisibleFraction * 100.f, Result.ApplyMilliseconds);

	return Result;
}

void ULidarBandFilterLib::ClearBand(AActor* PointCloudActor)
{
	if (ULidarPointCloud* Cloud = ResolveCloud(PointCloudActor, false))
	{
		Cloud->UnhideAll();
		Cloud->MarkPointVisibilityDirty();
		Cloud->RefreshRendering();

		UE_LOG(LogTemp, Log, TEXT("[UnrealVis] Band cleared | visible %lld / %lld"),
			Cloud->GetNumVisiblePoints(), Cloud->GetNumPoints());
	}
}

void ULidarBandFilterLib::GetPointCounts(AActor* PointCloudActor, int64& OutVisible, int64& OutTotal)
{
	OutVisible = 0;
	OutTotal = 0;

	if (const ULidarPointCloud* Cloud = ResolveCloud(PointCloudActor, false))
	{
		OutVisible = Cloud->GetNumVisiblePoints();
		OutTotal = Cloud->GetNumPoints();
	}
}

void ULidarBandFilterLib::InvalidateDistributionCache()
{
	GDistributionCache.Empty();
}

// ---------------------------------------------------------------------------
// Console access. The benchmarks run in Standalone with no UI, so the band has
// to be drivable from the console exactly like every other optimization toggle.
//   unrealvis.LidarBand <min> <max> [scalar 0..3] [invert 0|1] [mapping 0=linear 1=percentile]
//   unrealvis.LidarBandClear
//   unrealvis.LidarBandStats [scalar 0..3]
// ---------------------------------------------------------------------------

namespace
{
	AActor* FindFirstPointCloudActor(UWorld* World)
	{
		if (!World)
		{
			return nullptr;
		}

		for (TActorIterator<AActor> It(World); It; ++It)
		{
			if (It->FindComponentByClass<ULidarPointCloudComponent>())
			{
				return *It;
			}
		}

		return nullptr;
	}

	const TCHAR* ScalarLabel(ELidarBandScalar Scalar)
	{
		switch (Scalar)
		{
		case ELidarBandScalar::Elevation:		return TEXT("elevation");
		case ELidarBandScalar::Intensity:		return TEXT("intensity");
		case ELidarBandScalar::Luminance:		return TEXT("luminance");
		case ELidarBandScalar::Classification:	return TEXT("class");
		default:								return TEXT("scalar");
		}
	}

	/**
	 * The line the panel shows under the whisker. Deliberately carries four things at once,
	 * because a fidelity-allocation control that reports only one of them is not reportable:
	 * WHERE the band sits, HOW MUCH data survived, in WHAT units, and what it COST to apply.
	 *
	 * The handles are labelled p## in percentile mode and %% in linear mode on purpose: the two
	 * mean completely different things (SS F.2 -- half the linear travel moved 0,29 % of the data),
	 * and a readout that hid the difference would hide the finding.
	 */
	FText MakeBandReadout(const FLidarBandResult& Result, ELidarBandScalar Scalar,
		ELidarBandMapping Mapping, float Lo, float Hi, bool bInvert)
	{
		const bool bPercentile = Mapping == ELidarBandMapping::Percentile;
		const FString Handles = bPercentile
			? FString::Printf(TEXT("p%.0f-p%.0f"), Lo * 100.f, Hi * 100.f)
			: FString::Printf(TEXT("%.0f%%-%.0f%%"), Lo * 100.f, Hi * 100.f);

		return FText::FromString(FString::Printf(
			TEXT("%s %s%s | kept %s / %s pts (%.1f %%) | abs [%.0f, %.0f] | %.0f ms"),
			*Handles,
			ScalarLabel(Scalar),
			bInvert ? TEXT(" inverted") : TEXT(""),
			*FText::AsNumber(Result.VisiblePoints).ToString(),
			*FText::AsNumber(Result.TotalPoints).ToString(),
			Result.VisibleFraction * 100.f,
			Result.BandMinAbsolute, Result.BandMaxAbsolute,
			Result.ApplyMilliseconds));
	}

	/**
	 * Throttle state for the widget entry point. A drag fires OnValueChanged once per mouse-move
	 * frame and ApplyBand scans every point, so without this the slider is unusable on 29 M points.
	 */
	double GLastWhiskerApplySeconds = 0.0;
	FLidarBandResult GLastWhiskerResult;
	FText GLastWhiskerReadout;
}

FLidarBandResult ULidarBandFilterLib::ApplyBandFromWhisker(UObject* WorldContextObject,
	float NormMin, float NormMax, FText& OutReadout, bool& bApplied,
	ELidarBandScalar Scalar, bool bInvert, ELidarBandMapping Mapping, float MinIntervalSeconds)
{
	bApplied = false;

	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	AActor* Actor = FindFirstPointCloudActor(World);
	if (!Actor)
	{
		// Named rather than silent: the same widget lives in a panel that also serves the molecular
		// and CT regimes, where there is no point cloud to band. That is a correct state, not a fault.
		OutReadout = FText::FromString(TEXT("no point cloud loaded -- the band applies to the LiDAR regime"));
		return FLidarBandResult();
	}

	const double Now = FPlatformTime::Seconds();
	if (MinIntervalSeconds > 0.f && (Now - GLastWhiskerApplySeconds) < (double)MinIntervalSeconds)
	{
		OutReadout = GLastWhiskerReadout;
		return GLastWhiskerResult;
	}

	const float Lo = FMath::Min(NormMin, NormMax);
	const float Hi = FMath::Max(NormMin, NormMax);

	const FLidarBandResult Result = ApplyBand(Actor, Scalar, Lo, Hi, bInvert, Mapping);

	GLastWhiskerApplySeconds = FPlatformTime::Seconds();
	GLastWhiskerResult = Result;
	GLastWhiskerReadout = MakeBandReadout(Result, Scalar, Mapping, Lo, Hi, bInvert);

	OutReadout = GLastWhiskerReadout;
	bApplied = true;
	return Result;
}

void ULidarBandFilterLib::ClearBandInWorld(UObject* WorldContextObject, FText& OutReadout)
{
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	AActor* Actor = FindFirstPointCloudActor(World);
	if (!Actor)
	{
		OutReadout = FText::FromString(TEXT("no point cloud loaded"));
		return;
	}

	ClearBand(Actor);

	// Reset the throttle too, otherwise the next drag can be skipped and return the stale pre-clear
	// result -- a readout describing a band that is no longer applied.
	GLastWhiskerApplySeconds = 0.0;
	GLastWhiskerResult = FLidarBandResult();

	int64 Visible = 0, Total = 0;
	GetPointCounts(Actor, Visible, Total);
	GLastWhiskerReadout = FText::FromString(FString::Printf(TEXT("band cleared | %s pts visible (100 %%)"),
		*FText::AsNumber(Total).ToString()));
	OutReadout = GLastWhiskerReadout;
}

static FAutoConsoleCommandWithWorldAndArgs GLidarBandCommand(
	TEXT("unrealvis.LidarBand"),
	TEXT("Apply a whisker band to the first LiDAR point cloud. Args: <min 0..1> <max 0..1> [scalar 0=Elevation 1=Intensity 2=Luminance 3=Classification] [invert 0|1] [mapping 0=linear 1=percentile, default 1]"),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World)
	{
		AActor* Actor = FindFirstPointCloudActor(World);
		if (!Actor)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] unrealvis.LidarBand: no LiDAR point cloud actor in this world."));
			return;
		}

		if (Args.Num() < 2)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] usage: unrealvis.LidarBand <min> <max> [scalar] [invert] [mapping]"));
			return;
		}

		const float Min = FCString::Atof(*Args[0]);
		const float Max = FCString::Atof(*Args[1]);
		const int32 ScalarIndex = Args.Num() > 2 ? FMath::Clamp(FCString::Atoi(*Args[2]), 0, 3) : 0;
		const bool bInvert = Args.Num() > 3 && FCString::Atoi(*Args[3]) != 0;
		const ELidarBandMapping Mapping = (Args.Num() > 4 && FCString::Atoi(*Args[4]) == 0)
			? ELidarBandMapping::Linear
			: ELidarBandMapping::Percentile;

		ULidarBandFilterLib::ApplyBand(Actor, (ELidarBandScalar)ScalarIndex, Min, Max, bInvert, Mapping);
	}));

static FAutoConsoleCommandWithWorldAndArgs GLidarBandClearCommand(
	TEXT("unrealvis.LidarBandClear"),
	TEXT("Make every point of the first LiDAR point cloud visible again."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World)
	{
		if (AActor* Actor = FindFirstPointCloudActor(World))
		{
			ULidarBandFilterLib::ClearBand(Actor);
		}
	}));

// ONE COMMAND PER STATE OF THE MODULE, budget included, so that unrealvis.MeasureAB can put any two of
// them into its A-B-A windows. A state is the band AND the budget: comparing the band with the engine's
// uniform budget at equal points means changing both between two windows, and MeasureAB takes one
// command per side.
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GLocalStateCommand(
	TEXT("unrealvis.LocalState"),
	TEXT("Install one state of the local optimization module on the point cloud. "
		 "full: no band, budget 30 M. band <lo> <hi> [context N]: elevation percentiles, budget 30 M, one point "
		 "in N kept outside the band (0 = none). uniform <points>: no band, point budget lowered to <points>."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		AActor* Actor = FindFirstPointCloudActor(World);
		if (!Actor || Args.Num() < 1)
		{
			Ar.Logf(TEXT("[UnrealVis] usage: unrealvis.LocalState full | band <lo> <hi> [context N] | uniform <points> (point cloud required)"));
			return;
		}

		IConsoleVariable* Budget = IConsoleManager::Get().FindConsoleVariable(TEXT("r.LidarPointBudget"));
		if (IConsoleVariable* Incremental = IConsoleManager::Get().FindConsoleVariable(TEXT("r.LidarIncrementalBudget")))
		{
			// A ramping budget measures a moving configuration (Data_Numbers SS J.1).
			Incremental->Set(0, ECVF_SetByConsole);
		}

		const FString Mode = Args[0].ToLower();
		if (Mode == TEXT("full"))
		{
			ULidarBandFilterLib::ClearBand(Actor);
			if (Budget) { Budget->Set(30000000, ECVF_SetByConsole); }
			Ar.Logf(TEXT("[UnrealVis] LocalState full: band cleared, budget 30000000"));
		}
		else if (Mode == TEXT("band") && Args.Num() >= 3)
		{
			const float Lo = FCString::Atof(*Args[1]);
			const float Hi = FCString::Atof(*Args[2]);
			const int32 Context = Args.Num() > 3 ? FMath::Max(0, FCString::Atoi(*Args[3])) : 0;
			CVarBandContext->Set(Context, ECVF_SetByConsole);
			if (Budget) { Budget->Set(30000000, ECVF_SetByConsole); }
			const FLidarBandResult R = ULidarBandFilterLib::ApplyBand(Actor, ELidarBandScalar::Elevation, Lo, Hi, false,
				ELidarBandMapping::Percentile);
			Ar.Logf(TEXT("[UnrealVis] LocalState band p%.0f-p%.0f context %d: %lld of %lld points visible, budget 30000000"),
				Lo * 100.f, Hi * 100.f, Context, R.VisiblePoints, R.TotalPoints);
		}
		else if (Mode == TEXT("uniform") && Args.Num() >= 2)
		{
			const int32 Points = FMath::Max(1, FCString::Atoi(*Args[1]));
			ULidarBandFilterLib::ClearBand(Actor);
			if (Budget) { Budget->Set(Points, ECVF_SetByConsole); }
			Ar.Logf(TEXT("[UnrealVis] LocalState uniform: band cleared, budget %d"), Points);
		}
		else
		{
			Ar.Logf(TEXT("[UnrealVis] usage: unrealvis.LocalState full | band <lo> <hi> [context N] | uniform <points>"));
		}
	}));

// Output goes to the output device so it lands in the in-game console as well as the log:
// during a Standalone benchmark the log file is not the one the editor holds open.
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GLidarBandStatsCommand(
	TEXT("unrealvis.LidarBandStats"),
	TEXT("Print range and deciles of a scalar. Documents the skew that makes linear handle mapping useless. Args: [scalar 0..3]"),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		AActor* Actor = FindFirstPointCloudActor(World);
		if (!Actor)
		{
			Ar.Logf(TEXT("[UnrealVis] no LiDAR point cloud actor in this world."));
			return;
		}

		const int32 ScalarIndex = Args.Num() > 0 ? FMath::Clamp(FCString::Atoi(*Args[0]), 0, 3) : 0;
		const ELidarBandScalar Scalar = (ELidarBandScalar)ScalarIndex;
		const FVector2D Range = ULidarBandFilterLib::GetScalarRange(Actor, Scalar);

		Ar.Logf(TEXT("[UnrealVis] scalar %d | range [%.2f, %.2f]"), ScalarIndex, Range.X, Range.Y);
		for (int32 Decile = 0; Decile <= 10; ++Decile)
		{
			Ar.Logf(TEXT("[UnrealVis]   p%03d = %.2f"), Decile * 10,
				ULidarBandFilterLib::GetScalarQuantile(Actor, Scalar, Decile * 0.1f));
		}
	}));

// ---------------------------------------------------------------------------------------------
// Distance culling lever for the point-cloud regime.
//
// WHY THIS EXISTS (measured 25 Jul 2026). Distance culling is a per-primitive engine mechanism:
// SceneVisibility.cpp:395-397 computes MaxDrawDistance = LDMaxDrawDistance * r.ViewDistanceScale.
// LDMaxDrawDistance ("Desired Max Draw Distance") is however NOT exposed in the Details panel of
// ULidarPointCloudComponent, so the ablation could not be configured from the editor at all: a
// first pass produced a series that was identical to six digits across r.ViewDistanceScale
// 100 -> 0.15, because the value it scales was still 0 (= unlimited).
//
// SetCullDistance() sets both LDMaxDrawDistance and CachedMaxDrawDistance and marks the render
// state dirty, so this works at runtime and on every component at once. Two consequences that
// matter for the benchmark: the whole ladder runs inside ONE Standalone session (no relaunch
// between readings), and the setting cannot silently land on the wrong property.
// ---------------------------------------------------------------------------------------------

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GLidarMaxDrawDistanceCommand(
	TEXT("unrealvis.LidarMaxDrawDistance"),
	TEXT("Set Desired Max Draw Distance (uu) on every LiDAR point cloud component. 0 = unlimited. Args: <distance>"),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		if (!World)
		{
			return;
		}

		if (Args.Num() < 1)
		{
			Ar.Logf(TEXT("[UnrealVis] usage: unrealvis.LidarMaxDrawDistance <uu>   (0 = unlimited)"));
			return;
		}

		const float Distance = FMath::Max(0.f, FCString::Atof(*Args[0]));

		int32 NumComponents = 0;
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			TArray<ULidarPointCloudComponent*> Components;
			It->GetComponents<ULidarPointCloudComponent>(Components);
			for (ULidarPointCloudComponent* Component : Components)
			{
				Component->SetCullDistance(Distance);
				++NumComponents;
			}
		}

		Ar.Logf(TEXT("[UnrealVis] max draw distance = %.0f uu on %d component(s)."), Distance, NumComponents);
	}));

// Reports, per component, the distance from the current view to its bounds ORIGIN -- which is the
// quantity the engine actually compares against MaxDrawDistance (SceneVisibility.cpp). Printed so
// the ablation can state at which r.ViewDistanceScale each tile is expected to drop out, and check
// that the measured steps land there, instead of taking the culling on trust.
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GLidarDistancesCommand(
	TEXT("unrealvis.LidarDistances"),
	TEXT("Print camera-to-bounds-origin distance and current cull distance for every LiDAR component."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		if (!World)
		{
			return;
		}

		FVector ViewLocation = FVector::ZeroVector;
		if (const APlayerController* PC = World->GetFirstPlayerController())
		{
			FRotator ViewRotation;
			PC->GetPlayerViewPoint(ViewLocation, ViewRotation);
		}

		Ar.Logf(TEXT("[UnrealVis] view at (%.0f, %.0f, %.0f) | r.ViewDistanceScale multiplies the cull column"),
			ViewLocation.X, ViewLocation.Y, ViewLocation.Z);

		TArray<TPair<float, FString>> Rows;
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			TArray<ULidarPointCloudComponent*> Components;
			It->GetComponents<ULidarPointCloudComponent>(Components);
			for (ULidarPointCloudComponent* Component : Components)
			{
				const float Distance = (float)FVector::Dist(Component->Bounds.Origin, ViewLocation);
				Rows.Emplace(Distance, FString::Printf(TEXT("[UnrealVis]   %-24s dist %10.0f   cull %10.0f"),
					*It->GetName(), Distance, Component->CachedMaxDrawDistance));
			}
		}

		Rows.Sort([](const TPair<float, FString>& A, const TPair<float, FString>& B) { return A.Key < B.Key; });
		for (const TPair<float, FString>& Row : Rows)
		{
			Ar.Logf(TEXT("%s"), *Row.Value);
		}
	}));

// MaxDepth is the octree-depth clamp of the point cloud LOD: it caps how deep node selection may go,
// independently of the point budget. Like LDMaxDrawDistance it is a component UPROPERTY, so setting it
// from the editor costs one relaunch per value and can silently land on the wrong field. Exposed here so
// the whole C-block ladder runs inside one Standalone session, next to the CVar-driven levers.
// Note the plugin's convention: -1 disables the clamp (0 would mean "root node only").
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GLidarMaxDepthCommand(
	TEXT("unrealvis.LidarMaxDepth"),
	TEXT("Set MaxDepth on every LiDAR point cloud component. -1 = no clamp. Args: <depth>"),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		if (!World)
		{
			return;
		}

		if (Args.Num() < 1)
		{
			Ar.Logf(TEXT("[UnrealVis] usage: unrealvis.LidarMaxDepth <depth>   (-1 = no clamp)"));
			return;
		}

		const int32 Depth = FMath::Max(-1, FCString::Atoi(*Args[0]));

		int32 NumComponents = 0;
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			TArray<ULidarPointCloudComponent*> Components;
			It->GetComponents<ULidarPointCloudComponent>(Components);
			for (ULidarPointCloudComponent* Component : Components)
			{
				Component->MaxDepth = Depth;
				Component->MarkRenderStateDirty();
				++NumComponents;
			}
		}

		Ar.Logf(TEXT("[UnrealVis] max depth = %d on %d component(s)."), Depth, NumComponents);
	}));
