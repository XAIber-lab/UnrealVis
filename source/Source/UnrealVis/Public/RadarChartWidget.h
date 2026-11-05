#pragma once

#include "CoreMinimal.h"
#include "Blueprint/UserWidget.h"
#include "RadarChartWidget.generated.h"

USTRUCT(BlueprintType)
struct FRadarMetric
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite)
	FString Name;

	UPROPERTY(EditAnywhere, BlueprintReadWrite)
	float Value = 0.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite)
	float MaxValue = 100.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite)
	FLinearColor Color = FLinearColor::White;
};

UCLASS()
class UNREALVIS_API URadarChartWidget : public UUserWidget
{
	GENERATED_BODY()

public:
	// --- DATI ---
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Radar Data")
	TArray<FRadarMetric> Metrics;

	// NUOVO: Dati per la comparazione
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Radar Data")
	TArray<FRadarMetric> MetricsB;

	// --- CONFIGURAZIONE ---
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Radar Config")
	bool bShowSeriesB = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Radar Config")
	int32 GridSections = 5;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Radar Config")
	float LineThickness = 2.0f;

	/**
	 * Pixels reserved around the chart for the axis names, taken off the radius rather than added to it.
	 *
	 * Raise it if a longer axis name is clipped; lower it to spend the space on the polygon instead.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Radar Config")
	float LabelInset = 22.0f;

	// --- STILE SERIE A ---
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Radar Style A")
	bool bDrawFill = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Radar Style A")
	FLinearColor FillColor = FLinearColor(0.0f, 1.0f, 0.0f, 0.3f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Radar Style A")
	FLinearColor OutlineColor = FLinearColor::Green;

	// --- STILE SERIE B ---
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Radar Style B")
	bool bDrawFillB = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Radar Style B")
	FLinearColor FillColorB = FLinearColor(0.0f, 0.5f, 1.0f, 0.3f); // Blu Trasparente

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Radar Style B")
	FLinearColor OutlineColorB = FLinearColor(0.0f, 1.0f, 1.0f, 1.0f); // Ciano

	// --- GENERALE ---
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Radar Style General")
	FLinearColor GridColor = FLinearColor(1.0f, 1.0f, 1.0f, 0.2f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Radar Style General")
	FSlateFontInfo LabelFont;

	// --- INTERAZIONE ---
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Radar Interaction")
	bool bShowTooltipOnHover = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Radar Interaction")
	float HoverDistanceThreshold = 20.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Radar Interaction")
	FLinearColor TooltipBgColor = FLinearColor(0.0f, 0.0f, 0.0f, 0.8f);

	// --- MEASURED PROFILE ---------------------------------------------------------------------
	//
	// WHY THIS REPLACES SetupStandardMetrics ON THE CARDS. Until now every card drew five axes
	// (FPS / Frame / CPU / RAM / GPU) whose values came from struct_radar_stats: authored by hand,
	// identical for every dataset, and never measured. A quantitative cost profile presented as a
	// chart and backed by nothing is the exact class of unsupported claim to avoid, and it sat in
	// the one widget best placed to carry the real thing.
	//
	// Two of those five axes could not be filled even in principle. RAM was never measured in any
	// regime, in any cell; FPS is 1/Frame, so it is the same axis twice. What the ablation runner
	// does produce, per configuration, is the engine's own decomposition -- frame, GPU, render
	// thread, game thread, RHI thread -- and that decomposition IS the taxonomy's "which cost does
	// it attack", measured rather than asserted.
	//
	// Scale: each axis is the optimized cost AS A FRACTION OF ITS OWN BASELINE. Series A is the
	// baseline, so it is the full pentagon by construction; series B is what is left after the
	// optimization. A smaller polygon means it saves, and WHERE it shrinks says which cost it
	// attacked. Ratios across five different units cannot share one radial scale honestly -- this
	// normalisation is what makes the shape mean something.

	/**
	 * Fill this radar from the measured cell for OptIndex in the regime loaded right now.
	 *
	 * @return false when that (regime, card) pair has never been measured. The widget is left EMPTY
	 *         in that case, never filled with zeros or with the authored values: an unmeasured cell
	 *         has to look unmeasured. Read MeasuredStatus for the line to show instead.
	 */
	UFUNCTION(BlueprintCallable, Category = "Radar Functions", meta = (WorldContext = "WorldContextObject"))
	bool LoadMeasuredProfile(UObject* WorldContextObject, int32 OptIndex);

	/** One line for the card: the measured headline, or why there is nothing to draw. */
	UPROPERTY(BlueprintReadOnly, Category = "Radar Data")
	FString MeasuredStatus;

	/** False until LoadMeasuredProfile finds a cell. Bind the radar's own visibility to it. */
	UPROPERTY(BlueprintReadOnly, Category = "Radar Data")
	bool bHasMeasuredProfile = false;

	/** The card index this radar was last filled with. -1 until LoadMeasuredProfile has run once. */
	UPROPERTY(BlueprintReadOnly, Category = "Radar Data")
	int32 LastOptIndex = -1;

	/**
	 * Re-read every radar that is alive right now, each with the index it was last filled with.
	 *
	 * Called when the panel's regime or preferred pose changes. It exists so that switching what the
	 * panel reads costs nothing in the editor: the cards do not have to be destroyed and rebuilt, and no
	 * Blueprint has to know that a refresh happened.
	 */
	UFUNCTION(BlueprintCallable, Category = "Radar Functions")
	static void RefreshAllLive();

	// --- FUNZIONI ---

	/**
	 * The authored five-axis setup. Kept for any non-card use of this widget, but it must NOT be used
	 * on an optimization card: those values were never measured. Use LoadMeasuredProfile there.
	 */
	UFUNCTION(BlueprintCallable, Category = "Radar Functions")
	void SetupStandardMetrics();
	
	UFUNCTION(BlueprintCallable, Category = "Radar Functions")
	void ClearMetrics();

	UFUNCTION(BlueprintCallable, Category = "Radar Functions")
	void ClearMetricsValues();

	// Aggiorna valori Serie A
	UFUNCTION(BlueprintCallable, Category = "Radar Functions")
	void UpdateMetricValue(int32 Index, float NewValue);

	// Aggiorna valori Serie B
	UFUNCTION(BlueprintCallable, Category = "Radar Functions")
	void UpdateMetricValueB(int32 Index, float NewValue);

protected:
	virtual int32 NativePaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override;

	virtual FReply NativeOnMouseMove(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;
	virtual void NativeOnMouseLeave(const FPointerEvent& InMouseEvent) override;

private:
	FVector2D CachedMouseLocalPos = FVector2D(-1000, -1000);
	bool bIsMouseOver = false;

	/**
	 * Write the outcome onto the card that owns this radar: hide the chart when there is no cell, and
	 * put MeasuredStatus in the card's status line.
	 *
	 * Done from C++ so that a refresh needs no Blueprint chain of its own. The two widgets are found by
	 * name, which is the one thing in this file that can rot: a rename in the Designer breaks it. It
	 * therefore fails LOUDLY -- a warning naming the widget it looked for -- instead of leaving a stale
	 * number on screen, because a readout that quietly stops updating is the failure mode this whole
	 * panel exists to remove.
	 */
	void PushReadoutToOwningCard();

	// Funzione Helper per disegnare un poligono (Serie A o B)
	// Restituisce i punti calcolati (utile per il check del tooltip)
	TArray<FVector2D> DrawRadarSeries(
		const TArray<FRadarMetric>& InMetrics,
		const FGeometry& AllottedGeometry,
		FSlateWindowElementList& OutDrawElements,
		int32 LayerId,
		FVector2D Center,
		float Radius,
		FLinearColor InOutlineColor,
		FLinearColor InFillColor,
		bool bFill) const;
};