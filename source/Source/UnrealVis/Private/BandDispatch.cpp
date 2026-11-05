#include "BandDispatch.h"

#include "AtomInstancer.h"
#include "LidarBandFilter.h"
#include "URangeSlider.h"

#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetBlueprintLibrary.h"
#include "Components/TextBlock.h"
#include "Containers/Ticker.h"
#include "Misc/Optional.h"

#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "LidarPointCloudComponent.h"
#include "Materials/MaterialInstanceDynamic.h"

namespace
{
	/** Throttle + last-result state, shared by every regime so a drag behaves the same everywhere. */
	double GLastApplySeconds = 0.0;
	FBandDispatchResult GLastResult;
	FText GLastReadout;

	/**
	 * THE THROTTLE IS TRAILING-EDGE. A call dropped inside the window is not forgotten: the newest one
	 * is kept here and applied when the window closes. Without it the LAST position of a drag was the
	 * one most likely to be dropped -- nothing comes after it to correct it -- and the panel showed p90
	 * over a scene banded at p4 (20 Oct 2026, Shipping, where no log could even say so).
	 */
	struct FPendingBand
	{
		TWeakObjectPtr<UObject> Context;
		float NormMin = 0.f;
		float NormMax = 1.f;
		EBandScalar Scalar = EBandScalar::Auto;
		bool bInvert = false;
		bool bIsolate = true;
		float HighlightStrength = 1.f;
		bool bReallocate = false;
	};
	TOptional<FPendingBand> GPendingBand;
	FTSTicker::FDelegateHandle GPendingBandTicker;

	/**
	 * Point budget the reallocation grows from. Captured the first time a band is applied and
	 * restored on clear, so a session that bands and clears repeatedly cannot ratchet the budget
	 * upward one drag at a time and quietly invalidate every later reading.
	 */
	int32 GBaselinePointBudget = -1;

	/** Hard ceiling on the reallocation, in points. Above this the plugin thrashes its streamer. */
	constexpr int32 MaxReallocatedBudget = 200000000;

	UWorld* ResolveWorld(UObject* WorldContextObject)
	{
		return GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	}

	AActor* FindPointCloudActor(UWorld* World)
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

	UAtomInstancer* FindInstancer(UWorld* World)
	{
		if (!World)
		{
			return nullptr;
		}
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			if (UAtomInstancer* Instancer = It->FindComponentByClass<UAtomInstancer>())
			{
				return Instancer;
			}
		}
		return nullptr;
	}

	void CollectNaniteComponents(UWorld* World, TArray<UStaticMeshComponent*>& Out)
	{
		if (!World)
		{
			return;
		}
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			TArray<UStaticMeshComponent*> Components;
			It->GetComponents<UStaticMeshComponent>(Components);
			for (UStaticMeshComponent* Component : Components)
			{
				// HasValidNaniteData, not IsNaniteEnabled: the latter reads NaniteSettings, which is
				// WITH_EDITORONLY_DATA, so it does not exist in a cooked build. It also answers the
				// wrong question -- it reports what the asset is CONFIGURED for, while this loop wants
				// the meshes the renderer will actually rasterise with Nanite.
				const UStaticMesh* Mesh = Component ? Component->GetStaticMesh() : nullptr;
				if (Mesh && Mesh->HasValidNaniteData())
				{
					Out.Add(Component);
				}
			}
		}
	}

	/**
	 * Sends every whisker in the live UI back to its authored range.
	 *
	 * TopLevelOnly = false is required, not cosmetic: the slider is nested several panels deep
	 * inside WB_SimulationHUD, and the default true only returns widgets added straight to the
	 * viewport -- it would find nothing and fail silently.
	 */
	/** Writes the readout under every whisker in the world. Used where no Blueprint is there to do it. */
	void PushBandReadout(UWorld* World, const FText& Readout)
	{
		if (!World)
		{
			return;
		}
		TArray<UUserWidget*> Found;
		UWidgetBlueprintLibrary::GetAllWidgetsOfClass(World, Found, URangeSlider::StaticClass(), /*TopLevelOnly=*/false);
		for (UUserWidget* Widget : Found)
		{
			if (UUserWidget* Owner = Widget ? Widget->GetTypedOuter<UUserWidget>() : nullptr)
			{
				if (UTextBlock* Text = Cast<UTextBlock>(Owner->GetWidgetFromName(TEXT("T_BandReadout"))))
				{
					Text->SetText(Readout);
				}
			}
		}
	}

	void CancelPendingBand()
	{
		GPendingBand.Reset();
		if (GPendingBandTicker.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(GPendingBandTicker);
			GPendingBandTicker.Reset();
		}
	}

	void ResetBandHandles(UWorld* World, const FText& Readout)
	{
		if (!World)
		{
			return;
		}

		TArray<UUserWidget*> Found;
		UWidgetBlueprintLibrary::GetAllWidgetsOfClass(World, Found, URangeSlider::StaticClass(), /*TopLevelOnly=*/false);

		int32 ResetCount = 0;
		for (UUserWidget* Widget : Found)
		{
			if (URangeSlider* Slider = Cast<URangeSlider>(Widget))
			{
				// bBroadcast stays false: a reset must not re-enter the apply path we just cleared.
				Slider->ResetRange(false);
				++ResetCount;
			}
		}

		// THE READOUT GOES WITH THE HANDLES. The HUD's Clear band graph takes ClearBand's OutReadout
		// and never wires it to the text, so after a clear the thumbs sat at full range under the
		// readout of the band just removed (20 Oct 2026, "[0.00, 0.29] ..." over an unbanded specimen).
		// Written here for the same reason as the handles: console and button paths cannot drift apart.
		PushBandReadout(World, Readout);

		// Says which of the two failures happened, instead of leaving "nothing moved" ambiguous:
		// zero means the widget was never reached (wrong world, or not instanced yet), non-zero
		// means it was reached and the problem is downstream in the slider itself.
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis] Band: reset %d whisker handle pair(s)"), ResetCount);
	}

	/** Maps the regime-agnostic Auto onto the point cloud's own scalar enum. */
	ELidarBandScalar ToLidarScalar(EBandScalar Scalar)
	{
		switch (Scalar)
		{
		case EBandScalar::Intensity:		return ELidarBandScalar::Intensity;
		case EBandScalar::Luminance:		return ELidarBandScalar::Luminance;
		case EBandScalar::Classification:	return ELidarBandScalar::Classification;
		default:							return ELidarBandScalar::Elevation;
		}
	}
}

// -------------------------------------------------------------------------------------------------
// Point cloud -- the band REMOVES DATA, so the frame delta is real and the reallocation is possible.
// -------------------------------------------------------------------------------------------------

FBandDispatchResult UBandDispatchLib::DispatchPointCloud(UObject* WorldContextObject,
	float NormMin, float NormMax, EBandScalar Scalar, bool bInvert, bool bReallocate)
{
	FBandDispatchResult R;
	R.Regime = EUnrealVisRegime::PointCloud;
	R.Effect = TEXT("removes data");
	// ELidarBandMapping::Percentile below: the handles really are percentiles here.
	R.bPercentileHandles = true;

	AActor* Actor = FindPointCloudActor(ResolveWorld(WorldContextObject));
	if (!Actor)
	{
		R.Note = TEXT("no point cloud in this world");
		return R;
	}

	const ELidarBandScalar LidarScalar = ToLidarScalar(Scalar);
	switch (LidarScalar)
	{
	case ELidarBandScalar::Intensity:		R.ScalarName = TEXT("return intensity"); break;
	case ELidarBandScalar::Luminance:		R.ScalarName = TEXT("luminance"); break;
	case ELidarBandScalar::Classification:	R.ScalarName = TEXT("ASPRS class"); break;
	default:								R.ScalarName = TEXT("elevation"); break;
	}

	const FLidarBandResult Band = ULidarBandFilterLib::ApplyBand(Actor, LidarScalar,
		NormMin, NormMax, bInvert, ELidarBandMapping::Percentile);

	R.bApplied = true;
	R.TargetsTouched = 1;
	R.KeptElements = Band.VisiblePoints;
	R.TotalElements = Band.TotalPoints;
	R.KeptFraction = Band.VisibleFraction;
	R.BandMinAbsolute = Band.BandMinAbsolute;
	R.BandMaxAbsolute = Band.BandMaxAbsolute;
	R.ApplyMilliseconds = Band.ApplyMilliseconds;

	if (!bReallocate)
	{
		R.Note = TEXT("reduction only (reallocation off -- benchmark mode)");
		return R;
	}

	IConsoleVariable* BudgetVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.LidarPointBudget"));
	if (!BudgetVar)
	{
		R.Note = TEXT("r.LidarPointBudget not found -- no reallocation");
		return R;
	}

	if (GBaselinePointBudget < 0)
	{
		GBaselinePointBudget = BudgetVar->GetInt();
	}

	// A budget of 0 means the plugin's adaptive controller owns it and re-derives it from a target
	// frame rate every frame. Growing it would be overwritten immediately, AND the controller would
	// absorb the band's saving into a frame-rate that never moves -- which is precisely how a
	// meaningless "+7.7 %" gets manufactured. Refuse, and say why.
	if (GBaselinePointBudget <= 0)
	{
		R.Note = TEXT("budget is adaptive (r.LidarPointBudget 0): set a fixed budget to reallocate");
		return R;
	}

	if (R.KeptFraction <= KINDA_SMALL_NUMBER)
	{
		R.Note = TEXT("band kept nothing -- nothing to reallocate to");
		return R;
	}

	const int32 Target = (int32)FMath::Min<double>((double)GBaselinePointBudget / R.KeptFraction, (double)MaxReallocatedBudget);
	BudgetVar->Set(Target, ECVF_SetByConsole);

	R.bReallocated = true;
	R.DetailGain = (float)Target / (float)GBaselinePointBudget;

	// WHAT THIS LINE USED TO SAY, and why it no longer says it. It read
	// "detail inside the band x%.2f at ~constant cost", and the sweep of Data_Numbers §L contradicted
	// both halves. The multiplier is the ratio of BUDGETS -- what was asked for -- and the selector
	// cannot spend it on points that are not there: measured x1.00 delivered against x10.00 requested,
	// three times, at three band widths. And the cost never returns to baseline; it stays between
	// 4.9 % and 28.5 % below it, because less is being drawn.
	//
	// The budget ratio is still worth reporting -- it is the request, and a reviewer can check it --
	// but it must be NAMED as the request. What is delivered depends on whether the band is still
	// budget-bound, which is a property of the data in view and is measured by unrealvis.BandAlloc,
	// not asserted here.
	R.Note = FString::Printf(
		TEXT("budget %d -> %d (x%.2f requested). Delivered detail depends on whether the band is still "
			 "budget-bound: measure it with unrealvis.BandAlloc (§L)"),
		GBaselinePointBudget, Target, R.DetailGain);
	return R;
}

// -------------------------------------------------------------------------------------------------
// CT isosurface -- the band LIGHTS PIXELS. Nothing leaves the scene, so do not report a saving.
// -------------------------------------------------------------------------------------------------

FBandDispatchResult UBandDispatchLib::DispatchNaniteSurface(UObject* WorldContextObject,
	float NormMin, float NormMax, EBandScalar Scalar, bool bInvert, bool bIsolate, float HighlightStrength)
{
	// Auto means "the canonical scalar of this regime", and on an isosurface that is the GRADIENT.
	// The intensity is degenerate here by construction (61.53 % of vertices inside BandWidth 0.02) so
	// routing Auto to it produced a band that tinted everything and isolated nothing, silently.
	const bool bUseGradient = (Scalar != EBandScalar::CtIntensity);

	FBandDispatchResult R;
	R.Regime = EUnrealVisRegime::NaniteSurface;
	R.ScalarName = bUseGradient ? TEXT("CT gradient |grad I| (.G)") : TEXT("CT intensity (.R)");
	// Isolating is measured at -4.99 % / -5.54 % of frame time over two restarted sessions (§A5.1):
	// a Masked material shades fewer fragments. It is reported as a side effect and not as a lever,
	// because 0.37 ms on 7.0 is not one -- an expert view that happens not to cost, not an
	// optimization. Colouring alone leaves the geometry in the scene and buys nothing.
	// The effect is printed on screen and ends up in the paper's figures (22 Oct 2026: "§A5.1" was
	// legible in fig:workflow), so it names what the band does and leaves the number to Data_Numbers.
	R.Effect = bIsolate
		? TEXT("isolates the band: expert view")
		: TEXT("colours the band, nothing leaves the scene: expert view");
	// The CT path writes centre/half-width straight into the material: these handles are raw
	// normalised scalar values, NOT percentiles of the empirical distribution.
	R.bPercentileHandles = false;

	TArray<UStaticMeshComponent*> Components;
	CollectNaniteComponents(ResolveWorld(WorldContextObject), Components);
	if (Components.Num() == 0)
	{
		R.Note = TEXT("no Nanite mesh in this world");
		return R;
	}

	const float Lo = FMath::Min(NormMin, NormMax);
	const float Hi = FMath::Max(NormMin, NormMax);
	const float Centre = (Lo + Hi) * 0.5f;
	const float HalfWidth = FMath::Max((Hi - Lo) * 0.5f, 1e-4f);

	const double Start = FPlatformTime::Seconds();
	int32 Touched = 0;
	for (UStaticMeshComponent* Component : Components)
	{
		const int32 NumSlots = Component->GetNumMaterials();
		for (int32 Slot = 0; Slot < NumSlots; ++Slot)
		{
			// Returns the existing MID when one is already set on this component, so dragging the
			// whisker does not allocate a new material per frame.
			UMaterialInstanceDynamic* MID = Component->CreateAndSetMaterialInstanceDynamic(Slot);
			if (!MID)
			{
				continue;
			}
			// Names must match code/materials/XCT_material_setup.md. Setting a parameter the material
			// does not declare is a silent no-op in UE, which is why IsolateOutside/ScalarChannel are
			// reported in Note until the HLSL that reads them is pasted into M_XCT_Lit.
			MID->SetScalarParameterValue(TEXT("IsoValue"), Centre);
			MID->SetScalarParameterValue(TEXT("BandWidth"), HalfWidth);
			// Was hard-coded to 1. At full strength the hot colour (1.0, 0.15, 0.05) is blended over the
			// viridis colormap everywhere the band is non-zero, so every CT capture came out tinted --
			// the "why is it pink" of 28 Jul. The highlighter is an ANALYTIC view; the faithful view is
			// the colormap on a lit surface, and the caller has to be able to ask for it.
			MID->SetScalarParameterValue(TEXT("HighlightStrength"), FMath::Clamp(HighlightStrength, 0.f, 1.f));
			MID->SetScalarParameterValue(TEXT("IsolateOutside"), bIsolate ? 1.f : 0.f);
			MID->SetScalarParameterValue(TEXT("InvertBand"), bInvert ? 1.f : 0.f);
			MID->SetScalarParameterValue(TEXT("ScalarChannel"), bUseGradient ? 1.f : 0.f);
			++Touched;
		}
	}

	R.bApplied = Touched > 0;
	R.TargetsTouched = Touched;
	R.ApplyMilliseconds = (float)((FPlatformTime::Seconds() - Start) * 1000.0);
	R.BandMinAbsolute = Lo;
	R.BandMaxAbsolute = Hi;
	// Deliberately zero: the mask runs per pixel on the GPU, so there is no CPU-side count of what
	// survived. Reporting a fraction we did not measure would be the same defect as the old Table 2.
	R.KeptElements = 0;
	R.TotalElements = 0;
	R.KeptFraction = 1.f;
	R.Note = FString::Printf(TEXT("%d material slot(s); vertices not counted CPU-side, read the frame delta from telemetry"), Touched);
	return R;
}

// -------------------------------------------------------------------------------------------------
// Molecular -- the band REDUCES, and the reduction is DOMINATED. Both halves are measured, and the
// readout has to carry both or it misleads in one direction or the other.
//
// This header used to read "the band SELECTS. The base pass costs 0.15 ms, so there is no frame to
// win here" -- inferred from the base pass being 0.15 ms (§A0), and wrong. The cost of this regime
// lives in the LIT PIXELS, not in the geometry, and hiding atoms does remove lit pixels: measured
// 90.57 -> 60.48 ms keeping 10 % of the atoms, 1.50x (Data_Numbers §A.4). What is true is that the
// gain is strongly sublinear (the molecule self-occludes, so the atoms removed were behind other
// atoms) and that it LOSES to a knob that removes nothing: LumenGI off buys 18.6x on intact data.
//
// "Morde e non e' quella da usare" is a finer verdict than "does not bite", and it is the one the
// measurement supports. Claiming no gain would be the same defect as the old Table 2, mirrored:
// there we published a number we had not earned, here we would suppress one we had.
// -------------------------------------------------------------------------------------------------

FBandDispatchResult UBandDispatchLib::DispatchMolecular(UObject* WorldContextObject,
	float NormMin, float NormMax, EBandScalar Scalar, bool bInvert)
{
	FBandDispatchResult R;
	R.Regime = EUnrealVisRegime::Molecular;
	R.ScalarName = (Scalar == EBandScalar::Occupancy) ? TEXT("occupancy") : TEXT("B-factor");
	// Data_Numbers §A.4. The section reference stays here: the readout is on screen.
	R.Effect = TEXT("reduces 1.50x at p0-p10, dominated by GI off 18.6x");
	// ApplyScalarBand is called with bPercentile = true below.
	R.bPercentileHandles = true;

	UAtomInstancer* Instancer = FindInstancer(ResolveWorld(WorldContextObject));
	if (!Instancer)
	{
		R.Note = TEXT("no molecule in this world");
		return R;
	}

	if (!Instancer->HasPerAtomScalar())
	{
		// Fallback only. The spawner should pass the scalar to AddAtom, where the alignment is exact;
		// re-reading the file means guessing which records it turned into instances, and on 1EQU no
		// standard record filter reproduces the 1894 instances it creates from 4488 records.
		FString Info;
		if (!Instancer->AutoLoadPerAtomScalar(Scalar == EBandScalar::Occupancy, Info))
		{
			// Includes the degenerate case (3J3Q ships all-zero B-factors): the band is not applicable
			// to that entry, and that limit is a stated result, not a bug to work around.
			// The full per-file diagnosis goes to the log: it is several lines long and would push the
			// panel readout off screen, and the panel has to stay readable to be reportable.
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] Band (molecular): %s"), *Info);
			R.Note = TEXT("no per-atom scalar: wire the B-factor into AddAtom (see log for the .pdb fallback diagnosis)");
			return R;
		}
	}

	float AbsMin = 0.f, AbsMax = 0.f;
	const double Start = FPlatformTime::Seconds();
	const int32 Kept = Instancer->ApplyScalarBand(NormMin, NormMax, /*bPercentile=*/true, bInvert, AbsMin, AbsMax);
	R.ApplyMilliseconds = (float)((FPlatformTime::Seconds() - Start) * 1000.0);

	int32 Visible = 0, Total = 0;
	Instancer->GetAtomCounts(Visible, Total);

	R.bApplied = true;
	R.TargetsTouched = 1;
	R.KeptElements = Kept;
	R.TotalElements = Total;
	R.KeptFraction = Total > 0 ? (float)Kept / (float)Total : 1.f;
	R.BandMinAbsolute = AbsMin;
	R.BandMaxAbsolute = AbsMax;
	R.Note = Instancer->GetScalarSource();
	return R;
}

// -------------------------------------------------------------------------------------------------

FText UBandDispatchLib::BuildReadout(const FBandDispatchResult& R, float NormMin, float NormMax)
{
	const float Lo = FMath::Min(NormMin, NormMax) * 100.f;
	const float Hi = FMath::Max(NormMin, NormMax) * 100.f;

	if (!R.bApplied)
	{
		return FText::FromString(FString::Printf(TEXT("band not applied -- %s"),
			R.Note.IsEmpty() ? TEXT("unsupported regime") : *R.Note));
	}

	// One line, four facts: WHERE the band sits, HOW MUCH survived, in WHAT units, what it COST.
	// Plus what the band DID in this regime, because "applied" means three different things here.
	//
	// The handle notation follows what the path ACTUALLY computed. Printing "p1-p24" for the CT, which
	// writes centre/half-width straight into the material without ever touching the distribution, was
	// claiming a semantics the code does not implement -- the same defect the panel audit found in the
	// optimization cards, reproduced in our own readout.
	FString Line = R.bPercentileHandles
		? FString::Printf(TEXT("p%.0f-p%.0f %s | %s"), Lo, Hi, *R.ScalarName, *R.Effect)
		: FString::Printf(TEXT("[%.2f, %.2f] norm %s | %s"), Lo * 0.01f, Hi * 0.01f, *R.ScalarName, *R.Effect);

	if (R.TotalElements > 0)
	{
		Line += FString::Printf(TEXT(" | kept %s / %s (%.1f %%)"),
			*FText::AsNumber(R.KeptElements).ToString(),
			*FText::AsNumber(R.TotalElements).ToString(),
			R.KeptFraction * 100.f);
	}
	// No CPU-side element count on the CT (the mask runs per pixel). "The band did not arrive" is
	// already told apart from "arrived and changed nothing" by bApplied above, which is false when no
	// material slot was reached -- the failure of 28 Jul.
	//
	// The target count, the absolute range and the apply time go to the log and not on screen
	// (22 Oct 2026): fig:band printed "| 161.8 ms" next to the band, which a reader takes for the
	// frame time it is not.
	UE_LOG(LogTemp, Display, TEXT("[UnrealVis] Band detail: %d target(s) | abs [%.3f, %.3f] | apply %.1f ms"),
		R.TargetsTouched, R.BandMinAbsolute, R.BandMaxAbsolute, R.ApplyMilliseconds);

	if (R.bReallocated)
	{
		// NAMED AS THE REQUEST, like the Note above it. This readout is what the panel puts on screen and
		// what ends up quoted in a caption, and until now it read "detail x10.00 in band" while the sweep
		// of §L measured x1.00 delivered, three times, at three band widths: the selector cannot spend a
		// budget on points that are not in view. The ratio is still worth showing -- it is the request,
		// and it is checkable -- but a figure that promised ten times the detail and delivered one is the
		// same species of claim the paper criticises the old panel for (§A3).
		Line += FString::Printf(TEXT(" | budget x%.2f requested"), R.DetailGain);
	}

	return FText::FromString(Line);
}

FBandDispatchResult UBandDispatchLib::ApplyBand(UObject* WorldContextObject, float NormMin, float NormMax,
	FText& OutReadout, EBandScalar Scalar, bool bInvert, bool bIsolate, float HighlightStrength,
	bool bReallocate, float MinIntervalSeconds)
{
	const double Now = FPlatformTime::Seconds();
	if (MinIntervalSeconds > 0.f && (Now - GLastApplySeconds) < (double)MinIntervalSeconds)
	{
		// Throttled: return the PREVIOUS result with bApplied cleared, so a skipped call can never be
		// read as a measurement of the current handle positions (SS 3.4).
		FBandDispatchResult Skipped = GLastResult;
		Skipped.bApplied = false;
		Skipped.Note = TEXT("throttled (drag in progress)");
		OutReadout = GLastReadout;

		// ...and keep it, newest wins, to be applied when the window closes.
		FPendingBand Pending;
		Pending.Context = WorldContextObject;
		Pending.NormMin = NormMin;
		Pending.NormMax = NormMax;
		Pending.Scalar = Scalar;
		Pending.bInvert = bInvert;
		Pending.bIsolate = bIsolate;
		Pending.HighlightStrength = HighlightStrength;
		Pending.bReallocate = bReallocate;
		GPendingBand = Pending;

		if (!GPendingBandTicker.IsValid())
		{
			const float Wait = FMath::Max(0.01f, (float)(GLastApplySeconds + MinIntervalSeconds - Now) + 0.01f);
			GPendingBandTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([](float) -> bool
			{
				GPendingBandTicker.Reset();
				if (!GPendingBand.IsSet())
				{
					return false;
				}
				const FPendingBand P = GPendingBand.GetValue();
				GPendingBand.Reset();

				UObject* Context = P.Context.Get();
				UWorld* World = ResolveWorld(Context);
				if (!World)
				{
					return false;
				}

				// No throttle on the deferred call: the window it waited for has passed. The Blueprint
				// that asked has already returned, so the readout is written here, where it shows.
				FText Readout;
				UBandDispatchLib::ApplyBand(Context, P.NormMin, P.NormMax, Readout, P.Scalar, P.bInvert,
					P.bIsolate, P.HighlightStrength, P.bReallocate, 0.f);
				PushBandReadout(World, Readout);
				return false; // one shot
			}), Wait);
		}
		return Skipped;
	}

	// An applied call supersedes whatever was waiting: it is newer.
	CancelPendingBand();

	const EUnrealVisRegime Regime = UOptimizationDispatchLib::DetectRegime(WorldContextObject);

	FBandDispatchResult Result;
	switch (Regime)
	{
	case EUnrealVisRegime::PointCloud:
		Result = DispatchPointCloud(WorldContextObject, NormMin, NormMax, Scalar, bInvert, bReallocate);
		break;
	case EUnrealVisRegime::NaniteSurface:
		Result = DispatchNaniteSurface(WorldContextObject, NormMin, NormMax, Scalar, bInvert, bIsolate, HighlightStrength);
		break;
	case EUnrealVisRegime::Molecular:
		Result = DispatchMolecular(WorldContextObject, NormMin, NormMax, Scalar, bInvert);
		break;
	case EUnrealVisRegime::Mixed:
		// More than one dataset resident: the band would hit whichever mechanism it found first,
		// which is not a choice the user made. Name it instead of guessing.
		Result.Regime = Regime;
		Result.Note = TEXT("more than one dataset loaded -- unload the others before banding");
		break;
	default:
		Result.Regime = Regime;
		Result.Note = TEXT("no dataset loaded");
		break;
	}

	GLastApplySeconds = FPlatformTime::Seconds();
	GLastResult = Result;
	GLastReadout = BuildReadout(Result, NormMin, NormMax);
	OutReadout = GLastReadout;
	return Result;
}

FBandDispatchResult UBandDispatchLib::ClearBand(UObject* WorldContextObject, FText& OutReadout)
{
	UWorld* World = ResolveWorld(WorldContextObject);

	// A band still waiting out the throttle must not land after the clear and undo it.
	CancelPendingBand();

	FBandDispatchResult R;
	R.Regime = UOptimizationDispatchLib::DetectRegime(WorldContextObject);
	R.KeptFraction = 1.f;

	if (AActor* Cloud = FindPointCloudActor(World))
	{
		ULidarBandFilterLib::ClearBand(Cloud);
		// Put the budget back where it was BEFORE any reallocation, or every subsequent measurement
		// silently runs at an inflated budget and none of them are comparable to Data_Numbers SS C-G.
		if (GBaselinePointBudget >= 0)
		{
			if (IConsoleVariable* BudgetVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.LidarPointBudget")))
			{
				BudgetVar->Set(GBaselinePointBudget, ECVF_SetByConsole);
			}
			GBaselinePointBudget = -1;
		}
		R.bApplied = true;
	}

	if (UAtomInstancer* Instancer = FindInstancer(World))
	{
		Instancer->ClearScalarBand();
		R.bApplied = true;
	}

	TArray<UStaticMeshComponent*> Components;
	CollectNaniteComponents(World, Components);
	for (UStaticMeshComponent* Component : Components)
	{
		for (int32 Slot = 0; Slot < Component->GetNumMaterials(); ++Slot)
		{
			if (UMaterialInstanceDynamic* MID = Component->CreateAndSetMaterialInstanceDynamic(Slot))
			{
				MID->SetScalarParameterValue(TEXT("HighlightStrength"), 0.f);
				MID->SetScalarParameterValue(TEXT("IsolateOutside"), 0.f);
				R.bApplied = true;
			}
		}
	}

	// Put the handles back too. The widget is not a second place the band is stored, it is the only
	// place the user can SEE it: clearing the scene while the thumbs stayed mid-track left the panel
	// asserting a band that no longer existed. Doing it here, rather than in the button's graph,
	// means the console path (unrealvis.BandClear) and the UI path cannot drift apart -- and a
	// forgotten wire cannot make the panel lie again.
	GLastApplySeconds = 0.0;
	GLastResult = FBandDispatchResult();
	GLastReadout = FText::FromString(TEXT("band cleared -- every element restored, budget back to baseline"));
	OutReadout = GLastReadout;

	ResetBandHandles(World, GLastReadout);
	return R;
}

void UBandDispatchLib::DescribeBandTarget(UObject* WorldContextObject, EBandScalar Scalar,
	FString& OutScalarName, FString& OutEffect, bool& bOutSupported)
{
	const EUnrealVisRegime Regime = UOptimizationDispatchLib::DetectRegime(WorldContextObject);
	bOutSupported = true;

	switch (Regime)
	{
	case EUnrealVisRegime::PointCloud:
		OutScalarName = TEXT("elevation");
		OutEffect = TEXT("removes data -> frame time falls, detail inside the band rises");
		break;
	case EUnrealVisRegime::NaniteSurface:
		// Mirrors the dispatch: anything but an explicit CtIntensity resolves to the gradient.
		OutScalarName = (Scalar == EBandScalar::CtIntensity) ? TEXT("CT intensity (.R)") : TEXT("CT gradient |grad I| (.G)");
		OutEffect = TEXT("isolates candidate defects -- a view, not a saving");
		break;
	case EUnrealVisRegime::Molecular:
		OutScalarName = TEXT("B-factor");
		OutEffect = TEXT("selects atoms by disorder -- no frame cost to win here");
		break;
	case EUnrealVisRegime::Mixed:
		OutScalarName = TEXT("ambiguous");
		OutEffect = TEXT("more than one dataset loaded");
		bOutSupported = false;
		break;
	default:
		OutScalarName = TEXT("none");
		OutEffect = TEXT("no dataset loaded");
		bOutSupported = false;
		break;
	}
}

FText UBandDispatchLib::GetBandAxisLabel(UObject* WorldContextObject, EBandScalar Scalar)
{
	const EUnrealVisRegime Regime = UOptimizationDispatchLib::DetectRegime(WorldContextObject);

	// Units are part of the label, not decoration: "B-factor 8.70-184.27" is a number a crystallographer
	// reads instantly and anyone else reads as nothing. The mapping suffix is the honest half -- it says
	// whether the two handles are positions in the empirical distribution or values of the scalar
	// itself, which is the difference between "the calmest 10 % of atoms" and "atoms below 0.1".
	// FText::FromString(TEXT(...)) rather than NSLOCTEXT: the macro also feeds the literal to a narrow
	// string, so an angstrom or an em dash fails to compile (C2022, "too big for character"). These are
	// captions in an unlocalised research tool -- the units are worth more here than a localisation key,
	// and TEXT() makes the literal wide, where the escapes fit.
	switch (Regime)
	{
	case EUnrealVisRegime::PointCloud:
		return FText::FromString(TEXT("Elevation (Z) \x2014 percentile"));

	case EUnrealVisRegime::NaniteSurface:
		// No percentile here by design, so the caption must not borrow the word. The CT path bands the
		// raw normalised channel; saying otherwise would dress a threshold up as a distribution.
		return FText::FromString(Scalar == EBandScalar::CtIntensity
			? TEXT("CT intensity (vertex .R, normalised)")
			// ASCII on purpose: U+2223 DIVIDES and U+2207 NABLA are not in the UI font, so the
			// caption rendered as three missing-glyph boxes on screen. "|grad I|" is the spelling
			// the rest of the project already uses (BandDispatch.h enum, ct_export_mesh.py, the
			// bake log), so this also stops the same quantity being written two ways.
			: TEXT("|grad I| gradient (vertex .G, normalised)"));

	case EUnrealVisRegime::Molecular:
		// Plain hyphen in "0-1", not an en dash: TEXT() prefixes only the FIRST of two adjacent string
		// literals, so the "\x2013""1" trick needed to stop the hex escape eating the digit would leave
		// the second half narrow -- and a narrow em dash does not compile.
		return FText::FromString(Scalar == EBandScalar::Occupancy
			? TEXT("Occupancy (0-1) \x2014 percentile")
			: TEXT("B-factor (\x00C5\x00B2) \x2014 percentile"));

	case EUnrealVisRegime::Mixed:
		return FText::FromString(TEXT("More than one dataset loaded \x2014 no single scalar"));

	default:
		// Not an error state: it is the honest caption before anything is loaded, and it tells the user
		// what to do about it. An empty label here would read as a broken widget.
		return FText::FromString(TEXT("Load a dataset to choose a fidelity band"));
	}
}

FBandDispatchResult UBandDispatchLib::GetLastBandResult()
{
	return GLastResult;
}

// ---------------------------------------------------------------------------
// Console access, so a benchmark can drive the same dispatcher the panel uses.
// This matters for its own sake: every number in the paper so far came from the
// console while the paper claims the panel embodies the taxonomy. One entry
// point behind both surfaces is what makes that claim checkable.
//   unrealvis.Band <min> <max> [invert 0|1] [isolate 0|1] [reallocate 0|1] [scalar]
//   unrealvis.BandClear
//
// The trailing [scalar] exists because Auto resolves the CT surface to intensity (.R): without it
// the gradient channel (.G) baked by ct_export_mesh.py is unreachable from the console, and a band
// on the gradient would silently be measured on the intensity instead.
// ---------------------------------------------------------------------------

/** Parse the optional scalar token. Unknown token -> Auto, and say so rather than failing quietly. */
static EBandScalar ParseBandScalar(const FString& Token)
{
	const FString T = Token.ToLower();
	if (T == TEXT("auto"))                                { return EBandScalar::Auto; }
	if (T == TEXT("grad") || T == TEXT("gradient"))       { return EBandScalar::CtGradient; }
	if (T == TEXT("intensity") || T == TEXT("int"))       { return EBandScalar::CtIntensity; }
	if (T == TEXT("elev") || T == TEXT("elevation"))      { return EBandScalar::Elevation; }
	if (T == TEXT("bfactor") || T == TEXT("b"))           { return EBandScalar::BFactor; }
	if (T == TEXT("occupancy") || T == TEXT("occ"))       { return EBandScalar::Occupancy; }
	UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] Band: unknown scalar '%s' -> falling back to Auto."), *Token);
	return EBandScalar::Auto;
}

static FAutoConsoleCommandWithWorldAndArgs GBandCommand(
	TEXT("unrealvis.Band"),
	TEXT("Apply the whisker band to whatever dataset is loaded. Args: <min 0..1> <max 0..1> [invert 0|1] [isolate 0|1] [reallocate 0|1, default 0 in console] [scalar auto|grad|intensity|elev|bfactor|occ] [highlight 0..1, CT only, default 1]"),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World)
	{
		if (Args.Num() < 2)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] Band: need <min> <max>."));
			return;
		}
		const float Lo = FCString::Atof(*Args[0]);
		const float Hi = FCString::Atof(*Args[1]);
		const bool bInvert = Args.Num() > 2 && FCString::Atoi(*Args[2]) != 0;
		const bool bIsolate = Args.Num() > 3 ? FCString::Atoi(*Args[3]) != 0 : true;
		// Reallocation defaults OFF from the console: the console is where the ablation runs, and a
		// benchmark that silently raised the budget would not be comparable with Data_Numbers.
		const bool bRealloc = Args.Num() > 4 && FCString::Atoi(*Args[4]) != 0;
		const EBandScalar Scalar = Args.Num() > 5 ? ParseBandScalar(Args[5]) : EBandScalar::Auto;
		// CT only. 0 = faithful colormap on a lit surface (the view a materials scientist expects),
		// 1 = defect highlighter on top of it. Default stays 1 so the measured runs of 28 Jul remain
		// reproducible verbatim; the faithful capture asks for 0 explicitly.
		const float Highlight = Args.Num() > 6 ? FCString::Atof(*Args[6]) : 1.f;

		FText Readout;
		UBandDispatchLib::ApplyBand(World, Lo, Hi, Readout, Scalar, bInvert, bIsolate, Highlight, bRealloc, 0.f);
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis] Band: %s"), *Readout.ToString());
	}));

static FAutoConsoleCommandWithWorldAndArgs GBandClearCommand(
	TEXT("unrealvis.BandClear"),
	TEXT("Clear the band on every regime and restore the baseline point budget."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>&, UWorld* World)
	{
		FText Readout;
		UBandDispatchLib::ClearBand(World, Readout);
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis] %s"), *Readout.ToString());
	}));

// ---------------------------------------------------------------------------
// CT clip plane, from the console.
//   unrealvis.CtPlane            -- report PlaneCenter
//   unrealvis.CtPlane <x>        -- move the section along X
//   unrealvis.CtPlane off        -- park the plane so nothing is discarded (the A/B baseline)
//   unrealvis.CtPlane reset      -- back to the value the material shipped
//
// PlaneCenter lives only in M_XCT_Lit as a VectorParameter, so until now the section could be moved
// only by hand in the details panel: it could be shown in a figure but not measured, and
// sec:defectcase still carries an unquantified sentence about its cost.
//
// What the A/B measures: the fragments the plane DISCARDS. It does not measure the masked-vs-opaque
// overhead, which is paid by the blend mode whatever the plane does -- that comparison needs a second
// material, in the editor.
// ---------------------------------------------------------------------------

namespace
{
	/** PlaneCenter as the material shipped it, captured before the first move so reset is exact. */
	bool GHasBaselinePlaneCenter = false;
	FLinearColor GBaselinePlaneCenter = FLinearColor::Black;

	/**
	 * Far enough on the kept side of the specimen (~30,000 uu wide) that s = WP.x - PlaneCenter.x is
	 * positive at every vertex: the plane stays in the shader but stops discarding anything.
	 */
	constexpr float ParkedPlaneX = -1.0e7f;
}

// Reports through the OUTPUT DEVICE, not only the log, so unrealvis.MeasureAB can capture what the
// plane was actually set to. Learned from the run of 31 Jul: an A/B of `off` vs `reset` printed
// "-1.2 %, inside the noise floor" with both commands recorded as *(silent)* -- indistinguishable, from
// the report alone, from a plane that never moved. A measurement of a section has to carry the section.
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GCtPlaneCommand(
	TEXT("unrealvis.CtPlane"),
	TEXT("Move the CT clip plane along X. Args: <x> | off | reset | (none = report). 'off' parks it so nothing is discarded -- that is the baseline the plane's cost is measured against."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		TArray<UStaticMeshComponent*> Components;
		CollectNaniteComponents(World, Components);
		if (Components.Num() == 0)
		{
			Ar.Logf(TEXT("[UnrealVis] CtPlane: no Nanite mesh in this world."));
			return;
		}

		// Same MID path the band uses, so both write to the same material instance and the two cannot
		// disagree about which material is on screen.
		TArray<UMaterialInstanceDynamic*> MIDs;
		bool bRead = false;
		FLinearColor Current = FLinearColor::Black;
		for (UStaticMeshComponent* Component : Components)
		{
			const int32 NumSlots = Component->GetNumMaterials();
			for (int32 Slot = 0; Slot < NumSlots; ++Slot)
			{
				if (UMaterialInstanceDynamic* MID = Component->CreateAndSetMaterialInstanceDynamic(Slot))
				{
					MIDs.Add(MID);
					if (!bRead)
					{
						Current = MID->K2_GetVectorParameterValue(TEXT("PlaneCenter"));
						bRead = true;
					}
				}
			}
		}

		if (bRead && !GHasBaselinePlaneCenter)
		{
			GBaselinePlaneCenter = Current;
			GHasBaselinePlaneCenter = true;
		}

		if (Args.Num() == 0)
		{
			Ar.Logf(TEXT("[UnrealVis] CtPlane: PlaneCenter = (%.1f, %.1f, %.1f) on %d slot(s); baseline X %.1f."),
				Current.R, Current.G, Current.B, MIDs.Num(), GBaselinePlaneCenter.R);
			return;
		}

		const FString Token = Args[0].ToLower();
		FLinearColor Target = Current;
		const TCHAR* What = TEXT("moved");

		if (Token == TEXT("off") || Token == TEXT("park"))
		{
			Target.R = ParkedPlaneX;
			What = TEXT("parked: nothing discarded");
		}
		else if (Token == TEXT("reset"))
		{
			if (!GHasBaselinePlaneCenter)
			{
				Ar.Logf(TEXT("[UnrealVis] CtPlane: no baseline captured -- nothing to reset to."));
				return;
			}
			Target = GBaselinePlaneCenter;
			What = TEXT("restored to the shipped value");
		}
		else
		{
			Target.R = FCString::Atof(*Args[0]);
		}

		for (UMaterialInstanceDynamic* MID : MIDs)
		{
			MID->SetVectorParameterValue(TEXT("PlaneCenter"), Target);
		}

		// Writing a parameter the material does not declare is a silent no-op in UE, and a section that
		// did not move would read as "the clip plane costs nothing". Say so at every call.
		// The DELTA is what says whether anything was cut. A move of zero units is a no-op wearing the
		// costume of a measurement, and it has to be visible in the report rather than on screen only.
		const float MovedBy = FMath::Abs(Target.R - Current.R);
		Ar.Logf(TEXT("[UnrealVis] CtPlane: %s -- X %.1f -> %.1f (moved %.1f uu) on %d slot(s).%s"),
			What, Current.R, Target.R, MovedBy, MIDs.Num(),
			MovedBy < 1.f ? TEXT(" WARNING: the plane did NOT move -- nothing here is a measurement of a section.") : TEXT(""));
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis] CtPlane: %s -- X %.1f -> %.1f (moved %.1f uu) on %d slot(s)."),
			What, Current.R, Target.R, MovedBy, MIDs.Num());
	}));
