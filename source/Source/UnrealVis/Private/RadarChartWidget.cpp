#include "RadarChartWidget.h"
#include "Rendering/DrawElements.h"
#include "Slate/SlateBrushAsset.h"
#include "Blueprint/WidgetLayoutLibrary.h"
#include "Components/TextBlock.h"
#include "HAL/IConsoleManager.h"
#include "UObject/UObjectIterator.h"

#include "AblationRunner.h"
#include "OptimizationDispatch.h"

bool URadarChartWidget::LoadMeasuredProfile(UObject* WorldContextObject, int32 OptIndex)
{
	Metrics.Empty();
	MetricsB.Empty();
	bShowSeriesB = false;
	bHasMeasuredProfile = false;

	// Remembered before anything can fail, so a later refresh knows which card this radar belongs to
	// even if this attempt finds nothing.
	LastOptIndex = OptIndex;

	// WHICH CELL, and why the world is not the one that decides.
	//
	// Reading a measured cell is not an action on the scene: the number was taken against data that
	// existed, and does not stop having existed when the actors are destroyed at the end of a run. The
	// panel therefore reads its OWN regime -- resident if a dataset is loaded, browsed otherwise -- and
	// says which of the two it is. Applying a lever still reads the world, and only the world.
	const EUnrealVisRegime Regime = UOptimizationDispatchLib::GetPanelRegime(WorldContextObject);
	const bool bBrowsing = UOptimizationDispatchLib::DetectRegime(WorldContextObject) == EUnrealVisRegime::None;

	if (Regime == EUnrealVisRegime::None)
	{
		MeasuredStatus = TEXT("No regime chosen yet -- load a dataset, or unrealvis.PanelRegime to browse.");
		PushReadoutToOwningCard();
		return false;
	}

	// The SHORT name, not the enum's display name. "Point cloud (visibility-bound)" is the right label
	// for a panel header, and three lines of wrapped text on a card 120 px wide: the card states which
	// column it is reading, the header states what that column means.
	auto ShortRegimeName = [](EUnrealVisRegime R) -> const TCHAR*
	{
		switch (R)
		{
		case EUnrealVisRegime::Molecular:		return TEXT("Molecular");
		case EUnrealVisRegime::NaniteSurface:	return TEXT("CT iso");
		case EUnrealVisRegime::PointCloud:		return TEXT("Point cloud");
		case EUnrealVisRegime::Mixed:			return TEXT("Mixed");
		default:								return TEXT("None");
		}
	};
	const FString RegimeName = ShortRegimeName(Regime);

	// Plural on purpose: the pose is part of a cell's identity, and on the point cloud the same card is
	// measured from two of them with opposite verdicts (§C.3). Picking one without naming it would let
	// the panel publish either verdict depending on which run was written first.
	TArray<FAblationCell> Candidates;
	UAblationRunnerLib::GetMeasuredCellsFor(Regime, OptIndex, Candidates);

	if (Candidates.Num() == 0)
	{
		// A card the regime cannot reach has already been answered, in full, by its NOT AVAILABLE
		// overlay -- and "nobody measured it either" is not a second finding, it is the same one said
		// twice on top of itself. The line is kept only where it adds something: a card that DOES apply
		// here and simply has not been measured yet.
		//
		// Named as a gap, not as a zero. An empty cell of the matrix is a statement about what has been
		// measured so far, and the panel is the honest place to make it: run unrealvis.Ablation and it
		// fills in, on this machine, on this build.
		MeasuredStatus = UOptimizationDispatchLib::IsOptimizationAvailable(WorldContextObject, (uint8)OptIndex)
			? FString::Printf(TEXT("Not measured on %s yet -- unrealvis.Ablation fills this cell."), *RegimeName)
			: FString();
		PushReadoutToOwningCard();
		return false;
	}

	int32 Chosen = 0;
	const FString PreferredPose = UOptimizationDispatchLib::GetPanelPose();
	if (!PreferredPose.IsEmpty())
	{
		for (int32 i = 0; i < Candidates.Num(); ++i)
		{
			// "default" is the name for the cell that carries no pose of its own -- it has to be
			// selectable too, or the one measurement taken from the framing pose becomes unreachable.
			const bool bMatches = Candidates[i].Pose.Equals(PreferredPose, ESearchCase::IgnoreCase)
				|| (Candidates[i].Pose.IsEmpty() && PreferredPose.Equals(TEXT("default"), ESearchCase::IgnoreCase));
			if (bMatches)
			{
				Chosen = i;
				break;
			}
		}
	}
	const FAblationCell& Cell = Candidates[Chosen];

	// Cost that REMAINS, per axis, as a fraction of that axis's own baseline. The baseline is therefore
	// 1.0 everywhere -- the full pentagon -- and the optimized series is what is left of it.
	auto Fraction = [](float BaselineMs, float OptimizedMs)
	{
		if (BaselineMs <= KINDA_SMALL_NUMBER)
		{
			return 0.f;
		}
		// Clamped just above 1 so a REGRESSION still shows as a bulge past the baseline ring instead of
		// being flattened onto it: an optimization that costs more is a result worth seeing.
		return FMath::Clamp(OptimizedMs / BaselineMs, 0.f, 1.25f);
	};

	struct FAxis { const TCHAR* Name; float Baseline; float Optimized; FLinearColor Colour; };
	const FAxis Axes[] =
	{
		{ TEXT("Frame"),  Cell.Baseline.Frame.Median,  Cell.Optimized.Frame.Median,  FLinearColor(0.95f, 0.35f, 0.25f) },
		{ TEXT("GPU"),    Cell.Baseline.GPU.Median,    Cell.Optimized.GPU.Median,    FLinearColor(0.85f, 0.30f, 0.85f) },
		{ TEXT("Render"), Cell.Baseline.Render.Median, Cell.Optimized.Render.Median, FLinearColor(0.30f, 0.70f, 0.95f) },
		{ TEXT("Game"),   Cell.Baseline.Game.Median,   Cell.Optimized.Game.Median,   FLinearColor(0.95f, 0.80f, 0.30f) },
		{ TEXT("RHI"),    Cell.Baseline.RHI.Median,    Cell.Optimized.RHI.Median,    FLinearColor(0.40f, 0.85f, 0.55f) }
	};

	for (const FAxis& Axis : Axes)
	{
		// An axis whose baseline is zero was not captured on this path; it is dropped rather than drawn
		// at the origin, because a spike to the centre reads as "this optimization removed all of it".
		if (Axis.Baseline <= KINDA_SMALL_NUMBER)
		{
			continue;
		}

		FRadarMetric A;
		A.Name = Axis.Name;
		A.MaxValue = 1.25f;
		A.Value = 1.f;
		A.Color = Axis.Colour;
		Metrics.Add(A);

		FRadarMetric B = A;
		B.Value = Fraction(Axis.Baseline, Axis.Optimized);
		MetricsB.Add(B);
	}

	if (Metrics.Num() == 0)
	{
		MeasuredStatus = TEXT("The cell exists but carries no per-thread breakdown.");
		PushReadoutToOwningCard();
		return false;
	}

	bShowSeriesB = true;
	bHasMeasuredProfile = true;

	// THE ONE CELL WHOSE TWO SIDES ARE NOT THE SAME PICTURE. On the micro-CT, r.Nanite 0 does not draw the
	// 63.2 M-triangle isosurface without Nanite -- that asset cannot be built (Table 2: enabling) -- it
	// draws Nanite's own fallback proxy, 106,518 triangles (Data_Numbers SS J.4). The 0.86x therefore
	// compares two different fidelities, and the card published it as an "effect" of Nanite, reading
	// as if Nanite made the frame slower. The number stays; the comparison it belongs to is named.
	const bool bUnequalFidelity = (Regime == EUnrealVisRegime::NaniteSurface)
		&& Cell.Lever.Equals(TEXT("r.Nanite 1"), ESearchCase::IgnoreCase);

	// Worded to wrap onto two lines like "within the 8.4 % noise threshold": the card holds five.
	const TCHAR* Verdict = bUnequalFidelity
		? TEXT("baseline is the 106,518-tri fallback proxy")
		: Cell.bVerifyVisually
		? TEXT("verify the render is not empty")
		: (Cell.bAboveNoise ? TEXT("effect") : TEXT("within the 8.4 % noise threshold"));

	// Three lines, in the order a reader needs them: what it cost, which lever did it, and under what
	// conditions the number was taken. The context goes last because it qualifies the measurement --
	// but it is never dropped, because a number whose conditions are invisible is the kind of number
	// this panel exists to stop publishing.
	//
	// The pose earns its place only when it can change the answer: silent when the pair carries one
	// cell, counted when it carries several. On the point cloud that clause is the difference between
	// "frustum culling does nothing" and "frustum culling triples the frame rate".
	FString Context;
	if (bBrowsing)
	{
		Context = FString::Printf(TEXT("%s, not loaded"), *RegimeName);
	}
	if (Candidates.Num() > 1)
	{
		if (!Context.IsEmpty()) { Context += TEXT("  ·  "); }
		Context += FString::Printf(TEXT("pose: %s (1 of %d)"),
			Cell.Pose.IsEmpty() ? TEXT("default") : *Cell.Pose, Candidates.Num());
	}
	else if (!Cell.Pose.IsEmpty())
	{
		if (!Context.IsEmpty()) { Context += TEXT("  ·  "); }
		Context += FString::Printf(TEXT("pose: %s"), *Cell.Pose);
	}

	// THE WINDOW THE MEDIANS CAME OUT OF. A delta is worth what the spread behind it allows, and that
	// spread was invisible here: "-8.8 %, above the 8.4 % threshold" reads like a result until you can
	// see the baseline window it came from is 146 % wide. The verdict rule does not move -- the 8.4 %
	// is the instrument's dispersion, and that decision is made -- but the card stops publishing half
	// the precondition.
	//
	// OVERLAP, NOT WIDTH, is what separates the two cases. Lumen GI's baseline swings 133 % against a
	// 94.9 % effect, and it is still the strongest cell in the matrix: its optimized window (3.55-4.86)
	// does not touch the baseline (from 65.26). Occlusion culling on the same regime moves the median
	// by 8.8 % between windows that lie almost entirely on top of each other. Same width, opposite
	// standing -- so the card reports whether the two windows meet, which is a fact about the samples
	// rather than a second opinion about the verdict.
	// unrealvis.CardDetail 0 hides this clause for figures only: in a printed card it reads as a debug
	// line (review of 30 Nov), and the paper reports the windows in its supplemental table instead.
	static IConsoleVariable* CardDetail = IConsoleManager::Get().RegisterConsoleVariable(
		TEXT("unrealvis.CardDetail"), 1,
		TEXT("1 = cards show the sampling windows behind their numbers (frames, spread, overlap); 0 = hide that "
			 "clause, for figures. The numbers do not change."), ECVF_Default);
	const bool bShowWindows = !CardDetail || CardDetail->GetInt() != 0;

	if (!bShowWindows)
	{
		// Figure mode: the measured line stays, the sampling clause goes.
	}
	else if (Cell.Baseline.FramesSampled > 0)
	{
		const FAblationStat& B = Cell.Baseline.Frame;
		const FAblationStat& O = Cell.Optimized.Frame;
		const bool bOverlap = (O.Max >= B.Min) && (B.Max >= O.Min);

		if (!Context.IsEmpty()) { Context += TEXT("  ·  "); }
		Context += FString::Printf(TEXT("%d frames, spread %.0f %% / %.0f %%, windows %s"),
			Cell.Baseline.FramesSampled, B.SpreadPct, O.SpreadPct,
			bOverlap ? TEXT("overlap") : TEXT("separate"));
	}
	else
	{
		// Pre-fix files, and any cell hand-written without one. Saying so beats implying a still window.
		if (!Context.IsEmpty()) { Context += TEXT("  ·  "); }
		Context += TEXT("window not recorded");
	}

	MeasuredStatus = FString::Printf(
		TEXT("%.2f -> %.2f ms  (%.2fx, %+.1f %%), %s\nlever: %s"),
		Cell.Baseline.Frame.Median, Cell.Optimized.Frame.Median,
		Cell.FrameRatio, Cell.FrameDeltaPct, Verdict,
		Cell.Lever.IsEmpty() ? TEXT("(none)") : *Cell.Lever);

	if (!Context.IsEmpty())
	{
		MeasuredStatus += TEXT("\n") + Context;
	}

	PushReadoutToOwningCard();
	return true;
}

void URadarChartWidget::PushReadoutToOwningCard()
{
	UUserWidget* Card = GetTypedOuter<UUserWidget>();
	if (!Card)
	{
		return;
	}

	if (UWidget* Box = Card->GetWidgetFromName(TEXT("RadarBox")))
	{
		// The chart goes, the status line stays: "not measured on this regime" is the answer, and it has
		// to remain readable exactly when there is no polygon to look at.
		//
		// HIDDEN, not COLLAPSED. Collapsing gives the 120x120 back to the layout, the status line rises
		// into the space the chart used to hold, and on a card with no cell it lands on the title. The
		// footprint has to stay: every card then has the same geometry whether or not it carries a
		// polygon, which is also what makes a screenshot of the panel readable.
		Box->SetVisibility(bHasMeasuredProfile ? ESlateVisibility::Visible : ESlateVisibility::Hidden);
	}
	else
	{
		UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][radar] %s has no widget named RadarBox -- the chart "
			"cannot be hidden when a cell is missing."), *Card->GetName());
	}

	if (UTextBlock* Status = Cast<UTextBlock>(Card->GetWidgetFromName(TEXT("T_RadarStatus"))))
	{
		Status->SetText(FText::FromString(MeasuredStatus));
	}
	else
	{
		UE_LOG(LogTemp, Warning, TEXT("[UnrealVis][radar] %s has no TextBlock named T_RadarStatus -- the "
			"measured headline has nowhere to go."), *Card->GetName());
	}
}

void URadarChartWidget::RefreshAllLive()
{
	int32 Refreshed = 0;
	for (TObjectIterator<URadarChartWidget> It; It; ++It)
	{
		URadarChartWidget* Radar = *It;

		// Templates and defaults are not on anyone's screen; a radar that has never been filled has no
		// card index to refresh with.
		if (!IsValid(Radar) || Radar->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject)
			|| Radar->LastOptIndex < 0 || !Radar->GetWorld())
		{
			continue;
		}

		// A UMG widget outlives the screen it was on: closing the panel removes it from the viewport but
		// the object survives until the next collection, so the second time the panel was opened this
		// loop reported twelve radars with six on screen. Slate is the arbiter -- no cached SWidget, no
		// layout, nothing to refresh. Measured 7 Aug: 12 -> 6.
		if (!Radar->GetCachedWidget().IsValid())
		{
			continue;
		}

		Radar->LoadMeasuredProfile(Radar, Radar->LastOptIndex);
		Radar->Invalidate(EInvalidateWidgetReason::Paint);
		++Refreshed;
	}
	UE_LOG(LogTemp, Display, TEXT("[UnrealVis][radar] refreshed %d live radar(s)."), Refreshed);
}

void URadarChartWidget::SetupStandardMetrics()
{
	// Setup standard per Serie A
	Metrics.Empty();
	Metrics.Add({ "FPS", 0.0f, 120.0f, FLinearColor::Green });
	Metrics.Add({ "Frame Time", 0.0f, 33.0f, FLinearColor::Red });
	Metrics.Add({ "CPU Load", 0.0f, 100.0f, FLinearColor::Yellow });
	Metrics.Add({ "RAM", 0.0f, 16000.0f, FLinearColor::Blue });
	Metrics.Add({ "GPU Time", 0.0f, 33.0f, FLinearColor(1.0f, 0.0f, 1.0f, 1.0f) });

	// Copiamo la struttura in Serie B per comodit� (valori a 0)
	MetricsB = Metrics;
	for (auto& M : MetricsB) M.Value = 0.0f;
}

void URadarChartWidget::UpdateMetricValue(int32 Index, float NewValue)
{
	if (Metrics.IsValidIndex(Index)) Metrics[Index].Value = NewValue;
}

void URadarChartWidget::UpdateMetricValueB(int32 Index, float NewValue)
{
	if (MetricsB.IsValidIndex(Index)) MetricsB[Index].Value = NewValue;
}

FReply URadarChartWidget::NativeOnMouseMove(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
{
	CachedMouseLocalPos = InGeometry.AbsoluteToLocal(InMouseEvent.GetScreenSpacePosition());
	bIsMouseOver = true;
	Invalidate(EInvalidateWidgetReason::Paint); // Forza ridisegno
	return Super::NativeOnMouseMove(InGeometry, InMouseEvent);
}

void URadarChartWidget::NativeOnMouseLeave(const FPointerEvent& InMouseEvent)
{
	bIsMouseOver = false;
	CachedMouseLocalPos = FVector2D(-1000, -1000);
	Invalidate(EInvalidateWidgetReason::Paint);
	Super::NativeOnMouseLeave(InMouseEvent);
}

// 1. Svuota tutto (Tabula Rasa)
void URadarChartWidget::ClearMetrics()
{
	Metrics.Empty();
	MetricsB.Empty();

	// Opzionale: Forza il ridisegno immediato per vedere il grafico sparire
	Invalidate(EInvalidateWidgetReason::Paint);
}

// 2. Azzera solo i valori (Reset della sessione)
void URadarChartWidget::ClearMetricsValues()
{
	// Azzera Serie A
	for (auto& M : Metrics)
	{
		M.Value = 0.0f;
	}

	// Azzera Serie B
	for (auto& M : MetricsB)
	{
		M.Value = 0.0f;
	}

	// Forza il ridisegno per vedere il grafico collassare al centro
	Invalidate(EInvalidateWidgetReason::Paint);
}

int32 URadarChartWidget::NativePaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const
{
	int32 BaseLayer = Super::NativePaint(Args, AllottedGeometry, MyCullingRect, OutDrawElements, LayerId, InWidgetStyle, bParentEnabled);

	if (Metrics.Num() < 3) return BaseLayer;

	FVector2D LocalSize = AllottedGeometry.GetLocalSize();
	FVector2D Center = LocalSize * 0.5f;

	// The polygon is sized so that its LABELS fit, not so that it fills the box.
	//
	// At 0.45 of a 120 px box the top axis ends 6 px from the edge and its label was placed 30 px
	// further out -- off the widget entirely, where the card clipped it. The axis names are part of the
	// chart: a pentagon whose corners are unnamed cannot say WHICH cost an optimization attacked, which
	// is the only thing it is drawn to say. So the radius is what is left after reserving the ring the
	// labels live in.
	const float UsableRadius = FMath::Min(LocalSize.X, LocalSize.Y) * 0.5f - LabelInset;
	const float Radius = FMath::Max(UsableRadius, 8.f);

	int32 NumPoints = Metrics.Num();
	float AngleStep = 2.0f * PI / NumPoints;
	float StartAngle = -PI / 2.0f;

	// ---------------------------------------------------------
	// 1. GRIGLIA E ASSI (Comune)
	// ---------------------------------------------------------
	// Rombi concentrici
	for (int32 i = 1; i <= GridSections; ++i)
	{
		float CurrentRadius = Radius * ((float)i / (float)GridSections);
		TArray<FVector2D> GridPoints;
		for (int32 j = 0; j <= NumPoints; ++j)
		{
			float Angle = StartAngle + ((j % NumPoints) * AngleStep);
			GridPoints.Add(Center + FVector2D(FMath::Cos(Angle), FMath::Sin(Angle)) * CurrentRadius);
		}
		FSlateDrawElement::MakeLines(OutDrawElements, BaseLayer + 1, AllottedGeometry.ToPaintGeometry(), GridPoints, ESlateDrawEffect::None, GridColor, true, 1.0f);
	}

	// Assi e Testi
	for (int32 i = 0; i < NumPoints; ++i)
	{
		float Angle = StartAngle + (i * AngleStep);
		FVector2D Dir(FMath::Cos(Angle), FMath::Sin(Angle));
		FVector2D AxisEnd = Center + Dir * Radius;

		TArray<FVector2D> AxisLine = { Center, AxisEnd };
		FSlateDrawElement::MakeLines(OutDrawElements, BaseLayer + 1, AllottedGeometry.ToPaintGeometry(), AxisLine, ESlateDrawEffect::None, GridColor, false, 1.0f);

		if (LabelFont.HasValidFont())
		{
			// Just outside the ring now, not 20 px past it: the reserved inset is what keeps the name on
			// the widget, and the small offset only stops it touching the outer grid line.
			FVector2D TextPos = AxisEnd + (Dir * 6.0f) - FVector2D(15, 8);
			TextPos.X = FMath::Clamp(TextPos.X, 0.f, FMath::Max(LocalSize.X - 30.f, 0.f));
			TextPos.Y = FMath::Clamp(TextPos.Y, 0.f, FMath::Max(LocalSize.Y - 14.f, 0.f));
			FSlateDrawElement::MakeText(OutDrawElements, BaseLayer + 1, AllottedGeometry.ToPaintGeometry(FVector2D(100, 30), FSlateLayoutTransform(TextPos)), Metrics[i].Name, LabelFont, ESlateDrawEffect::None, Metrics[i].Color);
		}
	}

	// ---------------------------------------------------------
	// 2. DISEGNO SERIE DATI
	// ---------------------------------------------------------
	TArray<FVector2D> PointsA;
	TArray<FVector2D> PointsB;

	// Serie B (Sotto)
	if (bShowSeriesB && MetricsB.Num() == Metrics.Num())
	{
		PointsB = DrawRadarSeries(MetricsB, AllottedGeometry, OutDrawElements, BaseLayer + 2, Center, Radius, OutlineColorB, FillColorB, bDrawFillB);
	}

	// Serie A (Sopra)
	PointsA = DrawRadarSeries(Metrics, AllottedGeometry, OutDrawElements, BaseLayer + 5, Center, Radius, OutlineColor, FillColor, bDrawFill);


	// ---------------------------------------------------------
	// 3. TOOLTIP AVANZATO (Cerca su entrambe le serie)
	// ---------------------------------------------------------
	if (bShowTooltipOnHover && bIsMouseOver)
	{
		float MinDist = HoverDistanceThreshold;
		int32 FoundIndex = -1;
		bool bFoundInB = false;
		FVector2D FoundPos;

		// Cerca in A
		for (int32 i = 0; i < PointsA.Num(); ++i)
		{
			float Dist = FVector2D::Distance(PointsA[i], CachedMouseLocalPos);
			if (Dist < MinDist)
			{
				MinDist = Dist;
				FoundIndex = i;
				FoundPos = PointsA[i];
				bFoundInB = false;
			}
		}

		// Cerca in B (se attiva)
		if (bShowSeriesB && PointsB.Num() > 0)
		{
			for (int32 i = 0; i < PointsB.Num(); ++i)
			{
				float Dist = FVector2D::Distance(PointsB[i], CachedMouseLocalPos);
				if (Dist < MinDist)
				{
					MinDist = Dist;
					FoundIndex = i;
					FoundPos = PointsB[i];
					bFoundInB = true; // Segnaliamo che � della serie B
				}
			}
		}

		// Se abbiamo trovato un punto vicino
		if (FoundIndex != -1)
		{
			// Recuperiamo il dato corretto
			const FRadarMetric& RefMetric = bFoundInB ? MetricsB[FoundIndex] : Metrics[FoundIndex];
			FLinearColor TextCol = bFoundInB ? OutlineColorB : OutlineColor;

			FString ValText = FString::SanitizeFloat(RefMetric.Value);
			if (bFoundInB) ValText = "B: " + ValText; // Prefisso opzionale per capire chi sto guardando

			// Disegna Tooltip
			FVector2D TooltipPos = FoundPos + FVector2D(15, -15);
			FSlateDrawElement::MakeBox(OutDrawElements, BaseLayer + 20, AllottedGeometry.ToPaintGeometry(FVector2D(80, 25), FSlateLayoutTransform(TooltipPos)), FCoreStyle::Get().GetBrush("WhiteBrush"), ESlateDrawEffect::None, TooltipBgColor);
			FSlateDrawElement::MakeText(OutDrawElements, BaseLayer + 21, AllottedGeometry.ToPaintGeometry(FVector2D(80, 25), FSlateLayoutTransform(TooltipPos + FVector2D(5, 5))), ValText, LabelFont, ESlateDrawEffect::None, FLinearColor::White);

			// Pallino di evidenziazione
			FSlateDrawElement::MakeBox(OutDrawElements, BaseLayer + 21, AllottedGeometry.ToPaintGeometry(FVector2D(8, 8), FSlateLayoutTransform(FoundPos - FVector2D(4, 4))), FCoreStyle::Get().GetBrush("WhiteBrush"), ESlateDrawEffect::None, TextCol);
		}
	}

	return BaseLayer + 25;
}

// ---------------------------------------------------------
// Helper per il disegno (Area + Outline)
// ---------------------------------------------------------
TArray<FVector2D> URadarChartWidget::DrawRadarSeries(
	const TArray<FRadarMetric>& InMetrics,
	const FGeometry& AllottedGeometry,
	FSlateWindowElementList& OutDrawElements,
	int32 LayerId,
	FVector2D Center,
	float Radius,
	FLinearColor InOutlineColor,
	FLinearColor InFillColor,
	bool bFill) const
{
	TArray<FVector2D> CalculatedPoints;
	int32 NumPoints = InMetrics.Num();
	float AngleStep = 2.0f * PI / NumPoints;
	float StartAngle = -PI / 2.0f;

	// 1. Calcolo Punti
	for (int32 i = 0; i < NumPoints; ++i)
	{
		float Angle = StartAngle + (i * AngleStep);
		float Normalized = FMath::Clamp(InMetrics[i].Value / InMetrics[i].MaxValue, 0.0f, 1.0f);
		FVector2D Point = Center + FVector2D(FMath::Cos(Angle), FMath::Sin(Angle)) * (Radius * Normalized);
		CalculatedPoints.Add(Point);
	}

	// 2. Area Fill
	if (bFill && CalculatedPoints.Num() >= 3)
	{
		TArray<FSlateVertex> Vertices;
		TArray<SlateIndex> Indices;
		const FSlateRenderTransform& ChartTransform = AllottedGeometry.GetAccumulatedRenderTransform();
		FColor FinalFill = InFillColor.ToFColor(true);

		Vertices.Add(FSlateVertex::Make<ESlateVertexRounding::Disabled>(ChartTransform, FVector2f(Center), FVector2f(0, 0), FinalFill));
		for (const FVector2D& P : CalculatedPoints)
		{
			Vertices.Add(FSlateVertex::Make<ESlateVertexRounding::Disabled>(ChartTransform, FVector2f(P), FVector2f(0, 0), FinalFill));
		}

		for (int32 i = 0; i < NumPoints; ++i)
		{
			Indices.Add(0);
			Indices.Add(i + 1);
			int32 NextIdx = (i == NumPoints - 1) ? 1 : (i + 2);
			Indices.Add(NextIdx);
		}
		FSlateResourceHandle Handle = FSlateApplication::Get().GetRenderer()->GetResourceHandle(*FCoreStyle::Get().GetBrush("WhiteBrush"));
		FSlateDrawElement::MakeCustomVerts(OutDrawElements, LayerId, Handle, Vertices, Indices, nullptr, 0, 0);
	}

	// 3. Outline (chiudi il cerchio)
	if (CalculatedPoints.Num() >= 2)
	{
		TArray<FVector2D> OutlinePts = CalculatedPoints;
		OutlinePts.Add(CalculatedPoints[0]);
		FSlateDrawElement::MakeLines(OutDrawElements, LayerId + 1, AllottedGeometry.ToPaintGeometry(), OutlinePts, ESlateDrawEffect::None, InOutlineColor, true, LineThickness);
	}

	return CalculatedPoints;
}
// ---------------------------------------------------------------------------------------------
// Reading position inside the measured matrix.
//
// These two commands change WHAT THE PANEL READS, never what the scene holds. They spawn nothing,
// load nothing and pull no lever: the cells they select were measured on data that existed, and
// looking at them is not an action on the world. That is the whole reason browsing is allowed with
// an empty scene -- and the reason it is refused the moment a dataset is resident, because from that
// point on the panel has to agree with what Select would actually apply to.
// ---------------------------------------------------------------------------------------------
namespace
{
	bool ParseRegimeArg(const FString& Arg, EUnrealVisRegime& Out)
	{
		const FString A = Arg.ToLower();
		if (A == TEXT("mol") || A == TEXT("molecular"))						{ Out = EUnrealVisRegime::Molecular;     return true; }
		if (A == TEXT("ct") || A == TEXT("nanite") || A == TEXT("iso"))		{ Out = EUnrealVisRegime::NaniteSurface; return true; }
		if (A == TEXT("lidar") || A == TEXT("pointcloud") || A == TEXT("pc")){ Out = EUnrealVisRegime::PointCloud;    return true; }
		if (A == TEXT("auto") || A == TEXT("none") || A == TEXT("clear"))	{ Out = EUnrealVisRegime::None;          return true; }
		return false;
	}

	FString RegimeDisplay(EUnrealVisRegime R)
	{
		return StaticEnum<EUnrealVisRegime>()
			? StaticEnum<EUnrealVisRegime>()->GetDisplayNameTextByValue((int64)R).ToString()
			: TEXT("?");
	}
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GPanelRegimeCommand(
	TEXT("unrealvis.PanelRegime"),
	TEXT("unrealvis.PanelRegime [mol|ct|lidar|auto] -- which regime's measured column the optimization "
		 "panel reads. Loads nothing and applies nothing. Refused while a dataset is resident: there the "
		 "panel follows the world. With no argument, reports what is readable."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(
		[](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
		{
			if (Args.Num() >= 1)
			{
				EUnrealVisRegime Wanted = EUnrealVisRegime::None;
				if (!ParseRegimeArg(Args[0], Wanted))
				{
					Ar.Logf(TEXT("usage: unrealvis.PanelRegime [mol|ct|lidar|auto]"));
					return;
				}

				FString Report;
				UOptimizationDispatchLib::SetPanelRegime(World, Wanted, Report);
				Ar.Logf(TEXT("%s"), *Report);
				URadarChartWidget::RefreshAllLive();
			}

			// Reported every time, including after a change, so the command always ends by stating what
			// is now on screen instead of leaving the caller to infer it.
			const EUnrealVisRegime Shown = UOptimizationDispatchLib::GetPanelRegime(World);
			Ar.Logf(TEXT("[UnrealVis][panel] %s"), *UOptimizationDispatchLib::GetPanelRegimeLabel(World));

			// How much of the matrix that regime actually carries -- an empty column is a fact about the
			// measurement campaign, and it should be visible before the user goes looking for polygons.
			int32 Measured = 0;
			const int32 CatalogueEntries = 23;   // /Game/SaveData/OptimizationNames; VerifyEnumMirror checks it
			for (int32 i = 0; i < CatalogueEntries; ++i)
			{
				TArray<FAblationCell> Cells;
				if (UAblationRunnerLib::GetMeasuredCellsFor(Shown, i, Cells) > 0)
				{
					++Measured;
					for (const FAblationCell& C : Cells)
					{
						Ar.Logf(TEXT("  %2d  %-30s %7.2f -> %7.2f ms  (%.2fx)  pose: %s"),
							i, *C.OptName, C.Baseline.Frame.Median, C.Optimized.Frame.Median,
							C.FrameRatio, C.Pose.IsEmpty() ? TEXT("default") : *C.Pose);
					}
				}
			}
			Ar.Logf(TEXT("[UnrealVis][panel] %d card(s) measured on %s."), Measured, *RegimeDisplay(Shown));
		}));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GPanelPoseCommand(
	TEXT("unrealvis.PanelPose"),
	TEXT("unrealvis.PanelPose [<pose>|default|any] -- which pose to draw when a card was measured from "
		 "more than one. The card names the pose it is showing either way; this chooses between them."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(
		[](const TArray<FString>& Args, UWorld* /*World*/, FOutputDevice& Ar)
		{
			if (Args.Num() >= 1)
			{
				const FString Wanted = Args[0].Equals(TEXT("any"), ESearchCase::IgnoreCase)
					? FString() : Args[0];
				UOptimizationDispatchLib::SetPanelPose(Wanted);
				URadarChartWidget::RefreshAllLive();
			}

			const FString Current = UOptimizationDispatchLib::GetPanelPose();
			Ar.Logf(TEXT("[UnrealVis][panel] preferred pose: %s"),
				Current.IsEmpty() ? TEXT("(first found)") : *Current);
		}));
