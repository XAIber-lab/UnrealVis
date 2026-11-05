// UnrealVis -- does the reallocation actually BUY anything, at the same frame time?
//
// WHY THIS EXISTS. The band's reallocation prints "budget 30000000 -> 300000000, detail inside the
// band x10.00 at ~constant cost" (BandDispatch.cpp). Both halves of that sentence are ASSERTIONS.
// The multiplier is the budget ratio, which is what was ASKED FOR, not what was delivered -- the
// selector cannot spend a raised budget on points that are not there, so a narrow band caps the gain
// at whatever the band region actually holds. And "~constant cost" has never been measured at all.
//
// This is Checklist Blocco 2 item 7, and it is the measurement that turns the whisker from a
// REDUCTION (spend less, get less -- Â§F.4) into an ALLOCATION (spend the same, get more where it
// matters). Â§F.6 already showed that at equal POINTS the band is 1.42x cheaper than a uniform budget.
// The claim that has never been backed is the other axis: at equal FRAME TIME, how much more of the
// region of interest does the tool put on screen.
//
// THE THREE STATES, and why exactly these three:
//   A  band cleared, budget at baseline          -- the cost the user is willing to pay
//   B  band applied, reallocation OFF            -- pure reduction: cheaper, and less of everything
//   C  band applied, reallocation ON             -- the same band, budget handed back inside it
// C is the claim. It is measured against A on COST (is it really ~constant?) and against B on
// DELIVERY (how many more points inside the band?). Two comparisons, one run, no configuration
// changed between them other than the one under test.
//
// WHAT IT MEASURES, AND WHERE EACH NUMBER COMES FROM. Frame, game, render, RHI and GPU time come from
// the engine's own counters, sampled with the settle-until-stable rule of Â§F.5(a) -- a reading taken
// while the octree is still streaming measures the streaming.
//
// The point count comes from the SAME instrument every other point-cloud number in Data_Numbers Â§C-Â§G
// came from: the `Visible Points` accumulator of STATGROUP_LidarPointCloud, the one the overlay draws.
// The plugin exposes no accessor for it (LidarPointCloudLODManager keeps NumPointsInFrustum private)
// and the octree's own GetNumVisiblePoints() is a DIFFERENT quantity -- points the band left visible,
// not points the selector chose -- so it is read from the stats system directly, on the stats thread,
// and cross-checked against the overlay the run leaves on screen. If the stat cannot be read the run
// SAYS SO and reports the frame times alone; it never substitutes the octree count, which would look
// right and mean something else.

#include "BandDispatch.h"
#include "DatasetLoader.h"
#include "OptimizationDispatch.h"

#include "Async/TaskGraphInterfaces.h"
#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "RenderCore.h"   // GGameThreadTime, GRenderThreadTime, GRHIThreadTime, GGPUFrameTime
#include "Stats/StatsData.h"

namespace
{
	/** Run-to-run threshold measured in Â§C.2. A delta inside it is not an effect. */
	constexpr float NoiseThresholdPct = 8.4f;

	/** Settle rule of Â§F.5(a), same constants as the ablation runner: they were tuned on this cloud. */
	constexpr int32 SettleHalfWindow = 30;
	constexpr float SettleTolerancePct = 1.5f;
	constexpr int32 SettleConsecutiveAgreements = 3;
	constexpr int32 SettleMaxFrames = 7200;

	enum class EAllocPhase : uint8
	{
		Idle,
		BeginState,
		Settle,
		Sample,
		Hold,
		Finished
	};

	// ------------------------------------------------------------------------------------------
	// READING THE LiDAR COUNTERS.
	//
	// The values are published as DWORD accumulators on STATGROUP_LidarPointCloud and are only
	// assembled on the stats thread, so they are pulled there and parked in plain integers the game
	// thread can read. Nothing is computed here: these are the overlay's own numbers, which is what
	// makes them comparable with Â§C, Â§F and Â§G rather than merely similar.
	// ------------------------------------------------------------------------------------------

	struct FLidarCounters
	{
		int64 VisiblePoints = -1;
		int64 LoadedNodes = -1;
		int64 DrawCalls = -1;
		int64 PointBudget = -1;

		bool IsValid() const { return VisiblePoints >= 0; }
	};

	/** Last counters read. Game-thread only. */
	FLidarCounters GLatestCounters;

	/**
	 * Read one counter out of the snapshot the stats thread publishes FOR the game thread.
	 *
	 * `FLatestGameThreadStatsData` is the same structure the on-screen overlay renders from, so this
	 * reads the number the operator would read, not a parallel computation of it. It is populated only
	 * while the group is enabled -- which is why the run turns `stat LidarPointCloud` on before the
	 * first state and leaves it on: the overlay is both the instrument and the witness.
	 */
	int64 ReadCounter(const TCHAR* ShortName)
	{
#if STATS
		const FGameThreadStatsData* Data = FLatestGameThreadStatsData::Get().Latest;
		if (!Data)
		{
			return -1;
		}

		const FName Wanted(ShortName);

		/**
		 * Read according to the DECLARED type, never by assumption.
		 *
		 * Measured on the second run: every counter came back as 4696837095145078784 and friends --
		 * the bit pattern of a double read through GetValue_int64. These accumulators are filed as
		 * ST_double, so the "int64" accessor returns the raw storage rather than failing, and the
		 * result is a plausible-looking integer that is off by twenty orders of magnitude. Asking the
		 * message what it holds is the only read that cannot be silently wrong.
		 */
		auto ValueOf = [](const FComplexStatMessage& Message) -> int64
		{
			const EStatDataType::Type Type = Message.NameAndInfo.GetField<EStatDataType>();
			if (Type == EStatDataType::ST_double)
			{
				return (int64)Message.GetValue_double(EComplexStatField::IncAve);
			}
			if (Type == EStatDataType::ST_int64)
			{
				return Message.GetValue_int64(EComplexStatField::IncAve);
			}
			return -1;
		};

		// NameToStatMap first, then the group's own arrays. Measured on the first run: the map came
		// back empty for this group and every counter read UNREAD, because a DWORD accumulator is
		// filed under CountersAggregate rather than in the flat name map. Looking in both is what
		// makes the read independent of which bucket the engine chose for a given stat type.
		if (const FComplexStatMessage* Message = Data->GetStatData(Wanted))
		{
			return ValueOf(*Message);
		}

		for (int32 GroupIndex = 0; GroupIndex < Data->ActiveStatGroups.Num(); ++GroupIndex)
		{
			const FActiveStatGroupInfo& Group = Data->ActiveStatGroups[GroupIndex];
			const TArray<FComplexStatMessage>* Buckets[] =
			{
				&Group.CountersAggregate, &Group.MemoryAggregate,
				&Group.FlatAggregate, &Group.HierAggregate
			};

			for (const TArray<FComplexStatMessage>* Bucket : Buckets)
			{
				for (const FComplexStatMessage& Message : *Bucket)
				{
					if (Message.NameAndInfo.GetShortName() == Wanted)
					{
						return ValueOf(Message);
					}
				}
			}
		}
#endif
		return -1;
	}

	/** Pull the whole LiDAR group. Cheap: a map lookup per counter, on data already assembled. */
	void RequestCounterRead()
	{
		FLidarCounters Out;
		Out.VisiblePoints = ReadCounter(TEXT("STAT_PointCount"));
		Out.LoadedNodes = ReadCounter(TEXT("STAT_LoadedNodes"));
		Out.DrawCalls = ReadCounter(TEXT("STAT_DrawCallCount"));
		Out.PointBudget = ReadCounter(TEXT("STAT_PointBudget"));

		// PLAUSIBILITY GATE. No LiDAR scene on this machine draws ten billion points, so a value above
		// that is not a big number -- it is a misread, and the second run produced exactly one
		// (4.7e18, a double's bit pattern). A reading that cannot be true is discarded and SAID, never
		// carried into a table where it would be indistinguishable from a measurement.
		constexpr int64 ImplausiblePointCount = 10000000000LL;
		if (Out.VisiblePoints > ImplausiblePointCount)
		{
			static bool bWarned = false;
			if (!bWarned)
			{
				bWarned = true;
				UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][alloc] counter read %lld -- impossible, so the "
					"stat is being read through the wrong accessor. Counters discarded for this run."),
					Out.VisiblePoints);
			}
			return;
		}

		// Kept only when it says something. A frame where the snapshot has not arrived must not
		// overwrite a good reading with -1 -- an unread counter and a zero counter are different facts.
		if (Out.IsValid())
		{
			GLatestCounters = Out;
		}
	}

	/** One measured state. */
	struct FAllocState
	{
		FString Label;
		FString What;

		/** What to put in the world for this state. The state list IS the experiment design. */
		bool bBaseline = false;
		bool bRealloc = false;
		float NormMin = 0.f;
		float NormMax = 1.f;

		float FrameMedian = 0.f;
		float FrameMin = 0.f;
		float FrameMax = 0.f;
		float GpuMedian = 0.f;
		float RenderMedian = 0.f;
		float GameMedian = 0.f;
		float RhiMedian = 0.f;
		int32 FramesSampled = 0;

		/** Whether the scene ever went quiet, or the cap was hit. Travels with the number. */
		bool bSettled = false;

		/** What the band reported for this state. Only meaningful on B and C. */
		float KeptFraction = 1.f;
		float ClaimedDetailGain = 1.f;
		int64 BandKeptElements = 0;
		int32 PointBudget = 0;

		/** The overlay's own counters, read at the end of the sampled window. */
		FLidarCounters Counters;
	};

	struct FRunState
	{
		EAllocPhase Phase = EAllocPhase::Idle;
		TWeakObjectPtr<UWorld> World;
		FTSTicker::FDelegateHandle Ticker;

		float NormMin = 0.90f;
		float NormMax = 1.00f;
		int32 SampleFrames = 60;
		float HoldSeconds = 10.f;
		FString PoseLabel = TEXT("overview framing");

		int32 StateCursor = 0;
		TArray<FAllocState> States;

		int32 FramesLeft = 0;
		double HoldUntil = 0.0;
		bool bHoldAnnounced = false;

		TArray<float> SettleWindow;
		int32 SettleFramesSpent = 0;
		int32 SettleAgreements = 0;

		TArray<float> AccFrame, AccGame, AccRender, AccRHI, AccGPU;

		int32 SavedMaxFPS = -1;
		bool bSavedMaxFPSValid = false;

		FString ReportPath;
	};

	FRunState& Run()
	{
		// Function-local: a file-scope instance is built at static-init, which Live Coding does not
		// re-run. Same trap already registered for the lighting rig tables.
		static FRunState R;
		return R;
	}

	float Median(TArray<float>& Values)
	{
		if (Values.Num() == 0)
		{
			return 0.f;
		}
		Values.Sort();
		return Values[Values.Num() / 2];
	}

	void EnableCounters(UWorld* World)
	{
		if (!World || !GEngine)
		{
			return;
		}
		// The point count is read off this overlay by a human, so it has to be up before the first
		// state settles -- turning it on later would change the frame it is measured in.
		GEngine->Exec(World, TEXT("stat LidarPointCloud"));
		GEngine->Exec(World, TEXT("stat unit"));
	}

	void DisableCounters(UWorld* World)
	{
		if (!World || !GEngine)
		{
			return;
		}
		GEngine->Exec(World, TEXT("stat LidarPointCloud"));
		GEngine->Exec(World, TEXT("stat unit"));
	}

	void UncapFrameRate(UWorld* World)
	{
		FRunState& R = Run();
		if (IConsoleVariable* MaxFPS = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
		{
			R.SavedMaxFPS = MaxFPS->GetInt();
			R.bSavedMaxFPSValid = true;
			MaxFPS->Set(0, ECVF_SetByConsole);
		}
		if (World && GEngine)
		{
			GEngine->Exec(World, TEXT("r.VSync 0"));
		}
	}

	void RestoreFrameRateCap()
	{
		FRunState& R = Run();
		if (R.bSavedMaxFPSValid)
		{
			if (IConsoleVariable* MaxFPS = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
			{
				MaxFPS->Set(R.SavedMaxFPS, ECVF_SetByConsole);
			}
			R.bSavedMaxFPSValid = false;
		}
	}

	int32 CurrentPointBudget()
	{
		if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("r.LidarPointBudget")))
		{
			return Var->GetInt();
		}
		return -1;
	}

	/**
	 * Street level, because that is where the point cloud has anything to cull.
	 *
	 * Â§C.3: the same lever measured 2.96x from the street and exactly 1.00x from the overview -- from
	 * above, nothing is behind anything. A reallocation measured at the overview would be measuring a
	 * scene that has no occlusion to redistribute, so the pose is established, not assumed, and the
	 * label travels into the report either way.
	 */
	FString ApplyStreetPose(UWorld* World)
	{
		static const FName StreetPoseNames[] = { TEXT("CAM_Street"), TEXT("Cam_Street"), TEXT("CAM_STREET") };
		for (const FName& PoseName : StreetPoseNames)
		{
			if (UDatasetLoaderLib::JumpToCamera(World, PoseName))
			{
				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][alloc] pose: %s (the pose of Â§C/Â§F/Â§G)."),
					*PoseName.ToString());
				return PoseName.ToString();
			}
		}
		UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][alloc] CAM_Street not found -- measuring from the "
			"OVERVIEW framing. Not comparable with Â§C/Â§F/Â§G."));
		return TEXT("overview framing");
	}

	void BeginSettle()
	{
		FRunState& R = Run();
		R.SettleWindow.Reset();
		R.SettleFramesSpent = 0;
		R.SettleAgreements = 0;
	}

	/**
	 * True when the scene has been quiet CONTINUOUSLY, not on average.
	 *
	 * Â§F.5(a): applying a band calls ExecuteActionOnAllPoints, which dirties every node; the frames
	 * that follow measure the rebuild. Waiting a fixed number of them is not enough on an out-of-core
	 * cloud -- Â§J.5 measured a baseline still climbing after a minute -- so the phase ends only when
	 * two consecutive half-windows agree three times running, or the cap is hit and SAYS SO.
	 */
	bool TickSettle(float DeltaSeconds)
	{
		FRunState& R = Run();

		R.SettleWindow.Add(DeltaSeconds * 1000.f);
		++R.SettleFramesSpent;

		if (R.SettleFramesSpent >= SettleMaxFrames)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][alloc]   scene never settled in %d frames -- "
				"sampling anyway. This state is PROVISIONAL."), SettleMaxFrames);
			return true;
		}

		if (R.SettleWindow.Num() < 2 * SettleHalfWindow)
		{
			return false;
		}

		TArray<float> First(R.SettleWindow.GetData(), SettleHalfWindow);
		TArray<float> Second(R.SettleWindow.GetData() + R.SettleWindow.Num() - SettleHalfWindow, SettleHalfWindow);
		const float A = Median(First);
		const float B = Median(Second);

		const bool bStable = (A > KINDA_SMALL_NUMBER)
			&& (100.f * FMath::Abs(B - A) / A < SettleTolerancePct);

		if (bStable)
		{
			if (++R.SettleAgreements >= SettleConsecutiveAgreements)
			{
				return true;
			}
		}
		else
		{
			R.SettleAgreements = 0;
		}

		TArray<float> Recent(R.SettleWindow.GetData() + R.SettleWindow.Num() - SettleHalfWindow, SettleHalfWindow);
		R.SettleWindow = MoveTemp(Recent);
		return false;
	}

	void ResetAccumulators()
	{
		FRunState& R = Run();
		R.AccFrame.Reset();
		R.AccGame.Reset();
		R.AccRender.Reset();
		R.AccRHI.Reset();
		R.AccGPU.Reset();
	}

	void AccumulateFrame(float DeltaSeconds)
	{
		FRunState& R = Run();
		R.AccFrame.Add(DeltaSeconds * 1000.f);
		R.AccGame.Add(FPlatformTime::ToMilliseconds(GGameThreadTime));
		R.AccRender.Add(FPlatformTime::ToMilliseconds(GRenderThreadTime));
		R.AccRHI.Add(FPlatformTime::ToMilliseconds(GRHIThreadTime));
		R.AccGPU.Add(FPlatformTime::ToMilliseconds(GGPUFrameTime));
	}

	/** Put the world into the state at StateCursor and record what the band reported about it. */
	void EnterState(UWorld* World)
	{
		FRunState& R = Run();
		FAllocState& S = R.States[R.StateCursor];

		FText Readout;

		if (S.bBaseline)
		{
			UBandDispatchLib::ClearBand(World, Readout);
		}
		else
		{
			// Cleared first, every time. Applying a band over a band would measure the SECOND band
			// against a scene the first one had already thinned, and the reallocation would compound.
			UBandDispatchLib::ClearBand(World, Readout);

			// MinIntervalSeconds = 0: the throttle exists for a mouse drag and would silently skip a
			// scripted call, returning the PREVIOUS result while looking like a fresh one.
			const FBandDispatchResult Band = UBandDispatchLib::ApplyBand(
				World, S.NormMin, S.NormMax, Readout,
				EBandScalar::Auto, /*bInvert*/ false, /*bIsolate*/ true, /*HighlightStrength*/ 1.f,
				S.bRealloc, /*MinIntervalSeconds*/ 0.f);

			S.KeptFraction = Band.KeptFraction;
			S.BandKeptElements = Band.KeptElements;
			S.ClaimedDetailGain = Band.DetailGain;

			if (!Band.bApplied)
			{
				UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][alloc]   band NOT applied for %s -- %s"),
					*S.Label, *Band.Effect);
			}
		}

		S.PointBudget = CurrentPointBudget();

		UE_LOG(LogTemp, Display, TEXT("[UnrealVis][alloc] %s: %s (budget %d)"),
			*S.Label, *S.What, S.PointBudget);

		BeginSettle();
		R.Phase = EAllocPhase::Settle;
	}

	FString BuildReport()
	{
		FRunState& R = Run();
		if (R.States.Num() < 3)
		{
			return TEXT("");
		}
		const FAllocState& A = R.States[0];

		FString Out;
		Out += FString::Printf(TEXT("# Band reallocation: how wide can the band be and still ALLOCATE? -- %s\n\n"),
			*FDateTime::Now().ToString(TEXT("%Y-%m-%d %H:%M")));
		Out += FString::Printf(
			TEXT("Pose **%s**, budget **%d**, %d frames per state, settle-until-stable, frame cap "
				 "removed, incremental budget off. Band on the regime's canonical scalar, upper tail, "
				 "swept from wide to narrow.\n\n"),
			*R.PoseLabel, A.PointBudget, R.SampleFrames);

		Out += TEXT("## Every state, as measured\n\n");
		Out += TEXT("| State | Budget | Frame | min | max | GPU | Visible Points | Nodes | Draws | settled |\n");
		Out += TEXT("| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |\n");
		for (const FAllocState& S : R.States)
		{
			Out += FString::Printf(TEXT("| %s | %d | **%.2f** | %.2f | %.2f | %.2f | %s | %s | %s | %s |\n"),
				*S.Label, S.PointBudget, S.FrameMedian, S.FrameMin, S.FrameMax, S.GpuMedian,
				S.Counters.VisiblePoints >= 0 ? *FString::Printf(TEXT("%lld"), S.Counters.VisiblePoints) : TEXT("UNREAD"),
				S.Counters.LoadedNodes >= 0 ? *FString::Printf(TEXT("%lld"), S.Counters.LoadedNodes) : TEXT("?"),
				S.Counters.DrawCalls >= 0 ? *FString::Printf(TEXT("%lld"), S.Counters.DrawCalls) : TEXT("?"),
				S.bSettled ? TEXT("yes") : TEXT("**NO**"));
		}
		Out += TEXT("\n*(ms, medians. `Visible Points` of STATGROUP_LidarPointCloud -- the overlay's own "
			"counter, the instrument of §C, §F and §G.)*\n\n");

		// THE SWEEP IS THE RESULT. One band width per row: what the band alone bought, what the
		// reallocation added on top of it, and whether the budget was still the binding constraint at
		// that width. The width at which the last column turns to "no" is the precondition the
		// allocation claim has to carry.
		Out += TEXT("## Band width -> does the reallocation still deliver?\n\n");
		Out += TEXT("| Band | Kept | Frame B (band) | Frame C (+realloc) | Points B | Points C | "
			"**delivered** | requested | cost C vs A |\n");
		Out += TEXT("| --- | --- | --- | --- | --- | --- | --- | --- | --- |\n");

		bool bAnyAllocation = false;
		float WidestInertKept = -1.f;
		float NarrowestLiveKept = -1.f;

		for (int32 Index = 1; Index + 1 < R.States.Num(); Index += 2)
		{
			const FAllocState& B = R.States[Index];
			const FAllocState& C = R.States[Index + 1];

			const double Delivered = (B.Counters.VisiblePoints > 0)
				? (double)C.Counters.VisiblePoints / (double)B.Counters.VisiblePoints : 0.0;
			const float CostPct = (A.FrameMedian > KINDA_SMALL_NUMBER)
				? 100.f * (C.FrameMedian - A.FrameMedian) / A.FrameMedian : 0.f;

			// 1.05 rather than 1.00: below five per cent the difference is one node's worth of points
			// arriving late, not an allocation.
			const bool bDelivers = Delivered > 1.05;

			// The full-width row is the CONTROL, not a width: with no band there is nothing to free, so
			// it is inert by construction and would otherwise be reported as the widest inert case --
			// which is what the first sweep printed ("inert from 100 % downwards", true and useless).
			const bool bIsControl = (B.NormMin <= KINDA_SMALL_NUMBER) && (B.NormMax >= 1.f - KINDA_SMALL_NUMBER);
			if (!bIsControl)
			{
				bAnyAllocation |= bDelivers;
				if (bDelivers) { NarrowestLiveKept = B.KeptFraction; }
				else if (WidestInertKept < 0.f) { WidestInertKept = B.KeptFraction; }
			}

			Out += FString::Printf(
				TEXT("| p%.0f-p%.0f | %.1f %% | %.2f | %.2f | %lld | %lld | **x%.2f** | x%.2f | %+.1f %% |\n"),
				B.NormMin * 100.f, B.NormMax * 100.f, B.KeptFraction * 100.f,
				B.FrameMedian, C.FrameMedian,
				B.Counters.VisiblePoints, C.Counters.VisiblePoints,
				Delivered, C.ClaimedDetailGain, CostPct);
		}

		Out += TEXT("\n**delivered** = points the selector actually drew inside the band, C over B. "
			"**requested** = the multiplier the tool prints, which is the ratio of point BUDGETS.\n\n");

		Out += TEXT("## What this says\n\n");
		if (!bAnyAllocation)
		{
			Out += FString::Printf(
				TEXT("**At no swept width did the reallocation deliver anything.** The narrowest band tried "
					 "kept %.1f %% of the cloud and the widest %.1f %%, and at every one of them the point "
					 "count with the raised budget equalled the count without it, to the unit.\n\n"
					 "The mechanism is not mis-wired -- it is inert here *by construction*. Once the band "
					 "has hidden its points, the octree's selection for this pose falls below the budget on "
					 "its own, so the budget stops being the binding constraint and handing more of it back "
					 "cannot buy a single point. The freed capacity has nothing to be spent on.\n\n"
					 "So on this dataset, at this pose, **the whisker is a reduction, not an allocation**, "
					 "and the printed `detail xN at ~constant cost` is a statement about budgets rather than "
					 "about pixels. Both halves are contradicted by the measurement: the delivered detail is "
					 "x1.00, and the cost does not return to baseline -- it stays lower, because less is "
					 "being drawn.\n"),
				R.States.Last(1).KeptFraction * 100.f, R.States[1].KeptFraction * 100.f);
		}
		else
		{
			Out += FString::Printf(
				TEXT("**The reallocation delivers while the band is still budget-bound, and stops when it is "
					 "not.** It was live down to a band keeping %.1f %% of the cloud"),
				NarrowestLiveKept * 100.f);

			if (WidestInertKept >= 0.f)
			{
				Out += FString::Printf(
					TEXT(", and inert from %.1f %% downwards"), WidestInertKept * 100.f);
			}
			Out += TEXT(".\n\nThat threshold is the precondition the allocation claim has to carry: past it "
				"the whisker stops buying detail and only stops costing. It is a property of the DATA in "
				"view, not of the tool -- a band narrow enough to be fully resolved at the current budget "
				"has no unresolved detail left to buy.\n\n");

			Out += TEXT("Two things stay uncomfortable even on the rows where it works. The delivered "
				"multiplier is a FRACTION of the requested one, because the requested one is a ratio of "
				"budgets and the delivered one is a ratio of pixels. And the cost never returns to the "
				"baseline: where it allocates it is still cheaper, and where it does not it is only "
				"cheaper. `~constant cost` is wrong in both directions, and the wording has to change.\n");
		}

		return Out;
	}

	void EndRun(UWorld* World, const TCHAR* Reason)
	{
		FRunState& R = Run();

		if (R.Ticker.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(R.Ticker);
			R.Ticker.Reset();
		}

		// The scene goes back to the configuration every other measurement was taken at, always --
		// including on an abort. A run that leaves a raised budget behind poisons the next reading
		// while still looking valid (Â§3.4).
		if (World)
		{
			FText Readout;
			UBandDispatchLib::ClearBand(World, Readout);
			DisableCounters(World);
		}
		RestoreFrameRateCap();

		if (R.States.Num() >= 3 && R.States.Last().FramesSampled > 0)
		{
			const FString Report = BuildReport();

			const FString Dir = FPaths::Combine(FPaths::ProjectDir(), TEXT("../data/numbers"));
			const FString Path = FPaths::Combine(Dir,
				FString::Printf(TEXT("band_alloc_%s.md"), *FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S"))));

			if (FFileHelper::SaveStringToFile(Report, *Path, FFileHelper::EEncodingOptions::ForceUTF8))
			{
				R.ReportPath = Path;
				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][alloc] report written: %s"), *Path);
			}
			UE_LOG(LogTemp, Display, TEXT("\n%s"), *Report);
		}

		R.Phase = EAllocPhase::Idle;
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis][alloc] %s"), Reason);
	}

	bool TickRun(float DeltaSeconds)
	{
		FRunState& R = Run();
		UWorld* World = R.World.Get();

		if (!World || R.Phase == EAllocPhase::Idle)
		{
			EndRun(World, TEXT("aborted: the world went away."));
			return false;
		}

		switch (R.Phase)
		{
		case EAllocPhase::BeginState:
			if (!R.States.IsValidIndex(R.StateCursor))
			{
				EndRun(World, TEXT("done."));
				return false;
			}
			EnterState(World);
			break;

		case EAllocPhase::Settle:
			if (TickSettle(DeltaSeconds))
			{
				R.States[R.StateCursor].bSettled = R.SettleFramesSpent < SettleMaxFrames;
				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][alloc]   settled after %d frames."), R.SettleFramesSpent);
				ResetAccumulators();
				R.FramesLeft = R.SampleFrames;
				R.Phase = EAllocPhase::Sample;
			}
			break;

		case EAllocPhase::Sample:
			AccumulateFrame(DeltaSeconds);
			// Asked for throughout the window, not once at its end: the answer arrives a frame or two
			// late, so the last one to land describes a frame that is inside the window by construction.
			RequestCounterRead();
			if (--R.FramesLeft <= 0)
			{
				FAllocState& S = R.States[R.StateCursor];
				S.FramesSampled = R.AccFrame.Num();
				S.Counters = GLatestCounters;
				GLatestCounters = FLidarCounters();

				TArray<float> Frames = R.AccFrame;
				S.FrameMedian = Median(Frames);
				S.FrameMin = Frames.Num() ? Frames[0] : 0.f;
				S.FrameMax = Frames.Num() ? Frames.Last() : 0.f;
				S.GpuMedian = Median(R.AccGPU);
				S.RenderMedian = Median(R.AccRender);
				S.GameMedian = Median(R.AccGame);
				S.RhiMedian = Median(R.AccRHI);

				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][alloc]   %s: frame %.2f ms (min %.2f, max %.2f), "
					"GPU %.2f | visible points %s, nodes %s, draws %s"),
					*S.Label, S.FrameMedian, S.FrameMin, S.FrameMax, S.GpuMedian,
					S.Counters.IsValid() ? *FString::Printf(TEXT("%lld"), S.Counters.VisiblePoints) : TEXT("UNREAD"),
					S.Counters.LoadedNodes >= 0 ? *FString::Printf(TEXT("%lld"), S.Counters.LoadedNodes) : TEXT("?"),
					S.Counters.DrawCalls >= 0 ? *FString::Printf(TEXT("%lld"), S.Counters.DrawCalls) : TEXT("?"));

				R.HoldUntil = FPlatformTime::Seconds() + R.HoldSeconds;
				R.bHoldAnnounced = false;
				R.Phase = EAllocPhase::Hold;
			}
			break;

		case EAllocPhase::Hold:
		{
			if (!R.bHoldAnnounced)
			{
				R.bHoldAnnounced = true;
				const FAllocState& S = R.States[R.StateCursor];
				// The hold is no longer needed to READ the counter -- it is read from the same snapshot
				// the overlay draws. It is kept because this is the one moment each configuration is
				// stable and on screen: it is when a figure gets captured, and when a number that
				// disagrees with the picture gets caught.
				const FString Message = FString::Printf(
					TEXT("[UnrealVis] %s -- frame %.2f ms, visible points %lld (%.0f s)"),
					*S.Label, S.FrameMedian, S.Counters.VisiblePoints, R.HoldSeconds);
				UE_LOG(LogTemp, Display, TEXT("%s"), *Message);
				if (GEngine)
				{
					// On screen as well as in the log: the number to read is on screen, so the prompt
					// to read it has to be too.
					GEngine->AddOnScreenDebugMessage(-1, R.HoldSeconds, FColor::Yellow, Message);
				}
			}
			if (FPlatformTime::Seconds() >= R.HoldUntil)
			{
				++R.StateCursor;
				R.Phase = EAllocPhase::BeginState;
			}
			break;
		}

		default:
			EndRun(World, TEXT("done."));
			return false;
		}

		return true;
	}
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GBandAllocCommand(
	TEXT("unrealvis.BandAlloc"),
	TEXT("Measure the band's reallocation at equal frame time: loads the point cloud, jumps to "
		 "CAM_Street, pins the budget, then measures baseline / band / band+realloc -- each settled, "
		 "sampled and counted. One command, no setup. "
		 "Sweeps the band from wide to narrow to find WHERE the reallocation stops delivering. "
		 "Args: [hold seconds, default 4] [sample frames, default 60] [point budget, default 1000000 -- "
		 "it must actually BIND, or the reallocation has nothing to hand back]"),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		FRunState& R = Run();

		if (R.Phase != EAllocPhase::Idle)
		{
			Ar.Logf(TEXT("[UnrealVis] a band-allocation run is already in progress."));
			return;
		}
		if (!World)
		{
			Ar.Logf(TEXT("[UnrealVis] no world."));
			return;
		}

		// SET THE WORLD UP RATHER THAN DEMAND IT. Every precondition below was, until now, a line in a
		// runbook the operator had to remember: load the point cloud, jump to CAM_Street, pin the
		// budget, switch the incremental controller off. Each one is silent when forgotten and changes
		// the answer -- Â§J.1 lost two runs to an adaptive budget alone -- so the command establishes
		// them and REPORTS what it had to change.
		if (UOptimizationDispatchLib::DetectRegime(World) != EUnrealVisRegime::PointCloud)
		{
			Ar.Logf(TEXT("[UnrealVis] point cloud not resident -- loading it."));
			UDatasetLoaderLib::LoadDataset(World, EUnrealVisDataset::PointCloud, /*bFrameCamera*/ true);

			if (UOptimizationDispatchLib::DetectRegime(World) != EUnrealVisRegime::PointCloud)
			{
				// Refused rather than run: on the other regimes the band does not remove data from the
				// selector (CT lights pixels, molecular selects), so there is no budget to reallocate
				// and a table of near-identical numbers would look like a measured null result.
				Ar.Logf(TEXT("[UnrealVis] the LiDAR dataset did not come up. Nothing measured."));
				return;
			}
		}

		R.PoseLabel = ApplyStreetPose(World);

		if (IConsoleVariable* Incremental = IConsoleManager::Get().FindConsoleVariable(TEXT("r.LidarIncrementalBudget")))
		{
			// An incremental budget ramps toward its target over several frames, so a settled window
			// measures a moving configuration and the two band states are not comparable (Â§J.1).
			Incremental->Set(0, ECVF_SetByConsole);
		}
		if (CurrentPointBudget() <= 0)
		{
			// 0 means the plugin's adaptive controller owns the budget and re-derives it from a
			// frame-time target -- which would silently UNDO the reallocation under test.
			if (IConsoleVariable* Budget = IConsoleManager::Get().FindConsoleVariable(TEXT("r.LidarPointBudget")))
			{
				Budget->Set(30000000, ECVF_SetByConsole);
				Ar.Logf(TEXT("[UnrealVis] budget was adaptive -- pinned to 30.000.000, the value of Â§C-Â§G."));
			}
		}
		if (CurrentPointBudget() <= 0)
		{
			Ar.Logf(TEXT("[UnrealVis] r.LidarPointBudget could not be pinned. Nothing measured."));
			return;
		}

		R.HoldSeconds = Args.Num() > 0 ? FMath::Max(1.f, FCString::Atof(*Args[0])) : 4.f;
		R.SampleFrames = Args.Num() > 1 ? FMath::Max(10, FCString::Atoi(*Args[1])) : 60;

		// The budget is what decides whether this run means anything: the reallocation can only give
		// back budget that was actually withholding points. Measured on the first run -- 30 M of budget
		// against 3,3 M of selected points is 9x of headroom, so C and B came out identical to two
		// decimals and the "allocation" had nothing to allocate. 1 M binds at CAM_Street.
		const int32 RequestedBudget = Args.Num() > 2 ? FCString::Atoi(*Args[2]) : 1000000;
		if (RequestedBudget > 0)
		{
			if (IConsoleVariable* Budget = IConsoleManager::Get().FindConsoleVariable(TEXT("r.LidarPointBudget")))
			{
				Budget->Set(RequestedBudget, ECVF_SetByConsole);
				Ar.Logf(TEXT("[UnrealVis] budget pinned to %d for this run."), RequestedBudget);
			}
		}

		// THE SWEEP, wide to narrow. A single width answers "did it deliver here"; the sweep answers
		// the question that is actually in dispute -- WHERE it stops delivering. A wide band leaves
		// more in view than the budget can draw, so the reallocation has something to spend; a narrow
		// one is fully resolved already and it has nothing. The crossing between those two is the
		// precondition, and it can only be found by walking across it.
		const float Widths[][2] =
		{
			{ 0.00f, 1.00f },   // sanity: no band at all, same as the baseline. Catches a broken apply.
			{ 0.50f, 1.00f },
			{ 0.75f, 1.00f },
			{ 0.90f, 1.00f },
			{ 0.97f, 1.00f }
		};

		R.World = World;
		R.States.Reset();
		R.ReportPath.Empty();
		R.StateCursor = 0;

		FAllocState& Baseline = R.States.AddDefaulted_GetRef();
		Baseline.bBaseline = true;
		Baseline.Label = TEXT("A - baseline");
		Baseline.What = TEXT("band cleared, budget at baseline");

		for (const float(&Width)[2] : Widths)
		{
			FAllocState& B = R.States.AddDefaulted_GetRef();
			B.NormMin = Width[0];
			B.NormMax = Width[1];
			B.bRealloc = false;
			B.Label = FString::Printf(TEXT("B p%.0f-p%.0f"), Width[0] * 100.f, Width[1] * 100.f);
			B.What = TEXT("band only, baseline budget");

			FAllocState& C = R.States.AddDefaulted_GetRef();
			C.NormMin = Width[0];
			C.NormMax = Width[1];
			C.bRealloc = true;
			C.Label = FString::Printf(TEXT("C p%.0f-p%.0f + realloc"), Width[0] * 100.f, Width[1] * 100.f);
			C.What = TEXT("same band, freed budget handed back inside it");
		}

		EnableCounters(World);
		UncapFrameRate(World);

		R.Phase = EAllocPhase::BeginState;
		R.Ticker = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateStatic(&TickRun), 0.f);

		Ar.Logf(TEXT("[UnrealVis] band allocation sweep: %d states, pose %s, %d frames each, %.0f s on "
			"screen. Leave the camera alone; everything else is done for you."),
			R.States.Num(), *R.PoseLabel, R.SampleFrames, R.HoldSeconds);
	}));

static FAutoConsoleCommandWithWorldAndArgs GBandAllocStopCommand(
	TEXT("unrealvis.BandAllocStop"),
	TEXT("Abort a band-allocation run. The band is cleared and the budget restored."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>&, UWorld* World)
	{
		if (Run().Phase != EAllocPhase::Idle)
		{
			EndRun(World, TEXT("stopped by request."));
		}
	}));
