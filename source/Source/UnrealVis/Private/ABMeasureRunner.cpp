// UnrealVis -- the last two measurements are the same measurement, so they get one tool.
//
// WHY THIS EXISTS. Two entries of Checklist Blocco 2 are still open and neither is a card, so the
// ablation runner cannot reach them:
//
//   §8  the CT clip plane. `sec:defectcase` says its cost is "within the noise" AND DOES NOT GIVE THE
//       NUMBER. Either the sentence gets one or it comes out.
//   §9  the `hero` preset. Every figure in the paper is captured under it; if it costs more than the
//       8.4 % noise floor, then the figures and the measurements are two different configurations and
//       saying so is not optional.
//
// Both are a plain A/B between two console commands, and both were about to be done by hand -- which
// is where the traps of §J.1 live: a frame cap that hides a doubling, a reading taken while the scene
// is still rebuilding, a single sample that cannot be told from noise. So instead of two more manual
// runbooks there is one command that takes the two console commands and measures them.
//
// WHAT IT DOES THAT A STOPWATCH DOES NOT:
//   - Removes the frame cap for the duration and puts it back. A capped run cannot measure.
//   - Waits until the scene is QUIET before sampling -- two consecutive half-windows within 1.5 %,
//     three times running -- rather than counting frames after the toggle (§F.5a).
//   - Measures A, then B, then A AGAIN. The drift between the two A windows is reported, and a result
//     whose drift is comparable to its own effect is flagged rather than published: on the point cloud
//     a one-sided baseline printed a real gain as a +22.4 % regression (§J.1).
//   - Compares the delta against the 8.4 % run-to-run threshold of §C.2 and says which side it fell on,
//     because "within the noise" is a claim that needs a number behind it.
//
// It is deliberately generic. It knows nothing about clip planes or presets -- it takes two commands
// and reports what changed between them, which is the only thing an A/B can honestly do.

#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "RenderCore.h"

#include "MeasurementProtocol.h"

namespace
{
	// The settle parameters and the noise threshold live in MeasurementProtocol.h, shared with the
	// ablation runner: both write rows of Data_Numbers, and two copies of a tolerance is two runners
	// that can drift apart without anyone noticing.
	using namespace UnrealVisMeasure;

	enum class EABPhase : uint8 { Idle, BeginState, Settle, Sample, Finished };

	struct FABWindow
	{
		FString Label;
		FString Command;
		float Frame = 0.f, FrameMin = 0.f, FrameMax = 0.f;
		float GPU = 0.f, Render = 0.f, Game = 0.f, RHI = 0.f;
		int32 FramesSampled = 0;
		bool bSettled = false;

		/**
		 * What the command printed when it ran. Reported, and it is not a nicety.
		 *
		 * Measured on the first real use, 31 Jul: a run measuring the `hero` preset actually executed
		 * `unrealvis.Preset her` -- one character short. The command exists, so Exec succeeded; the
		 * ARGUMENT was rejected, silently as far as this runner could see, and the two windows sampled
		 * the same configuration. The report said "-0.3 %, inside the noise floor", which is true and
		 * describes nothing.
		 *
		 * A measurement whose treatment never arrived must not be distinguishable from one that did
		 * only by remembering what was typed. Capturing the output puts the evidence in the report.
		 */
		FString CommandOutput;
	};

	/**
	 * One reading of whatever the OPERATOR installed, kept for the session.
	 *
	 * A/B exists because a command can drive both sides. The panel cannot: a card is clicked by a hand,
	 * and no runner can put a hand between two windows. So the panel-driven cell is measured as a
	 * SEQUENCE of single readings, and what makes the sequence a measurement rather than a pair of
	 * anecdotes is that each reading carries the configuration the engine actually held while it was
	 * taken -- which is also the only way to catch the failure this whole family of bugs is made of:
	 * a treatment that was declared and never arrived (§A9, §A12).
	 */
	struct FHereReading
	{
		FString State;			// what the operator says they set, e.g. "off" / "on"
		FString Installed;		// the '-- installed --' half of unrealvis.OptStatus, one line
		float Frame = 0.f, FrameMin = 0.f, FrameMax = 0.f;
		float GPU = 0.f, Render = 0.f, Game = 0.f, RHI = 0.f;
		int32 FramesSampled = 0;
		bool bSettled = false;
	};

	/** Session-scoped: a panel cell is clicked, read, clicked back and read again, all in one sitting. */
	TMap<FString, TArray<FHereReading>>& HereLog()
	{
		static TMap<FString, TArray<FHereReading>> Log;
		return Log;
	}

	struct FABState
	{
		EABPhase Phase = EABPhase::Idle;
		TWeakObjectPtr<UWorld> World;
		FTSTicker::FDelegateHandle Ticker;

		FString RunLabel;
		int32 SampleFrames = 60;

		/** Set by unrealvis.MeasureHere: one window, no command executed, the operator's state recorded. */
		bool bHereMode = false;
		FString HereState;

		/** A, B, A again. The third window is what makes the first two comparable. */
		TArray<FABWindow> Windows;
		int32 Cursor = 0;

		int32 FramesLeft = 0;
		TArray<float> SettleWindow;
		int32 SettleFramesSpent = 0;
		int32 SettleAgreements = 0;
		TArray<float> AccFrame, AccGame, AccRender, AccRHI, AccGPU;

		int32 SavedMaxFPS = -1;
		bool bSavedMaxFPSValid = false;
	};

	FABState& Run()
	{
		// Function-local: a file-scope instance is built at static-init, which Live Coding does not
		// re-run. Trap already registered for the lighting rig tables.
		static FABState S;
		return S;
	}

	float Median(TArray<float>& Values)
	{
		if (Values.Num() == 0) { return 0.f; }
		Values.Sort();
		return Values[Values.Num() / 2];
	}

	void UncapABFrameRate(UWorld* World)
	{
		FABState& S = Run();
		if (IConsoleVariable* MaxFPS = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
		{
			S.SavedMaxFPS = MaxFPS->GetInt();
			S.bSavedMaxFPSValid = true;
			MaxFPS->Set(0, ECVF_SetByConsole);
		}
		if (World && GEngine) { GEngine->Exec(World, TEXT("r.VSync 0")); }
	}

	void RestoreABFrameRateCap()
	{
		FABState& S = Run();
		if (S.bSavedMaxFPSValid)
		{
			if (IConsoleVariable* MaxFPS = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
			{
				MaxFPS->Set(S.SavedMaxFPS, ECVF_SetByConsole);
			}
			S.bSavedMaxFPSValid = false;
		}
	}

	void BeginABSettle()
	{
		FABState& S = Run();
		S.SettleWindow.Reset();
		S.SettleFramesSpent = 0;
		S.SettleAgreements = 0;
	}

	/** Quiet CONTINUOUSLY, not on average: an average is what a slow monotonic climb can fake. */
	bool TickABSettle(float DeltaSeconds)
	{
		FABState& S = Run();
		S.SettleWindow.Add(DeltaSeconds * 1000.f);
		++S.SettleFramesSpent;

		if (S.SettleFramesSpent >= SettleMaxFrames)
		{
			UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][ab]   never settled in %d frames -- sampling anyway. "
				"PROVISIONAL."), SettleMaxFrames);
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

	FString BuildReport()
	{
		FABState& S = Run();
		const FABWindow& A1 = S.Windows[0];
		const FABWindow& B = S.Windows[1];
		const FABWindow& A2 = S.Windows[2];

		// The two A windows are averaged, which cancels a LINEAR drift exactly. What is left is the
		// disagreement between them, and it travels with the result.
		const float ABase = 0.5f * (A1.Frame + A2.Frame);
		const float DriftPct = (ABase > KINDA_SMALL_NUMBER)
			? 100.f * FMath::Abs(A2.Frame - A1.Frame) / ABase : 0.f;
		const float DeltaPct = (ABase > KINDA_SMALL_NUMBER)
			? 100.f * (B.Frame - ABase) / ABase : 0.f;
		const float Ratio = (B.Frame > KINDA_SMALL_NUMBER) ? ABase / B.Frame : 0.f;

		FString Out;
		Out += FString::Printf(TEXT("# A/B: %s -- %s\n\n"), *S.RunLabel,
			*FDateTime::Now().ToString(TEXT("%Y-%m-%d %H:%M")));
		Out += FString::Printf(TEXT("%d frames per window, settle-until-stable, frame cap removed, "
			"baseline measured before AND after.\n\n"), S.SampleFrames);

		Out += TEXT("| Window | Command | Frame | min | max | GPU | Render | Game | RHI | settled |\n");
		Out += TEXT("| --- | --- | --- | --- | --- | --- | --- | --- | --- |\n");
		for (const FABWindow& W : S.Windows)
		{
			Out += FString::Printf(TEXT("| %s | `%s` | **%.2f** | %.2f | %.2f | %.2f | %.2f | %.2f | %.2f | %s |\n"),
				*W.Label, *W.Command, W.Frame, W.FrameMin, W.FrameMax,
				W.GPU, W.Render, W.Game, W.RHI, W.bSettled ? TEXT("yes") : TEXT("**NO**"));
		}
		Out += TEXT("\n*(ms, medians over the sampled window.)*\n\n");

		// What each command SAID, so a null result can be told from a command that never landed.
		Out += TEXT("**What the commands reported**\n\n");
		for (const FABWindow& W : S.Windows)
		{
			Out += FString::Printf(TEXT("- `%s` -> %s\n"), *W.Command,
				W.CommandOutput.IsEmpty() ? TEXT("*(silent)*") : *W.CommandOutput.Replace(TEXT("\n"), TEXT(" / ")));
		}
		Out += TEXT("\n");

		Out += FString::Printf(
			TEXT("**Result.** %.2f -> %.2f ms, **%+.1f %%** (%.2fx). Baseline drift between the two A "
				 "windows: **%.1f %%**.\n\n"),
			ABase, B.Frame, DeltaPct, Ratio, DriftPct);

		// The two conditions are separate on purpose. An effect inside the noise floor has not been
		// shown to exist; an effect smaller than the drift of its own baseline has not been shown to
		// belong to the thing under test. Only the second is a reason to re-run.
		if (DriftPct > NoiseThresholdPct && DriftPct > FMath::Abs(DeltaPct))
		{
			Out += FString::Printf(
				TEXT("> ⚠️ **The scene drifted more than the effect.** The baseline moved %.1f %% between "
					 "its two windows, against an effect of %.1f %%, so this pair does not yet separate "
					 "the change under test from the scene changing under it. Re-run once the scene has "
					 "been resident longer (§J.5).\n"), DriftPct, FMath::Abs(DeltaPct));
			return Out;
		}

		if (FMath::Abs(DeltaPct) < NoiseThresholdPct)
		{
			Out += FString::Printf(
				TEXT("**Inside the %.1f %% run-to-run threshold of §C.2**, so this configuration costs "
					 "nothing that this method can resolve. That is a usable result and it is what "
					 "licenses reporting the two configurations as interchangeable -- but write the "
					 "number, not the adjective: the sentence is \"%+.1f %%, below a %.1f %% floor\", "
					 "never \"negligible\".\n"), NoiseThresholdPct, DeltaPct, NoiseThresholdPct);
		}
		else
		{
			Out += FString::Printf(
				TEXT("**Outside the %.1f %% threshold: this is a real cost.** Any figure captured under "
					 "the second configuration is %+.1f %% away from the configuration the measurements "
					 "were taken in, and the caption has to say which one it is.\n"),
				NoiseThresholdPct, DeltaPct);
		}

		return Out;
	}

	/**
	 * The '-- installed --' half of unrealvis.OptStatus, flattened to one line.
	 *
	 * The declared half is deliberately dropped here. A panel-driven cell is being checked against what
	 * the RENDERER holds, and the declaration is the thing under test: keying a reading on it would let
	 * a click that never reached the dispatcher group itself apart from its own baseline and look like
	 * a treatment.
	 */
	FString InstalledLevers(const FString& StatusText)
	{
		FString Tail = StatusText;
		const int32 Marker = StatusText.Find(TEXT("-- installed --"));
		if (Marker != INDEX_NONE)
		{
			Tail = StatusText.RightChop(Marker + 15);
		}

		TArray<FString> Lines;
		Tail.ParseIntoArrayLines(Lines);
		TArray<FString> Kept;
		for (FString Line : Lines)
		{
			Line.TrimStartAndEndInline();
			while (Line.ReplaceInline(TEXT("  "), TEXT(" ")) > 0) {}
			if (!Line.IsEmpty()) { Kept.Add(Line); }
		}
		return Kept.Num() ? FString::Join(Kept, TEXT(" | ")) : TEXT("(unrealvis.OptStatus said nothing)");
	}

	/** Levers of B that hold a different value than in A, as a compact list. Empty = same configuration. */
	FString LeverDiff(const FString& A, const FString& B)
	{
		TArray<FString> APieces, BPieces;
		A.ParseIntoArray(APieces, TEXT(" | "));
		B.ParseIntoArray(BPieces, TEXT(" | "));

		TArray<FString> Diff;
		for (const FString& Piece : BPieces)
		{
			if (!APieces.Contains(Piece)) { Diff.Add(Piece); }
		}
		return Diff.Num() ? FString::Join(Diff, TEXT(", ")) : FString();
	}

	FString BuildHereReport(const FString& Label)
	{
		const TArray<FHereReading>& Readings = HereLog().FindChecked(Label);

		FString Out;
		Out += FString::Printf(TEXT("# Panel-driven cell: %s -- %s\n\n"), *Label,
			*FDateTime::Now().ToString(TEXT("%Y-%m-%d %H:%M")));
		Out += TEXT("`unrealvis.MeasureHere` executes **nothing**. It measures the configuration the ")
			   TEXT("OPERATOR installed -- from the panel -- under the same rules as an A/B: frame cap ")
			   TEXT("removed, settle until two half-windows agree within 1.5 % three times running, then ")
			   TEXT("a median over the sampled window. Each row carries what the engine actually held ")
			   TEXT("while it was read, so a click that never reached the dispatcher is visible instead ")
			   TEXT("of being reported as a null effect.\n\n");

		Out += TEXT("| # | state | frame ms | min | max | GPU | settled | levers that differ from #1 |\n");
		Out += TEXT("| --- | --- | --- | --- | --- | --- | --- | --- |\n");
		for (int32 i = 0; i < Readings.Num(); ++i)
		{
			const FHereReading& R = Readings[i];
			const FString Diff = (i == 0) ? FString() : LeverDiff(Readings[0].Installed, R.Installed);
			Out += FString::Printf(TEXT("| %d | **%s** | **%.2f** | %.2f | %.2f | %.2f | %s | %s |\n"),
				i + 1, *R.State, R.Frame, R.FrameMin, R.FrameMax, R.GPU,
				R.bSettled ? TEXT("yes") : TEXT("**NO**"),
				(i == 0) ? TEXT("*(reference)*") : (Diff.IsEmpty() ? TEXT("**none**") : *Diff));
		}
		Out += FString::Printf(TEXT("\n*(ms, medians over %d frames per reading.)*\n\n"), Readings[0].FramesSampled);

		// THE CHECK THAT COMES BEFORE THE NUMBER. Two readings the operator called different states, and
		// the engine held the same levers in both: that is not a null result, it is a treatment that
		// never arrived. It has happened twice already on this project (the gap filling of §M.4, the
		// exposure knobs of §N.12) and both times it cost a run and a retracted claim.
		TSet<FString> States;
		bool bStatesCollide = false;
		bool bRepeatMoved = false;
		for (int32 i = 0; i < Readings.Num(); ++i)
		{
			States.Add(Readings[i].State);
			for (int32 j = i + 1; j < Readings.Num(); ++j)
			{
				const bool bSameState = Readings[i].State.Equals(Readings[j].State, ESearchCase::IgnoreCase);
				const bool bSameLevers = Readings[i].Installed.Equals(Readings[j].Installed);
				if (!bSameState && bSameLevers) { bStatesCollide = true; }
				if (bSameState && !bSameLevers) { bRepeatMoved = true; }
			}
		}

		if (bStatesCollide)
		{
			Out += TEXT("> 🔴 **Two readings called different states hold the SAME levers.** The click did ")
				   TEXT("not reach the dispatcher, or the card writes a lever this status does not list. ")
				   TEXT("Whatever the frame times say, they are two readings of one configuration -- a ")
				   TEXT("missing treatment, not a null effect. `unrealvis.OptApply <index> 1` on the same ")
				   TEXT("card separates the two halves: if it moves the levers, the C++ is exonerated and ")
				   TEXT("the fault is in the graph.\n\n");
		}
		if (bRepeatMoved)
		{
			Out += TEXT("> ⚠️ **A repeat of the same state holds different levers than its first reading.** ")
				   TEXT("Something moved between them that the operator did not intend; the pair is not a ")
				   TEXT("drift control.\n\n");
		}

		// Exactly two states is the shape of a cell: baseline and treatment, with any repeats folded in.
		if (States.Num() == 2)
		{
			TArray<FString> Names = States.Array();
			auto MeanOf = [&Readings](const FString& State, int32& OutCount, float& OutSpreadPct)
			{
				float Sum = 0.f, Lo = TNumericLimits<float>::Max(), Hi = 0.f;
				OutCount = 0;
				for (const FHereReading& R : Readings)
				{
					if (!R.State.Equals(State, ESearchCase::IgnoreCase)) { continue; }
					Sum += R.Frame; ++OutCount;
					Lo = FMath::Min(Lo, R.Frame); Hi = FMath::Max(Hi, R.Frame);
				}
				const float Mean = OutCount ? Sum / OutCount : 0.f;
				OutSpreadPct = (OutCount > 1 && Mean > KINDA_SMALL_NUMBER) ? 100.f * (Hi - Lo) / Mean : 0.f;
				return Mean;
			};

			int32 CountA = 0, CountB = 0;
			float SpreadA = 0.f, SpreadB = 0.f;
			// The state read FIRST is the baseline: a cell starts from what the panel was already in.
			const FString& FirstState = Readings[0].State;
			const FString& OtherState = Names[0].Equals(FirstState, ESearchCase::IgnoreCase) ? Names[1] : Names[0];
			const float MeanA = MeanOf(FirstState, CountA, SpreadA);
			const float MeanB = MeanOf(OtherState, CountB, SpreadB);

			const float DeltaPct = (MeanA > KINDA_SMALL_NUMBER) ? 100.f * (MeanB - MeanA) / MeanA : 0.f;
			const float Ratio = (MeanB > KINDA_SMALL_NUMBER) ? MeanA / MeanB : 0.f;
			const float Drift = FMath::Max(SpreadA, SpreadB);

			Out += FString::Printf(TEXT("**Result.** `%s` %.2f ms (n=%d) -> `%s` %.2f ms (n=%d): ")
				TEXT("**%+.1f %%, %.2fx**.%s\n\n"),
				*FirstState, MeanA, CountA, *OtherState, MeanB, CountB, DeltaPct, Ratio,
				Drift > KINDA_SMALL_NUMBER
					? *FString::Printf(TEXT(" Repeats of one state spread **%.1f %%**, which is this "
						"session's floor for the pair."), Drift)
					: TEXT(" ⚠️ No state was read twice, so this pair carries no drift control -- read the "
						   "first state once more."));

			if (FMath::Abs(DeltaPct) < NoiseThresholdPct)
			{
				Out += FString::Printf(TEXT("Inside the %.1f %% run-to-run threshold of §C.2: the two ")
					TEXT("configurations are interchangeable as far as this method resolves. Write the ")
					TEXT("number, not the adjective.\n"), NoiseThresholdPct);
			}
			else
			{
				Out += FString::Printf(TEXT("Outside the %.1f %% threshold: a real effect, driven from the ")
					TEXT("panel. Compare it against the console value of the same cell -- agreement within ")
					TEXT("the threshold is what closes the coherence objection between the system as ")
					TEXT("described and the numbers as reported.\n"), NoiseThresholdPct);
			}
		}
		else if (States.Num() == 1)
		{
			Out += TEXT("Only one state read so far. Set the other one in the panel and run ")
				   TEXT("`unrealvis.MeasureHere` again with the same label.\n");
		}

		return Out;
	}

	void EndABRun(UWorld* World, const TCHAR* Reason)
	{
		FABState& S = Run();

		if (S.Ticker.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(S.Ticker);
			S.Ticker.Reset();
		}
		RestoreABFrameRateCap();

		if (S.bHereMode && S.Windows.Num() == 1 && S.Windows[0].FramesSampled > 0)
		{
			const FABWindow& W = S.Windows[0];
			FHereReading& R = HereLog().FindOrAdd(S.RunLabel).AddDefaulted_GetRef();
			R.State = S.HereState;
			R.Installed = InstalledLevers(W.CommandOutput);
			R.Frame = W.Frame; R.FrameMin = W.FrameMin; R.FrameMax = W.FrameMax;
			R.GPU = W.GPU; R.Render = W.Render; R.Game = W.Game; R.RHI = W.RHI;
			R.FramesSampled = W.FramesSampled;
			R.bSettled = W.bSettled;

			const FString Report = BuildHereReport(S.RunLabel);
			const FString Dir = FPaths::Combine(FPaths::ProjectDir(), TEXT("../data/numbers"));
			const FString Path = FPaths::Combine(Dir, FString::Printf(TEXT("panel_%s.md"), *S.RunLabel));
			if (FFileHelper::SaveStringToFile(Report, *Path, FFileHelper::EEncodingOptions::ForceUTF8))
			{
				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][here] report written: %s"), *Path);
			}
			UE_LOG(LogTemp, Display, TEXT("\n%s"), *Report);

			S.bHereMode = false;
			S.Phase = EABPhase::Idle;
			UE_LOG(LogTemp, Display, TEXT("[UnrealVis][here] %s"), Reason);
			return;
		}

		if (S.Windows.Num() == 3 && S.Windows[2].FramesSampled > 0)
		{
			const FString Report = BuildReport();
			const FString Dir = FPaths::Combine(FPaths::ProjectDir(), TEXT("../data/numbers"));
			const FString Path = FPaths::Combine(Dir, FString::Printf(TEXT("ab_%s_%s.md"),
				*S.RunLabel, *FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S"))));

			if (FFileHelper::SaveStringToFile(Report, *Path, FFileHelper::EEncodingOptions::ForceUTF8))
			{
				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ab] report written: %s"), *Path);
			}
			UE_LOG(LogTemp, Display, TEXT("\n%s"), *Report);
		}

		S.Phase = EABPhase::Idle;
		UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ab] %s"), Reason);
	}

	bool TickAB(float DeltaSeconds)
	{
		FABState& S = Run();
		UWorld* World = S.World.Get();

		if (!World || S.Phase == EABPhase::Idle)
		{
			EndABRun(World, TEXT("aborted: the world went away."));
			return false;
		}

		switch (S.Phase)
		{
		case EABPhase::BeginState:
		{
			if (!S.Windows.IsValidIndex(S.Cursor))
			{
				EndABRun(World, TEXT("done."));
				return false;
			}
			FABWindow& W = S.Windows[S.Cursor];
			if (GEngine)
			{
				// In here-mode the window's command is a QUERY, not a treatment: nothing is applied, the
				// configuration is read. That is the whole difference between measuring a lever and
				// measuring what the operator did with it.
				FStringOutputDevice Captured;
				const bool bRecognised = GEngine->Exec(World, *W.Command, Captured);
				W.CommandOutput = Captured.TrimStartAndEnd();
				if (!bRecognised)
				{
					W.CommandOutput = FString::Printf(TEXT("COMMAND NOT RECOGNISED. %s"), *W.CommandOutput);
				}
			}
			UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ab] %s: `%s`%s%s"), *W.Label, *W.Command,
				W.CommandOutput.IsEmpty() ? TEXT("") : TEXT(" -> "), *W.CommandOutput);
			BeginABSettle();
			S.Phase = EABPhase::Settle;
			break;
		}

		case EABPhase::Settle:
			if (TickABSettle(DeltaSeconds))
			{
				S.Windows[S.Cursor].bSettled = S.SettleFramesSpent < SettleMaxFrames;
				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ab]   settled after %d frames."), S.SettleFramesSpent);
				S.AccFrame.Reset(); S.AccGame.Reset(); S.AccRender.Reset(); S.AccRHI.Reset(); S.AccGPU.Reset();
				S.FramesLeft = S.SampleFrames;
				S.Phase = EABPhase::Sample;
			}
			break;

		case EABPhase::Sample:
			S.AccFrame.Add(DeltaSeconds * 1000.f);
			S.AccGame.Add(FPlatformTime::ToMilliseconds(GGameThreadTime));
			S.AccRender.Add(FPlatformTime::ToMilliseconds(GRenderThreadTime));
			S.AccRHI.Add(FPlatformTime::ToMilliseconds(GRHIThreadTime));
			S.AccGPU.Add(FPlatformTime::ToMilliseconds(GGPUFrameTime));

			if (--S.FramesLeft <= 0)
			{
				FABWindow& W = S.Windows[S.Cursor];
				W.FramesSampled = S.AccFrame.Num();

				TArray<float> Frames = S.AccFrame;
				W.Frame = Median(Frames);
				W.FrameMin = Frames.Num() ? Frames[0] : 0.f;
				W.FrameMax = Frames.Num() ? Frames.Last() : 0.f;
				W.GPU = Median(S.AccGPU);
				W.Render = Median(S.AccRender);
				W.Game = Median(S.AccGame);
				W.RHI = Median(S.AccRHI);

				UE_LOG(LogTemp, Display, TEXT("[UnrealVis][ab]   %s: frame %.2f ms (min %.2f, max %.2f), GPU %.2f"),
					*W.Label, W.Frame, W.FrameMin, W.FrameMax, W.GPU);

				++S.Cursor;
				S.Phase = EABPhase::BeginState;
			}
			break;

		default:
			EndABRun(World, TEXT("done."));
			return false;
		}

		return true;
	}
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GMeasureABCommand(
	TEXT("unrealvis.MeasureAB"),
	TEXT("Measure two configurations against each other, honestly. "
		 "Usage: unrealvis.MeasureAB <label> <command A> vs <command B>   "
		 "-- e.g. `unrealvis.MeasureAB ctplane unrealvis.CtPlane off vs unrealvis.CtPlane 0`. "
		 "A is measured before AND after B, so drift is reported instead of being absorbed."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		FABState& S = Run();

		if (S.Phase != EABPhase::Idle)
		{
			Ar.Logf(TEXT("[UnrealVis] an A/B is already running."));
			return;
		}
		if (!World)
		{
			Ar.Logf(TEXT("[UnrealVis] no world."));
			return;
		}

		// <label> <A words...> vs <B words...>. The separator is a word rather than a punctuation mark
		// because the console splits on whitespace and quoting rules differ between the editor console
		// and an exec file -- a token that survives both is worth more than elegance here.
		int32 Separator = INDEX_NONE;
		for (int32 Index = 1; Index < Args.Num(); ++Index)
		{
			if (Args[Index].Equals(TEXT("vs"), ESearchCase::IgnoreCase)) { Separator = Index; break; }
		}

		if (Args.Num() < 4 || Separator == INDEX_NONE || Separator < 2 || Separator + 1 >= Args.Num())
		{
			Ar.Logf(TEXT("[UnrealVis] usage: unrealvis.MeasureAB <label> <command A> vs <command B>"));
			Ar.Logf(TEXT("[UnrealVis]   e.g. unrealvis.MeasureAB ctplane unrealvis.CtPlane off vs unrealvis.CtPlane 0"));
			Ar.Logf(TEXT("[UnrealVis]   e.g. unrealvis.MeasureAB hero unrealvis.Preset measure vs unrealvis.Preset hero"));
			return;
		}

		TArray<FString> APieces, BPieces;
		for (int32 Index = 1; Index < Separator; ++Index) { APieces.Add(Args[Index]); }
		for (int32 Index = Separator + 1; Index < Args.Num(); ++Index) { BPieces.Add(Args[Index]); }

		const FString CommandA = FString::Join(APieces, TEXT(" "));
		const FString CommandB = FString::Join(BPieces, TEXT(" "));

		S.RunLabel = Args[0];
		S.SampleFrames = 60;
		S.World = World;
		S.Cursor = 0;
		S.Windows.Reset();

		// A, B, A. The third window costs one more settle and is the difference between a measurement
		// and a pair of readings taken at two different moments.
		FABWindow& A1 = S.Windows.AddDefaulted_GetRef();
		A1.Label = TEXT("A (before)"); A1.Command = CommandA;
		FABWindow& B = S.Windows.AddDefaulted_GetRef();
		B.Label = TEXT("B"); B.Command = CommandB;
		FABWindow& A2 = S.Windows.AddDefaulted_GetRef();
		A2.Label = TEXT("A (after)"); A2.Command = CommandA;

		UncapABFrameRate(World);

		S.Phase = EABPhase::BeginState;
		S.Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&TickAB), 0.f);

		Ar.Logf(TEXT("[UnrealVis] A/B '%s': `%s` vs `%s`, 3 windows of %d frames. Leave the camera alone."),
			*S.RunLabel, *CommandA, *CommandB, S.SampleFrames);
	}));

// ---------------------------------------------------------------------------------------------
// THE CELL A RUNNER CANNOT DRIVE.
//
// Every number in Data_Numbers was taken by a command driving the lever, while the manuscript says
// the panel embodies the taxonomy. The two surfaces call the same dispatcher and the paper says so,
// but "the same dispatcher" is an argument, not a measurement: nothing in the record shows a CARD
// producing a number. The gap is the graph half -- widget -> ApplyGameOptimization -> dispatcher --
// and it is exercised by a hand, which no A/B can put between two windows.
//
// So the panel cell is measured as a sequence: click, read, click back, read again. What makes that
// a measurement instead of two anecdotes is (1) each reading runs the SAME settle-and-median rules
// as an A/B, and (2) each reading records the levers the engine actually held while it was taken,
// so a click that never reached the dispatcher shows up as two states holding one configuration --
// the exact failure that cost a retracted claim twice (§M.4 gap filling, §N.12 exposure).
// ---------------------------------------------------------------------------------------------
static FAutoConsoleCommandWithWorldArgsAndOutputDevice GMeasureHereCommand(
	TEXT("unrealvis.MeasureHere"),
	TEXT("Measure the configuration that is installed RIGHT NOW -- for cells driven from the panel, "
		 "where no command can be the treatment. Executes nothing. "
		 "Usage: unrealvis.MeasureHere <label> <state> [frames, default 60] -- e.g. "
		 "`unrealvis.MeasureHere a5_frustum off`, click the card, then `unrealvis.MeasureHere "
		 "a5_frustum on`, then `off` once more for a drift control. Readings accumulate under the "
		 "label and rewrite data/numbers/panel_<label>.md."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
	{
		FABState& S = Run();

		if (S.Phase != EABPhase::Idle)
		{
			Ar.Logf(TEXT("[UnrealVis] a measurement is already running."));
			return;
		}
		if (!World)
		{
			Ar.Logf(TEXT("[UnrealVis] no world."));
			return;
		}
		if (Args.Num() < 2)
		{
			Ar.Logf(TEXT("[UnrealVis] usage: unrealvis.MeasureHere <label> <state> [frames]"));
			Ar.Logf(TEXT("[UnrealVis]   e.g. unrealvis.MeasureHere a5_frustum off   (then click the card, then ... on)"));
			return;
		}

		S.RunLabel = Args[0];
		S.HereState = Args[1];
		S.SampleFrames = (Args.Num() > 2 && Args[2].IsNumeric()) ? FMath::Max(10, FCString::Atoi(*Args[2])) : 60;
		S.bHereMode = true;
		S.World = World;
		S.Cursor = 0;
		S.Windows.Reset();

		FABWindow& W = S.Windows.AddDefaulted_GetRef();
		W.Label = FString::Printf(TEXT("panel: %s"), *S.HereState);
		// A query, not a treatment. It is run inside the window's BeginState so the recorded
		// configuration is the one the sampling is about to read, not the one from before the click.
		W.Command = TEXT("unrealvis.OptStatus");

		UncapABFrameRate(World);

		S.Phase = EABPhase::BeginState;
		S.Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&TickAB), 0.f);

		const TArray<FHereReading>* Existing = HereLog().Find(S.RunLabel);
		Ar.Logf(TEXT("[UnrealVis] here '%s' state '%s': reading %d, %d frames after settle. NOTHING is "
			"applied -- the panel is the treatment. Leave the camera alone."),
			*S.RunLabel, *S.HereState, Existing ? Existing->Num() + 1 : 1, S.SampleFrames);
	}));

static FAutoConsoleCommandWithWorldAndArgs GMeasureABStopCommand(
	TEXT("unrealvis.MeasureABStop"),
	TEXT("Abort a running A/B. The frame cap is restored; whatever completed is written out."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>&, UWorld* World)
	{
		if (Run().Phase != EABPhase::Idle) { EndABRun(World, TEXT("stopped by request.")); }
	}));
