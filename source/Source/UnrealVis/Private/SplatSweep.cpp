// UnrealVis -- the splat sweep: which of the two things is making the street view look impressionist.
//
// THE QUESTION IT ANSWERS. At street level the hero point-cloud configuration reads as blobs rather
// than surfaces, and there are exactly two candidate causes with opposite consequences:
//
//   OVER-SPLATTING  the points are there and the sprites are simply too large. Shrink them and the
//                   image sharpens. A rendering setting; fix it and the figure is fine.
//   MISSING DATA    the sensor never sampled those surfaces and GAP FILLING is manufacturing them by
//                   interpolating between the splats that do exist. Shrink them and holes open. Not a
//                   rendering defect at all -- a property of the acquisition (an aerial survey sees
//                   roofs densely and facades at a grazing angle), and one the caption has to state,
//                   because a figure of interpolated surface presented as sampled surface is a claim
//                   the data does not support.
//
// WHY IT IS A COMMAND AND NOT A RUNBOOK. The manual attempt of 31 Jul moved point size, size bias and
// gap filling in the same step (1.5/0.045/1 -> 0.6/0.02/0), so the image got worse and the run could
// not say which of the three did it. That is not carelessness, it is what hand-driving a three-factor
// comparison produces. Here the matrix is declared: bias is PINNED, and each cell differs from its
// neighbour in one factor, so the two comparisons the question needs -- down a column for size, across
// the columns for gap filling -- are read off the contact sheet instead of reconstructed from memory.
//
// WHAT RIDES ALONG. Frame time per cell, because splat size is a fill-rate lever and the hero
// configuration is what every figure is captured under; and the LOD's selected-point count, which is
// expected to be IDENTICAL in every cell -- splat size is shading, not selection. That expectation is
// this run's own camera-moved detector: if the selected count drifts between cells, the pose moved and
// the images are not comparable, which the report says instead of leaving it to be noticed later.

#include "VisualPreset.h"
#include "DatasetLoader.h"

#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "RenderCore.h"
#include "UnrealClient.h"

#include "LidarPointCloudComponent.h"

namespace
{
	/** Run-to-run threshold measured in §C.2: two identical loads differed by 8.4 % of frame time. */
	constexpr float NoiseThresholdPct = 8.4f;

	// Lighter than the A/B runner's settle on purpose, and the report says so: this instrument exists to
	// produce COMPARABLE IMAGES, and the frame column rides along. A definitive frame-time claim about
	// one of these levers is a job for unrealvis.MeasureAB, which measures its baseline twice.
	constexpr int32 SettleHalfWindow = 20;
	constexpr float SettleTolerancePct = 1.5f;
	constexpr int32 SettleConsecutiveAgreements = 2;
	constexpr int32 SettleMaxFrames = 1800;

	/** Frames between requesting a capture and touching the configuration again. A screenshot is
	 *  serviced at the end of a frame, so changing the splats immediately would land in the image. */
	constexpr int32 FramesAfterCapture = 6;

	enum class ESweepPhase : uint8 { Idle, Apply, Settle, Sample, Capture, Finished };

	struct FSweepCell
	{
		FString Label;
		float Size = 1.f;
		float Gap = 0.f;
		bool bDriftControl = false;		// the first cell, repeated last

		float Frame = 0.f, GPU = 0.f, Render = 0.f;
		int32 FramesSampled = 0;
		bool bSettled = false;

		int64 Selected = 0, DrawCalls = 0, EffectiveBudget = 0, LoadedNodes = 0;
		bool bCountersRead = false;

		FString ShotFile;
		FString CommandOutput;
	};

	struct FSweepState
	{
		ESweepPhase Phase = ESweepPhase::Idle;
		TWeakObjectPtr<UWorld> World;
		FTSTicker::FDelegateHandle Ticker;

		FString RunLabel;
		float Bias = 0.045f;
		int32 SampleFrames = 45;

		/**
		 * The pose these images were taken from, recorded whether or not this run set it.
		 *
		 * §C.3 is the reason it is not optional: frustum culling reads 2.96x from street level and 1.00x
		 * from overview -- same data, same lever, opposite verdicts. A contact sheet without its pose is a
		 * set of images that cannot be compared with any other set, including a later re-run of itself.
		 */
		FString PoseName = TEXT("unknown");

		TArray<FSweepCell> Cells;
		int32 Cursor = 0;

		int32 FramesLeft = 0;
		TArray<float> SettleWindow;
		int32 SettleFramesSpent = 0;
		int32 SettleAgreements = 0;
		TArray<float> AccFrame, AccGPU, AccRender;

		/** The configuration that was installed when the sweep started, restored when it ends. */
		float EntrySize = 1.f, EntryBias = 0.035f, EntryGap = 0.f;
		bool bEntryValid = false;

		int32 SavedMaxFPS = -1;
		bool bSavedMaxFPSValid = false;
		bool bWeArmedCounters = false;
	};

	FSweepState& Sweep()
	{
		// Function-local: a file-scope instance is built at static-init, which Live Coding does not re-run.
		static FSweepState S;
		return S;
	}

	float Median(TArray<float>& Values)
	{
		if (Values.Num() == 0) { return 0.f; }
		Values.Sort();
		return Values[Values.Num() / 2];
	}

	/** Filename-safe cell tag: s150_g1. Dots would survive the filesystem but not every tool downstream. */
	FString CellTag(const FSweepCell& Cell)
	{
		// The drift control repeats the first cell's configuration, so it would repeat its filename too and
		// overwrite the image it is supposed to be compared against. Suffixed instead: two images of the
		// same settings taken minutes apart are also the visual half of the drift check.
		return FString::Printf(TEXT("s%03d_g%d%s"), FMath::RoundToInt(Cell.Size * 100.f),
			FMath::RoundToInt(Cell.Gap), Cell.bDriftControl ? TEXT("_repeat") : TEXT(""));
	}

	bool ReadEntryConfiguration(UWorld* World, float& OutSize, float& OutBias, float& OutGap)
	{
		if (!World) { return false; }

		for (TActorIterator<AActor> It(World); It; ++It)
		{
			TArray<ULidarPointCloudComponent*> Components;
			It->GetComponents<ULidarPointCloudComponent>(Components);
			if (Components.Num() > 0)
			{
				OutSize = Components[0]->PointSize;
				OutBias = Components[0]->PointSizeBias;
				OutGap = Components[0]->GapFillingStrength;
				return true;
			}
		}
		return false;
	}

	void BeginSettle()
	{
		FSweepState& S = Sweep();
		S.SettleWindow.Reset();
		S.SettleFramesSpent = 0;
		S.SettleAgreements = 0;
	}

	/** Quiet CONTINUOUSLY, not on average: an average is what a slow monotonic climb can fake. */
	bool TickSettle(float DeltaSeconds)
	{
		FSweepState& S = Sweep();
		S.SettleWindow.Add(DeltaSeconds * 1000.f);
		++S.SettleFramesSpent;

		if (S.SettleFramesSpent >= SettleMaxFrames)
		{
			return true;
		}
		if (S.SettleWindow.Num() < 2 * SettleHalfWindow)
		{
			return false;
		}

		TArray<float> First(S.SettleWindow.GetData(), SettleHalfWindow);
		TArray<float> Second(S.SettleWindow.GetData() + S.SettleWindow.Num() - SettleHalfWindow, SettleHalfWindow);
		const float A = Median(First);
		const float B = Median(Second);

		if (A > KINDA_SMALL_NUMBER && 100.f * FMath::Abs(B - A) / A < SettleTolerancePct)
		{
			if (++S.SettleAgreements >= SettleConsecutiveAgreements) { return true; }
		}
		else
		{
			S.SettleAgreements = 0;
		}

		TArray<float> Recent(S.SettleWindow.GetData() + S.SettleWindow.Num() - SettleHalfWindow, SettleHalfWindow);
		S.SettleWindow = MoveTemp(Recent);
		return false;
	}

	FString ShotDirectory()
	{
		return FPaths::ProjectSavedDir() / TEXT("Screenshots") / TEXT("UnrealVis");
	}

	FString BuildReport()
	{
		FSweepState& S = Sweep();

		FString Out;
		Out += FString::Printf(TEXT("# Splat sweep: %s -- %s\n\n"), *S.RunLabel,
			*FDateTime::Now().ToString(TEXT("%Y-%m-%d %H:%M")));
		Out += FString::Printf(
			TEXT("Point size x gap filling at one fixed pose. **Size bias pinned at %.3f in every cell** ")
			TEXT("-- it is the third factor, and the run of 31 Jul moved all three at once, which is why ")
			TEXT("that run could not attribute the degradation to any of them.\n\n"), S.Bias);
		Out += FString::Printf(TEXT("%d frames sampled per cell after settle; frame cap removed for the ")
			TEXT("duration; the entry configuration (size %.2f / bias %.3f / gap %.2f) is restored at the ")
			TEXT("end.\n\n"), S.SampleFrames, S.EntrySize, S.EntryBias, S.EntryGap);
		Out += FString::Printf(TEXT("**Pose: %s.** These images are comparable with each other and with ")
			TEXT("nothing taken from a different pose (§C.3).\n\n"), *S.PoseName);

		const FSweepCell& Reference = S.Cells[0];

		Out += TEXT("| cell | size | gap fill | frame ms | vs. hero | GPU ms | selected pts | draw calls | settled | image |\n");
		Out += TEXT("| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |\n");
		for (const FSweepCell& Cell : S.Cells)
		{
			const float DeltaPct = (Reference.Frame > KINDA_SMALL_NUMBER)
				? 100.f * (Cell.Frame - Reference.Frame) / Reference.Frame : 0.f;

			Out += FString::Printf(TEXT("| %s%s | %.2f | %.0f | **%.2f** | %+.1f %% | %.2f | %s | %s | %s | `%s` |\n"),
				*Cell.Label, Cell.bDriftControl ? TEXT(" *(repeat)*") : TEXT(""),
				Cell.Size, Cell.Gap, Cell.Frame, DeltaPct, Cell.GPU,
				Cell.bCountersRead ? *FString::Printf(TEXT("%lld"), Cell.Selected) : TEXT("not measured"),
				Cell.bCountersRead ? *FString::Printf(TEXT("%lld"), Cell.DrawCalls) : TEXT("--"),
				Cell.bSettled ? TEXT("yes") : TEXT("**NO**"),
				*Cell.ShotFile);
		}
		Out += TEXT("\n*(ms, medians over the sampled window. Images in Saved/Screenshots/UnrealVis.)*\n\n");

		// DRIFT. The first cell is measured again last. Without it, a frame-time difference between the
		// first and last cell of a sweep is indistinguishable from the scene warming up underneath it.
		const FSweepCell& Repeat = S.Cells.Last();
		if (Repeat.bDriftControl && Reference.Frame > KINDA_SMALL_NUMBER)
		{
			const float DriftPct = 100.f * FMath::Abs(Repeat.Frame - Reference.Frame) / Reference.Frame;
			Out += FString::Printf(TEXT("**Drift.** The first configuration, re-measured at the end: ")
				TEXT("%.2f -> %.2f ms, **%.1f %%**. "), Reference.Frame, Repeat.Frame, DriftPct);
			Out += (DriftPct > NoiseThresholdPct)
				? FString::Printf(TEXT("That is above the %.1f %% run-to-run threshold of §C.2, so the frame ")
					TEXT("column of this sweep separates nothing smaller than the drift itself: treat the ")
					TEXT("timings as indicative and re-measure any cell that matters with ")
					TEXT("`unrealvis.MeasureAB`.\n\n"), NoiseThresholdPct)
				: FString::Printf(TEXT("Below the %.1f %% threshold, so the frame column is usable at that ")
					TEXT("resolution.\n\n"), NoiseThresholdPct);
		}

		// CAMERA CHECK. Splat size is a shading lever: it changes how each selected point is drawn, not
		// which points get selected. So the selected count is a constant of this sweep BY CONSTRUCTION,
		// and any variation in it is the pose having moved -- which would make the images incomparable
		// while every other column still looked perfectly reasonable.
		bool bAnyCounters = false;
		int64 MinSelected = MAX_int64, MaxSelected = 0;
		for (const FSweepCell& Cell : S.Cells)
		{
			if (Cell.bCountersRead)
			{
				bAnyCounters = true;
				MinSelected = FMath::Min(MinSelected, Cell.Selected);
				MaxSelected = FMath::Max(MaxSelected, Cell.Selected);
			}
		}
		if (bAnyCounters && MaxSelected > 0)
		{
			const float SpreadPct = 100.f * (float)(MaxSelected - MinSelected) / (float)MaxSelected;
			Out += (SpreadPct > 0.5f)
				? FString::Printf(TEXT("> ⚠️ **The pose moved.** The LOD selected between %lld and %lld ")
					TEXT("points across the cells (%.1f %% spread), and splat size cannot change that -- it ")
					TEXT("is shading, not selection. The camera was not still, so these images are of ")
					TEXT("different views and must not be compared. Re-run without touching the camera.\n\n"),
					MinSelected, MaxSelected, SpreadPct)
				: FString::Printf(TEXT("**Pose held.** The LOD selected %lld points in every cell, as it must ")
					TEXT("when only shading changes -- so the images differ in the splats and in nothing ")
					TEXT("else, and any frame-time difference between them is fill rate, not geometry.\n\n"),
					MaxSelected);
		}
		else
		{
			Out += TEXT("Selected-point counts were not measured (the plugin's stat counters were not ")
				   TEXT("armed), so this run carries no check that the camera stayed still.\n\n");
		}

		Out += TEXT("## How to read the images\n\n");
		Out += TEXT("Each cell differs from its neighbour in ONE factor.\n\n");
		Out += TEXT("- **Down a gap column** (same gap filling, decreasing size): what point size alone does.\n");
		Out += TEXT("- **Across the two gap columns at the same size**: what gap filling alone does. ")
			   TEXT("This is the comparison the question turns on:\n\n");
		Out += TEXT("| what the gap 1 -> gap 0 pair shows | what it means |\n");
		Out += TEXT("| --- | --- |\n");
		Out += TEXT("| surface stays closed | the points are there. The sprites were merely covering, and ")
			   TEXT("the fix is a rendering setting. |\n");
		Out += TEXT("| holes open | gap filling was **manufacturing** that surface by interpolating between ")
			   TEXT("splats. At street level the hero configuration then shows interpolated surface, not ")
			   TEXT("sampled surface -- which is a property of an aerial acquisition seeing facades at a ")
			   TEXT("grazing angle, and belongs in the caption and in the limitations, not in a bug list. |\n");
		Out += TEXT("\nThe images are the evidence for whichever row applies; this file only says which two ")
			   TEXT("to hold side by side.\n");

		return Out;
	}

	void EndSweep(const TCHAR* Reason)
	{
		FSweepState& S = Sweep();
		UWorld* World = S.World.Get();

		if (S.Ticker.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(S.Ticker);
			S.Ticker.Reset();
		}

		if (S.bSavedMaxFPSValid)
		{
			if (IConsoleVariable* MaxFPS = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
			{
				MaxFPS->Set(S.SavedMaxFPS, ECVF_SetByConsole);
			}
			S.bSavedMaxFPSValid = false;
		}

		// Restore the configuration the operator was in. A sweep that leaves the scene on its last cell
		// is a sweep that silently redefines what "the current look" is.
		if (S.bEntryValid && World && GEngine)
		{
			GEngine->Exec(World, *FString::Printf(TEXT("unrealvis.LidarPointSize %.4f %.4f %.4f"),
				S.EntrySize, S.EntryBias, S.EntryGap));
		}

		if (S.bWeArmedCounters)
		{
			UVisualPresetLib::DisarmLidarCounters(World);
			S.bWeArmedCounters = false;
		}

		if (S.Cells.Num() > 0 && S.Cells[0].FramesSampled > 0)
		{
			const FString Report = BuildReport();
			const FString Dir = FPaths::Combine(FPaths::ProjectDir(), TEXT("../data/numbers"));
			const FString Path = FPaths::Combine(Dir, FString::Printf(TEXT("splat_%s_%s.md"),
				*S.RunLabel, *FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S"))));

			if (FFileHelper::SaveStringToFile(Report, *Path, FFileHelper::EEncodingOptions::ForceUTF8))
			{
				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][splat] report written: %s"), *Path);
			}
			UE_LOG(LogTemp, Display, TEXT("\n%s"), *Report);
		}

		S.Phase = ESweepPhase::Idle;
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis][splat] %s"), Reason);
	}

	bool TickSweep(float DeltaSeconds)
	{
		FSweepState& S = Sweep();
		UWorld* World = S.World.Get();

		if (!World || S.Phase == ESweepPhase::Idle)
		{
			EndSweep(TEXT("aborted: the world went away."));
			return false;
		}

		switch (S.Phase)
		{
		case ESweepPhase::Apply:
		{
			if (!S.Cells.IsValidIndex(S.Cursor))
			{
				EndSweep(TEXT("done."));
				return false;
			}

			FSweepCell& Cell = S.Cells[S.Cursor];
			const FString Command = FString::Printf(TEXT("unrealvis.LidarPointSize %.4f %.4f %.4f"),
				Cell.Size, S.Bias, Cell.Gap);

			if (GEngine)
			{
				// Captured, not assumed: an argument the command rejects still returns success from Exec,
				// and a cell whose treatment never arrived must not look like a cell that had no effect.
				FStringOutputDevice Captured;
				GEngine->Exec(World, *Command, Captured);
				Cell.CommandOutput = Captured.TrimStartAndEnd();
			}

			UE_LOG(LogTemp, Display, TEXT("[UnrealVis][splat] cell %d/%d %s: size %.2f gap %.0f"),
				S.Cursor + 1, S.Cells.Num(), *Cell.Label, Cell.Size, Cell.Gap);

			BeginSettle();
			S.Phase = ESweepPhase::Settle;
			break;
		}

		case ESweepPhase::Settle:
			if (TickSettle(DeltaSeconds))
			{
				S.Cells[S.Cursor].bSettled = S.SettleFramesSpent < SettleMaxFrames;
				S.AccFrame.Reset(); S.AccGPU.Reset(); S.AccRender.Reset();
				S.FramesLeft = S.SampleFrames;
				S.Phase = ESweepPhase::Sample;
			}
			break;

		case ESweepPhase::Sample:
			S.AccFrame.Add(DeltaSeconds * 1000.f);
			S.AccGPU.Add(FPlatformTime::ToMilliseconds(GGPUFrameTime));
			S.AccRender.Add(FPlatformTime::ToMilliseconds(GRenderThreadTime));

			if (--S.FramesLeft <= 0)
			{
				FSweepCell& Cell = S.Cells[S.Cursor];
				Cell.FramesSampled = S.AccFrame.Num();
				Cell.Frame = Median(S.AccFrame);
				Cell.GPU = Median(S.AccGPU);
				Cell.Render = Median(S.AccRender);

				Cell.bCountersRead = UVisualPresetLib::GetLidarSelection(World,
					Cell.Selected, Cell.EffectiveBudget, Cell.DrawCalls, Cell.LoadedNodes);

				// The capture is the deliverable. bShowUI false keeps the stat overlay out of it, which
				// is what lets this run arm the counters and still produce figure-grade images.
				const FString File = FString::Printf(TEXT("splat_%s_%s.png"), *S.RunLabel, *CellTag(Cell));
				Cell.ShotFile = File;
				FScreenshotRequest::RequestScreenshot(
					FPaths::ConvertRelativePathToFull(ShotDirectory() / File),
					/*bShowUI=*/false, /*bAddFilenameSuffix=*/false);

				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][splat]   frame %.2f ms, GPU %.2f ms -> %s"),
					Cell.Frame, Cell.GPU, *File);

				S.FramesLeft = FramesAfterCapture;
				S.Phase = ESweepPhase::Capture;
			}
			break;

		case ESweepPhase::Capture:
			// Nothing is touched while the capture is serviced; changing the splats now would land in it.
			if (--S.FramesLeft <= 0)
			{
				++S.Cursor;
				S.Phase = ESweepPhase::Apply;
			}
			break;

		default:
			EndSweep(TEXT("done."));
			return false;
		}

		return true;
	}
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GSplatSweepCommand(
	TEXT("unrealvis.SplatSweep"),
	TEXT("Point size x gap filling at one pose, one image and one frame time per cell, with the size bias "
		 "pinned so the three factors stop being confounded. "
		 "Usage: unrealvis.SplatSweep <label> [camera, e.g. CAM_Street] [frames per cell, default 45] "
		 "[bias, default 0.045] -- numbers and the camera name are told apart by shape, so the order of "
		 "the optional arguments does not matter. Without a camera it sweeps where the view already is, "
		 "and records which pose that was. Leave the camera alone until it reports done."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		FSweepState& S = Sweep();

		if (S.Phase != ESweepPhase::Idle)
		{
			Ar.Logf(TEXT("[UnrealVis] a splat sweep is already running (unrealvis.SplatSweepStop aborts it)."));
			return;
		}
		if (!World)
		{
			Ar.Logf(TEXT("[UnrealVis] no world."));
			return;
		}

		// Numbers are frames and bias; a token that names a camera is a pose to jump to. Parsed by shape
		// rather than by position so the pose can be added to a command line that already works.
		S.RunLabel = Args.Num() > 0 ? Args[0] : TEXT("street");
		S.SampleFrames = 45;
		S.Bias = 0.045f;
		FString RequestedCamera;
		int32 NumbersSeen = 0;
		for (int32 Index = 1; Index < Args.Num(); ++Index)
		{
			if (Args[Index].IsNumeric())
			{
				if (NumbersSeen++ == 0)
				{
					S.SampleFrames = FMath::Max(5, FCString::Atoi(*Args[Index]));
				}
				else
				{
					S.Bias = FCString::Atof(*Args[Index]);
				}
			}
			else
			{
				RequestedCamera = Args[Index];
			}
		}
		S.World = World;
		S.Cursor = 0;
		S.Cells.Reset();

		S.bEntryValid = ReadEntryConfiguration(World, S.EntrySize, S.EntryBias, S.EntryGap);
		if (!S.bEntryValid)
		{
			Ar.Logf(TEXT("[UnrealVis] no LiDAR component in this world -- nothing to sweep."));
			return;
		}

		// THE MATRIX. Hero size first (it is the configuration under suspicion), then down in steps that
		// straddle it, each at gap filling on and off. Eight cells, one factor apart, plus the first
		// repeated at the end as the drift control.
		const float Sizes[] = { 1.5f, 1.0f, 0.6f, 0.3f };
		const float Gaps[] = { 1.f, 0.f };
		for (float Size : Sizes)
		{
			for (float Gap : Gaps)
			{
				FSweepCell& Cell = S.Cells.AddDefaulted_GetRef();
				Cell.Size = Size;
				Cell.Gap = Gap;
				Cell.Label = FString::Printf(TEXT("size %.1f, gap %s"), Size, Gap > 0.f ? TEXT("on") : TEXT("off"));
			}
		}
		FSweepCell Repeat = S.Cells[0];
		Repeat.bDriftControl = true;
		S.Cells.Add(Repeat);

		// POSE. Jumping is opt-in: a sweep from the aerial framing is a legitimate run, and a command that
		// silently teleported the operator to street level would make that one impossible. Recording the
		// pose is NOT opt-in -- it happens either way, because it is what makes the contact sheet mean
		// something a week from now.
		if (!RequestedCamera.IsEmpty() && !UDatasetLoaderLib::JumpToCamera(World, FName(*RequestedCamera)))
		{
			// Refused rather than measured from wherever the camera happened to be: an operator who asked
			// for a pose and did not get it would otherwise receive a full report of the wrong view.
			Ar.Logf(TEXT("[UnrealVis] camera '%s' not found -- nothing swept. ")
				TEXT("`unrealvis.Camera %s` lists the candidates in this world."),
				*RequestedCamera, *RequestedCamera);
			return;
		}

		S.PoseName = TEXT("unknown");
		if (const APlayerController* Controller = World->GetFirstPlayerController())
		{
			if (const AActor* ViewTarget = Controller->GetViewTarget())
			{
				S.PoseName = ViewTarget->GetName();
			}
		}

		// The counters are what tell this run whether the camera stayed still. Armed here and switched
		// off at the end -- but only if it was this run that armed them.
		S.bWeArmedCounters = UVisualPresetLib::ArmLidarCounters(World);

		if (IConsoleVariable* MaxFPS = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
		{
			S.SavedMaxFPS = MaxFPS->GetInt();
			S.bSavedMaxFPSValid = true;
			MaxFPS->Set(0, ECVF_SetByConsole);
		}
		if (GEngine) { GEngine->Exec(World, TEXT("r.VSync 0")); }

		S.Phase = ESweepPhase::Apply;
		S.Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&TickSweep), 0.f);

		Ar.Logf(TEXT("[UnrealVis] splat sweep '%s' from pose '%s': %d cells x %d frames, bias pinned at ")
			TEXT("%.3f. LEAVE THE CAMERA ALONE -- the images are only comparable if the pose does not move."),
			*S.RunLabel, *S.PoseName, S.Cells.Num(), S.SampleFrames, S.Bias);
	}));

static FAutoConsoleCommandWithWorldAndArgs GSplatSweepStopCommand(
	TEXT("unrealvis.SplatSweepStop"),
	TEXT("Abort a running splat sweep. The entry configuration and the frame cap are restored; whatever "
		 "completed is written out."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>&, UWorld*)
	{
		if (Sweep().Phase != ESweepPhase::Idle) { EndSweep(TEXT("stopped by request.")); }
	}));
