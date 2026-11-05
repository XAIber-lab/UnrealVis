#include "AblationRunner.h"

#include "DatasetLoader.h"
#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "RenderCore.h"          // GGameThreadTime, GRenderThreadTime, GRHIThreadTime, GGPUFrameTime
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#include "MeasurementProtocol.h"

#if WITH_EDITOR
#include "Editor/EditorPerformanceSettings.h"
#endif

namespace
{
	// Settle parameters and the noise threshold: MeasurementProtocol.h, shared with the A/B runner.
	using namespace UnrealVisMeasure;

	// -----------------------------------------------------------------------------------------
	// The editor's power saving is a measurement condition, so the run declares it and turns it off.
	//
	// bThrottleCPUWhenNotForeground defaults to true, and the editor then STOPS RENDERING outright
	// whenever its window loses focus -- not slower, stopped (EditorEngine.cpp: bShouldDisableRendering
	// = !FApp::HasFocus() && bThrottleCPUWhenNotForeground). A sweep counted in frames therefore
	// advances only while somebody is looking at it: alt-tab once and it sits on card 1 of 5 with a
	// live process, a responding window, and no progress -- which reads exactly like a hang.
	//
	// The CDO value is read fresh every tick, so writing it here is enough and nothing reaches the
	// user's config. EndRun is the single exit -- finished, stopped, or aborted -- so the restore
	// cannot be skipped by a path that failed early. Epic's automation clears the same flag for the
	// same reason (AutomationEditorCommon.cpp).
	// -----------------------------------------------------------------------------------------
	bool GThrottleWasEnabled = false;
	bool GThrottleSuspended = false;

	void SuspendBackgroundThrottle()
	{
#if WITH_EDITOR
		if (GThrottleSuspended)
		{
			return;
		}
		if (UEditorPerformanceSettings* Settings = GetMutableDefault<UEditorPerformanceSettings>())
		{
			GThrottleWasEnabled = Settings->bThrottleCPUWhenNotForeground;
			GThrottleSuspended = true;
			if (GThrottleWasEnabled)
			{
				Settings->bThrottleCPUWhenNotForeground = false;
				UE_LOG(LogTemp, Display,
					TEXT("[UnrealVis][ablation] editor background throttling suspended for this run "
						 "(it disables rendering when the window loses focus, which pauses the sweep). "
						 "Restored when the run ends."));
			}
		}
#endif
	}

	void RestoreBackgroundThrottle()
	{
#if WITH_EDITOR
		if (!GThrottleSuspended)
		{
			return;
		}
		if (UEditorPerformanceSettings* Settings = GetMutableDefault<UEditorPerformanceSettings>())
		{
			Settings->bThrottleCPUWhenNotForeground = GThrottleWasEnabled;
		}
		GThrottleSuspended = false;
#endif
	}

	/** A ratio at or above this is almost certainly an empty screen, not an optimization (§A.3.3). */
	constexpr float SuspiciousRatio = 20.f;

	const TCHAR* RegimeToString(EUnrealVisRegime Regime)
	{
		switch (Regime)
		{
		case EUnrealVisRegime::Molecular:     return TEXT("Molecular");
		case EUnrealVisRegime::NaniteSurface: return TEXT("NaniteSurface");
		case EUnrealVisRegime::PointCloud:    return TEXT("PointCloud");
		case EUnrealVisRegime::Mixed:         return TEXT("Mixed");
		default:                              return TEXT("None");
		}
	}

	EUnrealVisRegime RegimeFromString(const FString& In)
	{
		if (In == TEXT("Molecular"))     return EUnrealVisRegime::Molecular;
		if (In == TEXT("NaniteSurface")) return EUnrealVisRegime::NaniteSurface;
		if (In == TEXT("PointCloud"))    return EUnrealVisRegime::PointCloud;
		if (In == TEXT("Mixed"))         return EUnrealVisRegime::Mixed;
		return EUnrealVisRegime::None;
	}

	const TCHAR* ApplicabilityToString(EOptApplicability In)
	{
		switch (In)
		{
		case EOptApplicability::Applies:           return TEXT("applies");
		case EOptApplicability::InertHere:         return TEXT("inert_here");
		case EOptApplicability::NotApplicable:     return TEXT("not_applicable");
		case EOptApplicability::NotAnOptimization: return TEXT("not_an_optimization");
		default:                                   return TEXT("not_implemented");
		}
	}

	/** One window of frames for one metric. Median, not mean: a single stutter must not move it. */
	FAblationStat MakeStat(TArray<float>& Values)
	{
		FAblationStat Out;
		if (Values.Num() == 0)
		{
			return Out;
		}

		Values.Sort();
		Out.Min = Values[0];
		Out.Max = Values.Last();
		Out.Median = (Values.Num() % 2 == 1)
			? Values[Values.Num() / 2]
			: 0.5f * (Values[Values.Num() / 2 - 1] + Values[Values.Num() / 2]);
		Out.SpreadPct = (Out.Median > KINDA_SMALL_NUMBER)
			? 100.f * (Out.Max - Out.Min) / Out.Median
			: 0.f;
		return Out;
	}

	/** Which datasets a full sweep visits, and the list-entry text each one is loaded by. */
	struct FDatasetStep
	{
		const TCHAR* EntryName;
		const TCHAR* Label;
	};

	const FDatasetStep FullSweep[] =
	{
		{ TEXT("8b0x-pdb-bundle2.pdb"), TEXT("Molecular (8B0X, resolved to the bundle wildcard)") },
		{ TEXT("LiDar"),                TEXT("Point cloud (Level_LiDAR)") },
		{ TEXT("CT_Iso"),               TEXT("CT isosurface (Level_Nightmare)") }
	};

	enum class EAblationPhase : uint8
	{
		Idle,
		LoadNextDataset,
		BeginCard,
		WarmupBaseline,
		SampleBaseline,
		WarmupOptimized,
		SampleOptimized,
		WarmupBaselineAfter,
		SampleBaselineAfter,
		FinishCard,
		FinishDataset,
		Finished
	};

	struct FAblationState
	{
		EAblationPhase Phase = EAblationPhase::Idle;
		FTSTicker::FDelegateHandle Ticker;
		TWeakObjectPtr<UWorld> World;

		int32 SampleFrames = 60;
		int32 WarmupFrames = 30;
		bool bAllDatasets = false;

		int32 DatasetCursor = -1;
		EUnrealVisRegime Regime = EUnrealVisRegime::None;

		TArray<uint8> CardQueue;
		int32 CardCursor = 0;

		/** Where the camera is. Travels into every cell of this regime. */
		FString PoseLabel = TEXT("dataset framing");

		int32 FramesLeft = 0;

		/** Rolling window used to decide the scene has stopped moving. See TickSettle. */
		TArray<float> SettleWindow;
		int32 SettleFramesSpent = 0;
		int32 SettleAgreements = 0;

		TArray<float> AccFrame, AccGame, AccRender, AccRHI, AccGPU;
		FAblationSample PendingBaseline;
		FAblationSample PendingBaselineAfter;
		FAblationCell PendingCell;

		/** Everything measured this session, plus whatever was loaded from disk. */
		TArray<FAblationCell> Cells;

		/** Restored verbatim when the run ends: a benchmark must not leave the app reconfigured. */
		int32 SavedMaxFPS = -1;
		bool bSavedMaxFPSValid = false;

		FString LastReportPath;
		bool bLoadedFromDisk = false;

		double StartTime = 0.0;
	};

	FAblationState& State()
	{
		// Function-local: a file-scope instance would be built at static-init, which a Live Coding
		// patch does not re-run -- the same trap already registered for the lighting rig tables.
		static FAblationState S;
		return S;
	}

	void ResetAccumulators()
	{
		FAblationState& S = State();
		S.AccFrame.Reset();
		S.AccGame.Reset();
		S.AccRender.Reset();
		S.AccRHI.Reset();
		S.AccGPU.Reset();
	}

	void AccumulateFrame(float DeltaSeconds)
	{
		FAblationState& S = State();
		S.AccFrame.Add(DeltaSeconds * 1000.f);
		S.AccGame.Add(FPlatformTime::ToMilliseconds(GGameThreadTime));
		S.AccRender.Add(FPlatformTime::ToMilliseconds(GRenderThreadTime));
		S.AccRHI.Add(FPlatformTime::ToMilliseconds(GRHIThreadTime));
		S.AccGPU.Add(FPlatformTime::ToMilliseconds(GGPUFrameTime));
	}

	FAblationSample CloseSample()
	{
		FAblationState& S = State();
		FAblationSample Out;
		Out.FramesSampled = S.AccFrame.Num();
		Out.Frame  = MakeStat(S.AccFrame);
		Out.Game   = MakeStat(S.AccGame);
		Out.Render = MakeStat(S.AccRender);
		Out.RHI    = MakeStat(S.AccRHI);
		Out.GPU    = MakeStat(S.AccGPU);
		Out.bValid = Out.FramesSampled > 0;
		return Out;
	}

	void UncapFrameRate()
	{
		FAblationState& S = State();
		if (IConsoleVariable* MaxFPS = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
		{
			S.SavedMaxFPS = MaxFPS->GetInt();
			S.bSavedMaxFPSValid = true;
			MaxFPS->Set(0, ECVF_SetByConsole);
		}
		if (UWorld* World = S.World.Get())
		{
			// r.VSync has to go through Exec: it is a renderer CVar with a device-side side effect.
			GEngine->Exec(World, TEXT("r.VSync 0"));
		}
	}

	void RestoreFrameRateCap()
	{
		FAblationState& S = State();
		if (S.bSavedMaxFPSValid)
		{
			if (IConsoleVariable* MaxFPS = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
			{
				MaxFPS->Set(S.SavedMaxFPS, ECVF_SetByConsole);
			}
			S.bSavedMaxFPSValid = false;
		}
	}

	/**
	 * Levers that do not take effect on the resident scene, and so cannot be A/B'd by toggling.
	 *
	 * GPU Raycasting drives unrealvis.SphereBaseline, whose own help says "Reload the molecule to
	 * apply": the representation is chosen when the instances are built. Toggling it mid-scene changes
	 * a variable and nothing else, so the run measures the SAME scene twice and reports the difference
	 * as noise -- which is exactly what the first full run printed (0.95x, "within noise") for a cell
	 * that was never actually exercised. A cell that was not measured must not look measured.
	 */
	struct FReloadRequired { int32 Index; const TCHAR* Why; };
	const FReloadRequired ReloadRequiredLevers[] =
	{
		{ 4, TEXT("unrealvis.SphereBaseline is applied when the atom instances are BUILT; toggling it "
				  "mid-scene changes nothing on screen. Measure it by loading the molecule twice.") }
	};

	/**
	 * Put the camera where the regime's numbers were taken, and say where that is.
	 *
	 * THE POSE IS PART OF THE CELL. §C.3 measured frustum culling at 2.96x from street level and at
	 * EXACTLY ZERO from overview -- same optimization, same data, same settings, opposite verdicts. A
	 * run that does not record which pose it used produces a number that cannot be interpreted, and two
	 * runs at different poses silently overwrite each other in the cell store.
	 *
	 * Reproduced by accident on 31 Jul: a sweep at CAM_Street gave 4.90x, a single-regime run left at
	 * the framing pose gave 1.02x (43.98 vs 43.00 ms, against the hand-measured 42.91 vs 42.03). Both
	 * are right. Only the label distinguishes them.
	 */
	FString ResolveAndApplyPose(UWorld* World, EUnrealVisRegime Regime)
	{
		if (Regime != EUnrealVisRegime::PointCloud)
		{
			return TEXT("dataset framing");
		}

		static const FName StreetPoseNames[] = { TEXT("CAM_Street"), TEXT("Cam_Street"), TEXT("CAM_STREET") };
		for (const FName& PoseName : StreetPoseNames)
		{
			if (UDatasetLoaderLib::JumpToCamera(World, PoseName))
			{
				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ablation] pose: %s (the pose of §C/§F/§G)."),
					*PoseName.ToString());
				return PoseName.ToString();
			}
		}

		UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][ablation] CAM_Street not found -- measuring from the "
			"OVERVIEW framing. Culling cells taken here are the negative case by construction (§C.3), "
			"not a general result."));
		return TEXT("overview framing");
	}

	/** Cards worth measuring in this regime: the ones the dispatch says reach a lever, live. */
	TArray<uint8> BuildCardQueue(UWorld* World)
	{
		TArray<uint8> Out;
		for (int32 Index = 0; Index < 23; ++Index)
		{
			const FOptimizationDispatchResult Result =
				UOptimizationDispatchLib::GetApplicability(World, static_cast<uint8>(Index));

			// InertHere is measured too, and that is the point: a null result that was PREDICTED to be
			// null is the strongest cell in the matrix (§D.5). Skipping it would leave only the wins.
			if (Result.Applicability != EOptApplicability::Applies
				&& Result.Applicability != EOptApplicability::InertHere)
			{
				continue;
			}

			const FReloadRequired* Blocked = nullptr;
			for (const FReloadRequired& Entry : ReloadRequiredLevers)
			{
				if (Entry.Index == Index)
				{
					Blocked = &Entry;
					break;
				}
			}

			if (Blocked)
			{
				UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][ablation] SKIPPING %d %s -- %s"),
					Index, *Result.OptimizationName, Blocked->Why);
				continue;
			}

			Out.Add(static_cast<uint8>(Index));
		}
		return Out;
	}

	/**
	 * Warmup for this regime.
	 *
	 * The point cloud gets three times as long because its cost is not stationary when a level has just
	 * streamed in: the octree keeps loading nodes, and the frame time climbs for the best part of a
	 * minute. Everything else settles within a few frames of a toggle.
	 */
	int32 EffectiveWarmup()
	{
		const FAblationState& S = State();
		return (S.Regime == EUnrealVisRegime::PointCloud) ? S.WarmupFrames * 3 : S.WarmupFrames;
	}

	// SettleHalfWindow / SettleTolerancePct / SettleConsecutiveAgreements / SettleMaxFrames:
	// MeasurementProtocol.h, with the reasoning that fixed each of their values.

	/**
	 * Wait until the scene stops changing, instead of for a fixed number of frames.
	 *
	 * A fixed warmup assumes the settle time is a property of the RUNNER. It is a property of the
	 * LEVER. Measured 31 Jul: toggling bUseFrustumCulling calls MarkRenderStateDirty, the point cloud's
	 * proxy is destroyed and rebuilt, and the octree restarts its node selection from nothing -- the
	 * frame reads 3.51 ms (the cost of a nearly empty screen, cf. §E.2's blackout) and climbs back over
	 * tens of seconds. Ninety warmup frames covered a fraction of that, so the card measured a scene
	 * mid-rebuild and the NEXT card inherited an 84.8 % baseline drift.
	 *
	 * The rule here is the one already adopted by hand in §F.5(a) -- a cell counts only once the
	 * counters are stable -- applied to frame time and enforced by the code rather than by memory.
	 *
	 * @return true when the phase may end: the minimum was served AND two consecutive half-windows
	 *         agree, or the hard cap was hit (reported, never silent).
	 */
	bool TickSettle(float DeltaSeconds, int32 MinimumFrames)
	{
		FAblationState& S = State();

		S.SettleWindow.Add(DeltaSeconds * 1000.f);
		++S.SettleFramesSpent;

		if (S.SettleFramesSpent >= SettleMaxFrames)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][ablation]      scene never settled in %d frames -- "
				"sampling anyway. Treat this cell as provisional."), SettleMaxFrames);
			return true;
		}

		if (S.SettleFramesSpent < MinimumFrames || S.SettleWindow.Num() < 2 * SettleHalfWindow)
		{
			return false;
		}

		TArray<float> First(S.SettleWindow.GetData(), SettleHalfWindow);
		TArray<float> Second(S.SettleWindow.GetData() + S.SettleWindow.Num() - SettleHalfWindow, SettleHalfWindow);
		const float MedianFirst = MakeStat(First).Median;
		const float MedianSecond = MakeStat(Second).Median;

		const bool bStable = (MedianFirst > KINDA_SMALL_NUMBER)
			&& (100.f * FMath::Abs(MedianSecond - MedianFirst) / MedianFirst < SettleTolerancePct);

		if (bStable)
		{
			if (++S.SettleAgreements >= SettleConsecutiveAgreements)
			{
				return true;
			}
		}
		else
		{
			// A single disagreement resets the count. The scene has to be quiet CONTINUOUSLY, not on
			// average -- an average is exactly what a slow monotonic climb can fake.
			S.SettleAgreements = 0;
		}

		// Slide: keep only the most recent half, so the next comparison is against fresher frames and a
		// slow monotonic climb cannot be mistaken for stability by averaging its own beginning in.
		TArray<float> Recent(S.SettleWindow.GetData() + S.SettleWindow.Num() - SettleHalfWindow, SettleHalfWindow);
		S.SettleWindow = MoveTemp(Recent);
		return false;
	}

	void BeginSettle()
	{
		FAblationState& S = State();
		S.SettleWindow.Reset();
		S.SettleFramesSpent = 0;
		S.SettleAgreements = 0;
	}

	/** Mean of the two baselines that bracket a card. Cancels a linear drift; keeps the envelope. */
	FAblationSample MergeBaselines(const FAblationSample& Before, const FAblationSample& After)
	{
		if (!After.bValid)
		{
			return Before;
		}

		auto MergeStat = [](const FAblationStat& L, const FAblationStat& R)
		{
			FAblationStat Out;
			Out.Median = 0.5f * (L.Median + R.Median);
			Out.Min = FMath::Min(L.Min, R.Min);
			Out.Max = FMath::Max(L.Max, R.Max);
			Out.SpreadPct = (Out.Median > KINDA_SMALL_NUMBER)
				? 100.f * (Out.Max - Out.Min) / Out.Median : 0.f;
			return Out;
		};

		FAblationSample Out;
		Out.Frame  = MergeStat(Before.Frame,  After.Frame);
		Out.Game   = MergeStat(Before.Game,   After.Game);
		Out.Render = MergeStat(Before.Render, After.Render);
		Out.RHI    = MergeStat(Before.RHI,    After.RHI);
		Out.GPU    = MergeStat(Before.GPU,    After.GPU);
		Out.FramesSampled = Before.FramesSampled + After.FramesSampled;
		Out.bValid = true;
		return Out;
	}

	FString FormatCellRow(const FAblationCell& Cell)
	{
		// Same rule as the verdict itself: drift only invalidates a cell when it clears the noise floor.
		// See FinishCard -- below it, drift and effect are both noise and the null result stands.
		const TCHAR* Note = TEXT("within noise");
		if (FMath::Abs(Cell.BaselineDriftPct) > NoiseThresholdPct
			&& FMath::Abs(Cell.BaselineDriftPct) > FMath::Abs(Cell.FrameDeltaPct))
		{
			Note = TEXT("DRIFT > EFFECT - not measured");
		}
		else if (Cell.bVerifyVisually)
		{
			Note = TEXT("CHECK SCREEN");
		}
		else if (Cell.bAboveNoise)
		{
			Note = TEXT("effect");
		}

		return FString::Printf(TEXT("| %s | %s | %d | %s | %s | %.2f | %.2f | %.2f | %.2f | %.2fx | %+.1f %% | %+.1f %% | %s |"),
			RegimeToString(Cell.Regime),
			Cell.Pose.IsEmpty() ? TEXT("-") : *Cell.Pose,
			Cell.OptIndex,
			*Cell.OptName,
			ApplicabilityToString(Cell.Applicability),
			Cell.Baseline.Frame.Median,
			Cell.Optimized.Frame.Median,
			Cell.Baseline.GPU.Median,
			Cell.Optimized.GPU.Median,
			Cell.FrameRatio,
			Cell.FrameDeltaPct,
			Cell.BaselineDriftPct,
			Note);
	}

	TSharedPtr<FJsonObject> StatToJson(const FAblationStat& Stat)
	{
		TSharedPtr<FJsonObject> Obj = MakeShared<FJsonObject>();
		Obj->SetNumberField(TEXT("median"), Stat.Median);
		Obj->SetNumberField(TEXT("min"), Stat.Min);
		Obj->SetNumberField(TEXT("max"), Stat.Max);
		Obj->SetNumberField(TEXT("spread_pct"), Stat.SpreadPct);
		return Obj;
	}

	/**
	 * Flat medians alongside the full stats.
	 *
	 * The flat keys are what data/numbers/ablation.json already uses for its curated cells, so one
	 * parser reads both files and a hand-written cell and a machine-written one stay interchangeable.
	 */
	TSharedPtr<FJsonObject> SampleToJson(const FAblationSample& Sample)
	{
		TSharedPtr<FJsonObject> Obj = MakeShared<FJsonObject>();
		Obj->SetNumberField(TEXT("frame_ms"), Sample.Frame.Median);
		Obj->SetNumberField(TEXT("gpu_ms"), Sample.GPU.Median);
		Obj->SetNumberField(TEXT("render_cpu_ms"), Sample.Render.Median);
		Obj->SetNumberField(TEXT("game_ms"), Sample.Game.Median);
		Obj->SetNumberField(TEXT("rhi_ms"), Sample.RHI.Median);
		Obj->SetNumberField(TEXT("frames_sampled"), Sample.FramesSampled);

		TSharedPtr<FJsonObject> Stats = MakeShared<FJsonObject>();
		Stats->SetObjectField(TEXT("frame"), StatToJson(Sample.Frame));
		Stats->SetObjectField(TEXT("gpu"), StatToJson(Sample.GPU));
		Stats->SetObjectField(TEXT("render_cpu"), StatToJson(Sample.Render));
		Stats->SetObjectField(TEXT("game"), StatToJson(Sample.Game));
		Stats->SetObjectField(TEXT("rhi"), StatToJson(Sample.RHI));
		Obj->SetObjectField(TEXT("stats"), Stats);
		return Obj;
	}

	/** Repository data/numbers if it is there, Saved/Ablation otherwise. Never fails silently. */
	FString ResolveOutputDirectory()
	{
		const FString Repo = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir() / TEXT("../data/numbers"));
		if (IFileManager::Get().DirectoryExists(*Repo))
		{
			return Repo;
		}
		const FString Fallback = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Ablation"));
		IFileManager::Get().MakeDirectory(*Fallback, /*Tree=*/true);
		return Fallback;
	}

	void WriteReport()
	{
		FAblationState& S = State();
		if (S.Cells.Num() == 0)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][ablation] nothing measured -- no report written."));
			return;
		}

		const FString Stamp = FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S"));
		const FString Dir = ResolveOutputDirectory();

		// ---- JSON, in the schema data/numbers/ablation.json already speaks -------------------------
		TSharedPtr<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetStringField(TEXT("schema"), TEXT("unrealvis.ablation/1"));
		Root->SetStringField(TEXT("generated"), FDateTime::Now().ToString());
		Root->SetStringField(TEXT("produced_by"), TEXT("unrealvis.Ablation (AblationRunner.cpp)"));
		Root->SetNumberField(TEXT("sample_frames"), S.SampleFrames);
		Root->SetNumberField(TEXT("warmup_frames"), S.WarmupFrames);
		Root->SetNumberField(TEXT("noise_threshold_pct"), NoiseThresholdPct);
		Root->SetStringField(TEXT("protocol"),
			TEXT("Frame cap removed for the run. Each card is BRACKETED: baseline, optimization, "
				 "baseline again, and the two baselines are averaged -- a linear drift then cancels "
				 "exactly, and what is left is reported as baseline_drift_pct. Every phase discards "
				 "the warmup frames that follow a toggle (tripled on the point cloud, whose octree "
				 "keeps loading nodes for the first minute). Medians over the sampled window; min/max "
				 "kept so the 8.4 % noise threshold can be applied by the reader. The point cloud is "
				 "measured from CAM_Street, the pose of §C/§F/§G, because a culling result is a "
				 "property of the pose as much as of the data."));
		Root->SetStringField(TEXT("not_captured"),
			TEXT("draw calls, primitives, elements kept: blind on impostors (A.3.4) and on Nanite "
				 "(D.3.1), stale right after a toggle on the point cloud (F.5b)."));

		TArray<TSharedPtr<FJsonValue>> CellArray;
		for (const FAblationCell& Cell : S.Cells)
		{
			TSharedPtr<FJsonObject> Obj = MakeShared<FJsonObject>();
			Obj->SetStringField(TEXT("regime"), RegimeToString(Cell.Regime));
			Obj->SetNumberField(TEXT("opt_index"), Cell.OptIndex);
			Obj->SetStringField(TEXT("opt_name"), Cell.OptName);
			Obj->SetStringField(TEXT("status"), TEXT("measured"));
			Obj->SetStringField(TEXT("verdict"), ApplicabilityToString(Cell.Applicability));
			Obj->SetStringField(TEXT("lever"), Cell.Lever);
			Obj->SetStringField(TEXT("pose"), Cell.Pose);
			Obj->SetObjectField(TEXT("baseline"), SampleToJson(Cell.Baseline));
			Obj->SetObjectField(TEXT("optimized"), SampleToJson(Cell.Optimized));

			TSharedPtr<FJsonObject> Ratio = MakeShared<FJsonObject>();
			Ratio->SetNumberField(TEXT("frame"), Cell.FrameRatio);
			Ratio->SetNumberField(TEXT("gpu"), Cell.GpuRatio);
			Obj->SetObjectField(TEXT("ratio"), Ratio);

			Obj->SetNumberField(TEXT("frame_delta_pct"), Cell.FrameDeltaPct);
			Obj->SetNumberField(TEXT("baseline_drift_pct"), Cell.BaselineDriftPct);
			Obj->SetBoolField(TEXT("above_noise"), Cell.bAboveNoise);
			if (FMath::Abs(Cell.BaselineDriftPct) > NoiseThresholdPct
				&& FMath::Abs(Cell.BaselineDriftPct) > FMath::Abs(Cell.FrameDeltaPct))
			{
				Obj->SetStringField(TEXT("warning"),
					TEXT("The baseline moved more between its two bracketing samples than the "
						 "optimization moved the frame. The scene had not settled: this cell is not a "
						 "measurement of the optimization. Lengthen the warmup and take it again."));
			}
			if (Cell.bVerifyVisually)
			{
				Obj->SetStringField(TEXT("warning"),
					TEXT("Ratio >= 20x. Verify the render is not EMPTY before using this cell: an "
						 "optimization that deletes the dataset measures as the biggest win in the table."));
			}
			CellArray.Add(MakeShared<FJsonValueObject>(Obj));
		}
		Root->SetArrayField(TEXT("cells"), CellArray);

		FString Json;
		TSharedRef<TJsonWriter<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>> Writer =
			TJsonWriterFactory<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>::Create(&Json);
		FJsonSerializer::Serialize(Root.ToSharedRef(), Writer);

		const FString JsonPath = Dir / FString::Printf(TEXT("ablation_run_%s.json"), *Stamp);
		FFileHelper::SaveStringToFile(Json, *JsonPath);
		FFileHelper::SaveStringToFile(Json, *(Dir / TEXT("ablation_latest.json")));

		// ---- Markdown, so nothing has to be transcribed by hand -------------------------------------
		FString Table;
		Table += FString::Printf(TEXT("# Ablation run %s\n\n"), *Stamp);
		Table += FString::Printf(TEXT("Sample %d frames, warmup %d, frame cap removed, baseline re-measured per card.\n\n"),
			S.SampleFrames, S.WarmupFrames);
		Table += TEXT("| Regime | Pose | # | Optimization | Verdict | Frame base | Frame opt | GPU base | GPU opt | Ratio | Delta | Drift | Note |\n");
		Table += TEXT("| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |\n");
		for (const FAblationCell& Cell : S.Cells)
		{
			Table += FormatCellRow(Cell) + TEXT("\n");
		}
		Table += FString::Printf(TEXT("\n*(ms, medians. Noise threshold %.1f %%: a delta inside it is not an effect.)*\n"),
			NoiseThresholdPct);

		const FString TablePath = Dir / FString::Printf(TEXT("ablation_run_%s.md"), *Stamp);
		FFileHelper::SaveStringToFile(Table, *TablePath);

		S.LastReportPath = JsonPath;

		UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ablation] wrote:\n  %s\n  %s"), *JsonPath, *TablePath);
		UE_LOG(LogTemp, Display, TEXT("\n%s"), *Table);
	}

	void EndRun(const TCHAR* Reason)
	{
		FAblationState& S = State();

		if (UWorld* World = S.World.Get())
		{
			UOptimizationDispatchLib::ResetAllOptimizations(World);
		}
		RestoreFrameRateCap();

		if (S.Ticker.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(S.Ticker);
			S.Ticker.Reset();
		}

		S.Phase = EAblationPhase::Idle;
		RestoreBackgroundThrottle();

		const double Elapsed = FPlatformTime::Seconds() - S.StartTime;
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ablation] %s -- %d cell(s) in %.1f s."),
			Reason, S.Cells.Num(), Elapsed);

		WriteReport();
	}

	bool TickAblation(float DeltaSeconds)
	{
		FAblationState& S = State();
		UWorld* World = S.World.Get();

		if (!World)
		{
			EndRun(TEXT("aborted: the world went away"));
			return false;
		}

		switch (S.Phase)
		{
		case EAblationPhase::LoadNextDataset:
		{
			++S.DatasetCursor;
			if (!S.bAllDatasets || S.DatasetCursor >= UE_ARRAY_COUNT(FullSweep))
			{
				S.Phase = EAblationPhase::Finished;
				break;
			}

			const FDatasetStep& Step = FullSweep[S.DatasetCursor];
			UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ablation] loading %s ..."), Step.Label);

			// The loader blocks until the level is loaded AND visible, which is what makes chaining
			// three datasets from one command safe: the frame after this call is already measurable.
			const FDatasetLoadResult Load =
				UDatasetLoaderLib::LoadDatasetByName(World, Step.EntryName, /*bFrameCamera=*/true);
			if (!Load.bLoaded)
			{
				UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][ablation] %s did not load (%s) -- skipped."),
					Step.Label, *Load.Note);
				break;   // next tick tries the next dataset
			}

			S.Regime = UOptimizationDispatchLib::DetectRegime(World);

			S.PoseLabel = ResolveAndApplyPose(World, S.Regime);

			S.CardQueue = BuildCardQueue(World);
			S.CardCursor = 0;
			UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ablation] %s -> regime %s, %d card(s) to measure."),
				Step.Label, RegimeToString(S.Regime), S.CardQueue.Num());
			S.Phase = EAblationPhase::BeginCard;
			break;
		}

		case EAblationPhase::BeginCard:
		{
			if (S.CardCursor >= S.CardQueue.Num())
			{
				S.Phase = S.bAllDatasets ? EAblationPhase::LoadNextDataset : EAblationPhase::Finished;
				break;
			}

			const uint8 OptIndex = S.CardQueue[S.CardCursor];
			const FOptimizationDispatchResult Dry = UOptimizationDispatchLib::GetApplicability(World, OptIndex);

			S.PendingCell = FAblationCell();
			S.PendingCell.Regime = S.Regime;
			S.PendingCell.OptIndex = OptIndex;
			S.PendingCell.OptName = Dry.OptimizationName.IsEmpty()
				? UOptimizationDispatchLib::GetOptimizationName(OptIndex)
				: Dry.OptimizationName;
			S.PendingCell.Applicability = Dry.Applicability;
			S.PendingCell.Lever = Dry.Lever;
			S.PendingCell.Pose = S.PoseLabel;

			UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ablation] (%d/%d) %s -- baseline ..."),
				S.CardCursor + 1, S.CardQueue.Num(), *S.PendingCell.OptName);

			UOptimizationDispatchLib::ResetAllOptimizations(World);

			// THE BASELINE OF A CARD IS THAT CARD SWITCHED OFF, not the general baseline.
			//
			// Measured on the 31 Jul run: frustum culling, occlusion and Nanite all reported 1.00x,
			// because their levers are ON in the measurement baseline (they are engine defaults, and
			// ResetAllOptimizations restores them). Enabling a card that is already enabled leaves the
			// scene untouched, so the run sampled the SAME state twice and printed the difference as
			// noise -- while §C.3 measured 2.96x for the same lever, by turning it OFF to get its
			// baseline.
			//
			// Disabling first makes the pair the contrast of the lever itself, which is what an
			// ablation cell means, and it is uniform: it works whether the optimization is on or off by
			// default. On Lumen and distance culling it changes nothing, since disabling those was
			// already what the baseline did.
			const FOptimizationDispatchResult Off =
				UOptimizationDispatchLib::ApplyOptimization(World, static_cast<uint8>(S.PendingCell.OptIndex), false);
			if (!Off.Lever.IsEmpty())
			{
				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ablation]      baseline lever: %s"), *Off.Lever);
			}

			ResetAccumulators();
			BeginSettle();
			S.PendingBaselineAfter = FAblationSample();
			S.FramesLeft = EffectiveWarmup();
			S.Phase = EAblationPhase::WarmupBaseline;
			break;
		}

		case EAblationPhase::WarmupBaseline:
			if (TickSettle(DeltaSeconds, S.FramesLeft))
			{
				ResetAccumulators();
				S.FramesLeft = S.SampleFrames;
				S.Phase = EAblationPhase::SampleBaseline;
			}
			break;

		case EAblationPhase::SampleBaseline:
			AccumulateFrame(DeltaSeconds);
			if (--S.FramesLeft <= 0)
			{
				S.PendingBaseline = CloseSample();

				const FOptimizationDispatchResult Applied =
					UOptimizationDispatchLib::ApplyOptimization(World, static_cast<uint8>(S.PendingCell.OptIndex), true);
				S.PendingCell.Lever = Applied.Lever;

				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ablation]      lever: %s"), *Applied.Lever);

				BeginSettle();
				S.FramesLeft = EffectiveWarmup();
				S.Phase = EAblationPhase::WarmupOptimized;
			}
			break;

		case EAblationPhase::WarmupOptimized:
			if (TickSettle(DeltaSeconds, S.FramesLeft))
			{
				ResetAccumulators();
				S.FramesLeft = S.SampleFrames;
				S.Phase = EAblationPhase::SampleOptimized;
			}
			break;

		case EAblationPhase::SampleOptimized:
			AccumulateFrame(DeltaSeconds);
			if (--S.FramesLeft <= 0)
			{
				S.PendingCell.Optimized = CloseSample();

				// Back to the card's own baseline -- disabled, not merely reset -- and measure it AGAIN.
				// See FAblationCell::BaselineDriftPct: with a one-sided baseline, a scene whose cost is
				// still climbing charges the whole rise to the optimization, and a real gain can print
				// as a regression. The two bracketing samples must be of the SAME state to cancel it,
				// which is why this repeats the disable rather than calling the plain reset.
				UOptimizationDispatchLib::ResetAllOptimizations(World);
				UOptimizationDispatchLib::ApplyOptimization(World, static_cast<uint8>(S.PendingCell.OptIndex), false);
				BeginSettle();
				S.FramesLeft = EffectiveWarmup();
				S.Phase = EAblationPhase::WarmupBaselineAfter;
			}
			break;

		case EAblationPhase::WarmupBaselineAfter:
			if (TickSettle(DeltaSeconds, S.FramesLeft))
			{
				ResetAccumulators();
				S.FramesLeft = S.SampleFrames;
				S.Phase = EAblationPhase::SampleBaselineAfter;
			}
			break;

		case EAblationPhase::SampleBaselineAfter:
			AccumulateFrame(DeltaSeconds);
			if (--S.FramesLeft <= 0)
			{
				S.PendingBaselineAfter = CloseSample();
				S.PendingCell.Baseline = MergeBaselines(S.PendingBaseline, S.PendingBaselineAfter);
				S.Phase = EAblationPhase::FinishCard;
			}
			break;

		case EAblationPhase::FinishCard:
		{
			FAblationCell& Cell = S.PendingCell;
			const float Base = Cell.Baseline.Frame.Median;
			const float Opt = Cell.Optimized.Frame.Median;
			const float BaseGpu = Cell.Baseline.GPU.Median;
			const float OptGpu = Cell.Optimized.GPU.Median;

			Cell.FrameRatio = (Opt > KINDA_SMALL_NUMBER) ? Base / Opt : 0.f;
			Cell.GpuRatio = (OptGpu > KINDA_SMALL_NUMBER) ? BaseGpu / OptGpu : 0.f;
			Cell.FrameDeltaPct = (Base > KINDA_SMALL_NUMBER) ? 100.f * (Opt - Base) / Base : 0.f;
			Cell.bAboveNoise = FMath::Abs(Cell.FrameDeltaPct) > NoiseThresholdPct;
			Cell.bVerifyVisually = Cell.FrameRatio >= SuspiciousRatio;

			const float BeforeMs = S.PendingBaseline.Frame.Median;
			const float AfterMs = S.PendingBaselineAfter.Frame.Median;
			Cell.BaselineDriftPct = (S.PendingBaselineAfter.bValid && BeforeMs > KINDA_SMALL_NUMBER)
				? 100.f * (AfterMs - BeforeMs) / BeforeMs : 0.f;

			// A cell whose scene moved as much as the optimization did has not been measured, whatever
			// number came out. Reported rather than dropped: the drift is itself a property of the
			// regime, and hiding it would leave the next run to rediscover it.
			//
			// THE DRIFT MUST ALSO CLEAR THE NOISE FLOOR, or this condemns exactly the cells it should
			// confirm. A genuinely null result has an effect near zero, so ANY drift beats it and every
			// measured null would print as "not measured" -- turning the matrix's most valuable cells
			// (the predicted zeros of §A.3.3 and §D.5) into blanks. Below the threshold, drift and
			// effect are both noise, and "no effect above 8.4 %" is a finding.

			// NO LEVER MEANS NO EXPERIMENT. Frustum culling on the molecular regime reports "no lever
			// (no engine CVar exists)" -- the renderer's frustum test is not exposed as a switch. Both
			// phases then sample the identical scene, and their difference is pure noise which can
			// wander past the threshold and print as an effect (it did: +8.4 % on the 31 Jul run).
			// The applicability already says so; the verdict has to agree with it.
			if (Cell.Lever.IsEmpty() || Cell.Lever.Contains(TEXT("no lever")))
			{
				Cell.bAboveNoise = false;
				UE_LOG(LogTemp, Display,
					TEXT("[UnrealVis][ablation]      no lever exists in this regime -- both phases "
						 "sampled the same scene; the %+.1f %% is noise, not an effect."),
					Cell.FrameDeltaPct);
			}

			if (FMath::Abs(Cell.BaselineDriftPct) > NoiseThresholdPct
				&& FMath::Abs(Cell.BaselineDriftPct) > FMath::Abs(Cell.FrameDeltaPct))
			{
				Cell.bAboveNoise = false;
				UE_LOG(LogTemp, Warning,
					TEXT("[UnrealVis][ablation]      baseline drifted %+.1f %% (%.2f -> %.2f ms) -- more "
						 "than the effect itself (%+.1f %%). Cell NOT trustworthy; lengthen the warmup."),
					Cell.BaselineDriftPct, BeforeMs, AfterMs, Cell.FrameDeltaPct);
			}

			// A fresh measurement replaces a stored one for the same pair, never sits beside it.
			// Keyed by pose as well: a street cell and an overview cell of the same lever are two
			// results, not two attempts at one.
			S.Cells.RemoveAll([&Cell](const FAblationCell& Existing)
			{
				return Existing.Regime == Cell.Regime
					&& Existing.OptIndex == Cell.OptIndex
					&& Existing.Pose == Cell.Pose;
			});
			S.Cells.Add(Cell);

			UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ablation]      %.2f -> %.2f ms (%.2fx, %+.1f %%) %s"),
				Base, Opt, Cell.FrameRatio, Cell.FrameDeltaPct,
				Cell.bVerifyVisually ? TEXT("<-- CHECK THE SCREEN IS NOT EMPTY")
					: (Cell.bAboveNoise ? TEXT("") : TEXT("(within noise)")));

			UOptimizationDispatchLib::ResetAllOptimizations(World);
			++S.CardCursor;
			S.Phase = EAblationPhase::BeginCard;
			break;
		}

		case EAblationPhase::Finished:
			EndRun(TEXT("finished"));
			return false;

		default:
			EndRun(TEXT("aborted: unexpected phase"));
			return false;
		}

		return true;
	}
}

bool UAblationRunnerLib::StartAblation(UObject* WorldContextObject, int32 SampleFrames, int32 WarmupFrames,
	bool bAllDatasets, FString& OutReason)
{
	FAblationState& S = State();
	if (S.Phase != EAblationPhase::Idle)
	{
		OutReason = TEXT("An ablation is already running. unrealvis.AblationStop first.");
		return false;
	}

	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	if (!World)
	{
		OutReason = TEXT("No world.");
		return false;
	}

	// CARRY FORWARD WHAT IS ALREADY MEASURED, so a partial run does not erase a full one.
	//
	// The report is written from the whole cell set, and a run measuring one regime would otherwise
	// overwrite ablation_latest.json with only that regime's cells -- losing the other two, which the
	// radar then reports as never measured. Fresh cells still replace stored ones for the same pair
	// (FinishCard removes before adding), so re-measuring one regime updates it and leaves the rest.
	if (S.Cells.Num() == 0)
	{
		UAblationRunnerLib::LoadMeasuredCells(FString());
	}

	S.World = World;
	S.SampleFrames = FMath::Max(10, SampleFrames);
	S.WarmupFrames = FMath::Max(5, WarmupFrames);
	S.bAllDatasets = bAllDatasets;
	S.DatasetCursor = -1;
	S.CardCursor = 0;
	S.StartTime = FPlatformTime::Seconds();

	if (bAllDatasets)
	{
		S.Phase = EAblationPhase::LoadNextDataset;
	}
	else
	{
		S.Regime = UOptimizationDispatchLib::DetectRegime(World);
		if (S.Regime == EUnrealVisRegime::None)
		{
			OutReason = TEXT("Nothing is loaded, so there is no regime to measure against. Load a dataset "
				"first, or run unrealvis.AblationAll to have the sweep load all three itself.");
			return false;
		}

		S.PoseLabel = ResolveAndApplyPose(World, S.Regime);
		S.CardQueue = BuildCardQueue(World);
		if (S.CardQueue.Num() == 0)
		{
			OutReason = FString::Printf(
				TEXT("No card reaches a lever in regime %s. That is a result, not an error -- but there "
					 "is nothing to sample."), RegimeToString(S.Regime));
			return false;
		}
		S.Phase = EAblationPhase::BeginCard;
	}

	UncapFrameRate();

	// One tick per frame: the delay is 0, so the ticker runs in lockstep with the frames it measures.
	S.Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&TickAblation), 0.f);

	// Three sampled phases per card now, not two: baseline, optimized, baseline again.
	const int32 PerCardFrames = 3 * (S.SampleFrames + S.WarmupFrames);
	UE_LOG(LogTemp, Display,
		TEXT("[UnrealVis][ablation] started. %s | sample %d, warmup %d -> ~%d frames per card. "
			 "HOLD THE CAMERA STILL until it reports 'finished'."),
		bAllDatasets ? TEXT("all three datasets") : RegimeToString(S.Regime),
		S.SampleFrames, S.WarmupFrames, PerCardFrames);

	SuspendBackgroundThrottle();

	OutReason = TEXT("running");
	return true;
}

void UAblationRunnerLib::StopAblation()
{
	if (State().Phase != EAblationPhase::Idle)
	{
		EndRun(TEXT("stopped by request"));
	}
}

bool UAblationRunnerLib::IsAblationRunning()
{
	return State().Phase != EAblationPhase::Idle;
}

FString UAblationRunnerLib::GetAblationProgress()
{
	const FAblationState& S = State();
	if (S.Phase == EAblationPhase::Idle)
	{
		return FString::Printf(TEXT("idle (%d cell(s) measured)"), S.Cells.Num());
	}

	const TCHAR* PhaseName = TEXT("working");
	switch (S.Phase)
	{
	case EAblationPhase::WarmupBaseline:  PhaseName = TEXT("baseline warmup"); break;
	case EAblationPhase::SampleBaseline:  PhaseName = TEXT("baseline sampling"); break;
	case EAblationPhase::WarmupOptimized: PhaseName = TEXT("optimized warmup"); break;
	case EAblationPhase::SampleOptimized: PhaseName = TEXT("optimized sampling"); break;
	case EAblationPhase::LoadNextDataset: PhaseName = TEXT("loading dataset"); break;
	default: break;
	}

	return FString::Printf(TEXT("%d / %d  %s -- %s"),
		FMath::Min(S.CardCursor + 1, S.CardQueue.Num()), S.CardQueue.Num(),
		*S.PendingCell.OptName, PhaseName);
}

TArray<FAblationCell> UAblationRunnerLib::GetMeasuredCells()
{
	FAblationState& S = State();
	if (!S.bLoadedFromDisk)
	{
		UAblationRunnerLib::LoadMeasuredCells(FString());
	}
	return S.Cells;
}

bool UAblationRunnerLib::GetMeasuredCell(EUnrealVisRegime Regime, int32 OptIndex, FAblationCell& OutCell)
{
	FAblationState& S = State();
	if (!S.bLoadedFromDisk)
	{
		UAblationRunnerLib::LoadMeasuredCells(FString());
	}

	for (const FAblationCell& Cell : S.Cells)
	{
		if (Cell.Regime == Regime && Cell.OptIndex == OptIndex)
		{
			OutCell = Cell;
			return true;
		}
	}
	return false;
}

int32 UAblationRunnerLib::GetMeasuredCellsFor(EUnrealVisRegime Regime, int32 OptIndex, TArray<FAblationCell>& OutCells)
{
	OutCells.Reset();

	FAblationState& S = State();
	if (!S.bLoadedFromDisk)
	{
		UAblationRunnerLib::LoadMeasuredCells(FString());
	}

	for (const FAblationCell& Cell : S.Cells)
	{
		if (Cell.Regime == Regime && Cell.OptIndex == OptIndex)
		{
			OutCells.Add(Cell);
		}
	}
	return OutCells.Num();
}

int32 UAblationRunnerLib::LoadMeasuredCells(const FString& JsonPath)
{
	FAblationState& S = State();
	S.bLoadedFromDisk = true;   // set first: a missing file must not retry on every widget paint

	TArray<FString> Candidates;
	if (!JsonPath.IsEmpty())
	{
		Candidates.Add(JsonPath);
	}
	else
	{
		const FString Dir = ResolveOutputDirectory();
		Candidates.Add(Dir / TEXT("ablation_latest.json"));
		Candidates.Add(Dir / TEXT("ablation.json"));
	}

	int32 Loaded = 0;
	for (const FString& Path : Candidates)
	{
		FString Raw;
		if (!FFileHelper::LoadFileToString(Raw, *Path))
		{
			continue;
		}

		TSharedPtr<FJsonObject> Root;
		TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Raw);
		if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][ablation] %s is not valid JSON -- skipped."), *Path);
			continue;
		}

		const TArray<TSharedPtr<FJsonValue>>* Cells = nullptr;
		if (!Root->TryGetArrayField(TEXT("cells"), Cells) || !Cells)
		{
			continue;
		}

		for (const TSharedPtr<FJsonValue>& Value : *Cells)
		{
			const TSharedPtr<FJsonObject> Obj = Value.IsValid() ? Value->AsObject() : nullptr;
			if (!Obj.IsValid())
			{
				continue;
			}

			// A curated cell without an index is a whisker or a representation entry: real, measured,
			// and not a card. It has no place on a card's radar, so it is skipped here rather than
			// coerced onto index 0.
			double IndexNumber = -1.0;
			if (!Obj->TryGetNumberField(TEXT("opt_index"), IndexNumber) || IndexNumber < 0.0)
			{
				continue;
			}

			const TSharedPtr<FJsonObject>* BaseObj = nullptr;
			const TSharedPtr<FJsonObject>* OptObj = nullptr;
			if (!Obj->TryGetObjectField(TEXT("baseline"), BaseObj)
				|| !Obj->TryGetObjectField(TEXT("optimized"), OptObj))
			{
				continue;   // curated cells that carry a series instead of a pair
			}

			FAblationCell Cell;
			Cell.Regime = RegimeFromString(Obj->GetStringField(TEXT("regime")));
			Cell.OptIndex = static_cast<int32>(IndexNumber);
			Obj->TryGetStringField(TEXT("opt_name"), Cell.OptName);
			Obj->TryGetStringField(TEXT("lever"), Cell.Lever);
			Obj->TryGetStringField(TEXT("pose"), Cell.Pose);

			// Carry the drift across too. Leaving it at zero would make a cell loaded from disk claim a
			// perfectly still scene -- a stronger statement than the one that was actually recorded, and
			// the sort of quiet upgrade this file exists to prevent.
			double DriftNumber = 0.0;
			if (Obj->TryGetNumberField(TEXT("baseline_drift_pct"), DriftNumber))
			{
				Cell.BaselineDriftPct = static_cast<float>(DriftNumber);
			}

			FString Verdict;
			Obj->TryGetStringField(TEXT("verdict"), Verdict);
			Cell.Applicability = (Verdict == TEXT("inert_here"))
				? EOptApplicability::InertHere
				: EOptApplicability::Applies;

			// READING HAS TO RECOVER EVERYTHING WRITING PUT DOWN. Reading only the medians made every
			// reloaded cell claim min = max = spread = 0 and frames_sampled = 0 -- a window with no
			// dispersion at all, which is a STRONGER statement than the one that was recorded, and one
			// no measurement can support. A cell rewritten after such a load lost its window for good:
			// 14 of the 19 cells in ablation_latest.json reached disk that way, medians intact and
			// dispersion gone, so nothing downstream could tell a 120-frame window from a single frame.
			auto ReadStat = [](const TSharedPtr<FJsonObject>* StatsObj, const TCHAR* Name, FAblationStat& Out)
			{
				const TSharedPtr<FJsonObject>* One = nullptr;
				if (!StatsObj || !StatsObj->IsValid() || !(*StatsObj)->TryGetObjectField(Name, One) || !One->IsValid())
				{
					return;
				}
				double N = 0.0;
				if ((*One)->TryGetNumberField(TEXT("median"), N))		{ Out.Median = static_cast<float>(N); }
				if ((*One)->TryGetNumberField(TEXT("min"), N))			{ Out.Min = static_cast<float>(N); }
				if ((*One)->TryGetNumberField(TEXT("max"), N))			{ Out.Max = static_cast<float>(N); }
				if ((*One)->TryGetNumberField(TEXT("spread_pct"), N))	{ Out.SpreadPct = static_cast<float>(N); }
			};

			auto ReadSample = [&ReadStat](const TSharedPtr<FJsonObject>& In, FAblationSample& Out)
			{
				double Number = 0.0;
				if (In->TryGetNumberField(TEXT("frame_ms"), Number))     { Out.Frame.Median = static_cast<float>(Number); }
				if (In->TryGetNumberField(TEXT("gpu_ms"), Number))       { Out.GPU.Median = static_cast<float>(Number); }
				if (In->TryGetNumberField(TEXT("render_cpu_ms"), Number)){ Out.Render.Median = static_cast<float>(Number); }
				if (In->TryGetNumberField(TEXT("game_ms"), Number))      { Out.Game.Median = static_cast<float>(Number); }
				if (In->TryGetNumberField(TEXT("rhi_ms"), Number))       { Out.RHI.Median = static_cast<float>(Number); }
				if (In->TryGetNumberField(TEXT("frames_sampled"), Number)){ Out.FramesSampled = static_cast<int32>(Number); }

				// The stats block overwrites the flat medians it was written from, so a file whose two
				// copies disagree resolves to the windowed one rather than to whichever was read last.
				const TSharedPtr<FJsonObject>* Stats = nullptr;
				if (In->TryGetObjectField(TEXT("stats"), Stats))
				{
					ReadStat(Stats, TEXT("frame"), Out.Frame);
					ReadStat(Stats, TEXT("gpu"), Out.GPU);
					ReadStat(Stats, TEXT("render_cpu"), Out.Render);
					ReadStat(Stats, TEXT("game"), Out.Game);
					ReadStat(Stats, TEXT("rhi"), Out.RHI);
				}
				Out.bValid = Out.Frame.Median > 0.f;
			};
			ReadSample(*BaseObj, Cell.Baseline);
			ReadSample(*OptObj, Cell.Optimized);

			if (!Cell.Baseline.bValid || !Cell.Optimized.bValid)
			{
				continue;
			}

			Cell.FrameRatio = Cell.Optimized.Frame.Median > KINDA_SMALL_NUMBER
				? Cell.Baseline.Frame.Median / Cell.Optimized.Frame.Median : 0.f;
			Cell.GpuRatio = Cell.Optimized.GPU.Median > KINDA_SMALL_NUMBER
				? Cell.Baseline.GPU.Median / Cell.Optimized.GPU.Median : 0.f;
			Cell.FrameDeltaPct = Cell.Baseline.Frame.Median > KINDA_SMALL_NUMBER
				? 100.f * (Cell.Optimized.Frame.Median - Cell.Baseline.Frame.Median) / Cell.Baseline.Frame.Median : 0.f;
			Cell.bAboveNoise = FMath::Abs(Cell.FrameDeltaPct) > NoiseThresholdPct;

			// THE DISQUALIFICATIONS SURVIVE THE ROUND TRIP TOO. FinishCard withdraws the verdict in two
			// cases -- no lever exists in this regime, so both phases sampled the same scene; and the
			// baseline moved more between its bracketing samples than the optimization moved the frame.
			// Recomputing from the threshold alone rebuilt the verdict WITHOUT them, so a cell the
			// measuring run had already disqualified came back from disk claiming an effect. The rule
			// has to read the same on both sides of the file.
			if (Cell.Lever.IsEmpty() || Cell.Lever.Contains(TEXT("no lever")))
			{
				Cell.bAboveNoise = false;
			}
			if (FMath::Abs(Cell.BaselineDriftPct) > NoiseThresholdPct
				&& FMath::Abs(Cell.BaselineDriftPct) > FMath::Abs(Cell.FrameDeltaPct))
			{
				Cell.bAboveNoise = false;
			}

			// A cell measured this session outranks a stored one: it was taken on this build, on this
			// machine, on the scene currently authored.
			const bool bAlreadyHave = S.Cells.ContainsByPredicate([&Cell](const FAblationCell& Existing)
			{
				return Existing.Regime == Cell.Regime
					&& Existing.OptIndex == Cell.OptIndex
					&& Existing.Pose == Cell.Pose;
			});
			if (!bAlreadyHave)
			{
				S.Cells.Add(Cell);
				++Loaded;
			}
		}

		UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ablation] loaded %d measured cell(s) from %s"), Loaded, *Path);
		if (Loaded > 0)
		{
			break;
		}
	}

	return Loaded;
}

FString UAblationRunnerLib::GetLastReportPath()
{
	return State().LastReportPath;
}

// ---------------------------------------------------------------------------------------------
// Console entry points. New commands need a full build -- Live Coding does not re-run the
// static construction of an FAutoConsoleCommand.
// ---------------------------------------------------------------------------------------------

static void AblationCommand(const TArray<FString>& Args, UWorld* World, FOutputDevice& Output, bool bAll)
{
	const int32 Sample = Args.Num() > 0 ? FCString::Atoi(*Args[0]) : 60;
	const int32 Warmup = Args.Num() > 1 ? FCString::Atoi(*Args[1]) : 30;

	FString Reason;
	if (!UAblationRunnerLib::StartAblation(World, Sample, Warmup, bAll, Reason))
	{
		Output.Logf(TEXT("[UnrealVis][ablation] %s"), *Reason);
		return;
	}
	Output.Logf(TEXT("[UnrealVis][ablation] running. Progress goes to the log; do not move the camera."));
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GAblationCommand(
	TEXT("unrealvis.Ablation"),
	TEXT("Measure every applicable optimization of the LOADED regime. Args: [sampleFrames=60] [warmupFrames=30]. "
		 "Writes data/numbers/ablation_run_*.json and a paste-ready markdown table."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(
		[](const TArray<FString>& Args, UWorld* World, FOutputDevice& Output)
		{
			AblationCommand(Args, World, Output, /*bAll=*/false);
		}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GAblationAllCommand(
	TEXT("unrealvis.AblationAll"),
	TEXT("Load molecular, then point cloud, then CT, measuring every applicable optimization of each. "
		 "Args: [sampleFrames=60] [warmupFrames=30]. The whole matrix from one command."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(
		[](const TArray<FString>& Args, UWorld* World, FOutputDevice& Output)
		{
			AblationCommand(Args, World, Output, /*bAll=*/true);
		}));

static FAutoConsoleCommandWithOutputDevice GAblationStopCommand(
	TEXT("unrealvis.AblationStop"),
	TEXT("Abort the running ablation. Levers are restored and whatever was measured is written out."),
	FConsoleCommandWithOutputDeviceDelegate::CreateStatic(
		[](FOutputDevice& Output)
		{
			if (!UAblationRunnerLib::IsAblationRunning())
			{
				Output.Logf(TEXT("[UnrealVis][ablation] nothing running."));
				return;
			}
			UAblationRunnerLib::StopAblation();
		}));

static FAutoConsoleCommandWithOutputDevice GAblationStatusCommand(
	TEXT("unrealvis.AblationStatus"),
	TEXT("Progress of the run, and where the last report was written."),
	FConsoleCommandWithOutputDeviceDelegate::CreateStatic(
		[](FOutputDevice& Output)
		{
			Output.Logf(TEXT("[UnrealVis][ablation] %s"), *UAblationRunnerLib::GetAblationProgress());
			const FString Path = UAblationRunnerLib::GetLastReportPath();
			Output.Logf(TEXT("[UnrealVis][ablation] last report: %s"), Path.IsEmpty() ? TEXT("(none yet)") : *Path);
		}));
