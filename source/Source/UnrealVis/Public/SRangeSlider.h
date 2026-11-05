// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "Widgets/SLeafWidget.h"
#include "Styling/SlateTypes.h" // Needed for FSliderStyle
#include "Containers/Ticker.h"


// The internal delegate to talk to UMG
DECLARE_DELEGATE_TwoParams(FOnRangeValueChanged, float /*MinValue*/, float /*MaxValue*/);

class UNREALVIS_API SRangeSlider : public SLeafWidget
{
public:
    SLATE_BEGIN_ARGS(SRangeSlider)
        : _MinValue(0.0f)
        , _MaxValue(1.0f)
        , _WidgetStyle(&FCoreStyle::Get().GetWidgetStyle<FSliderStyle>("Slider"))
        // Valori di default
        , _MinThumbColor(FLinearColor::White)
        , _MaxThumbColor(FLinearColor::White)
        {}
        SLATE_ATTRIBUTE(float, MinValue)
        SLATE_ATTRIBUTE(float, MaxValue)
        SLATE_STYLE_ARGUMENT(FSliderStyle, WidgetStyle)
        // Nuovi argomenti per il colore
        SLATE_ATTRIBUTE(FLinearColor, MinThumbColor)
        SLATE_ATTRIBUTE(FLinearColor, MaxThumbColor)

        SLATE_ATTRIBUTE(FLinearColor, FillBarColor)

        SLATE_EVENT(FOnRangeValueChanged, OnValueChanged)
    SLATE_END_ARGS()

    void Construct(const FArguments& InArgs);

    // Overrides
    virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override;
    virtual FVector2D ComputeDesiredSize(float) const override;
    virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
    virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
    virtual FReply OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
    void SetMinThumbColor(TAttribute<FLinearColor> InColor) { MinThumbColor = InColor; }
    void SetMaxThumbColor(TAttribute<FLinearColor> InColor) { MaxThumbColor = InColor; }
    void SetFillBarColor(TAttribute<FLinearColor> InColor) { FillBarColor = InColor; }

    /**
     * Moves the handles from code. Without this the widget is write-only: Construct reads the
     * values once and after that only OnMouseMove touches them, so "clear the band" could clear
     * the data while the thumbs stayed where the user had dragged them -- the panel showing the
     * opposite of the scene state.
     *
     * bBroadcast defaults to false on purpose: a reset must not look like a drag, or the graph
     * bound to OnValueChanged re-applies a band while we are clearing one.
     */
    void SetValues(float InMin, float InMax, bool bBroadcast = false);

    float GetMinValue() const { return MinValue; }
    float GetMaxValue() const { return MaxValue; }

private:
    float MinValue;
    float MaxValue;
    const FSliderStyle* Style;

    bool bIsDraggingMin;
    bool bIsDraggingMax;

    FOnRangeValueChanged OnValueChanged;

    /**
     * Re-sends the final value once, after the drag ends. The handler bound to OnValueChanged is
     * throttled (UBandDispatchLib::ApplyBand, MinIntervalSeconds 0.15 s), so the LAST move of a drag
     * usually lands inside the window and is dropped: measured 20 Oct 2026, the thumb at p90 while
     * the band applied was still p7. Nothing moves after the release to correct it, so the panel
     * showed one band and the scene held another. Sent past the throttle window, the final value
     * always gets through -- and through the same Blueprint path, so the readout follows it.
     */
    void ScheduleTrailingBroadcast();
    FTSTicker::FDelegateHandle TrailingBroadcastHandle;
    static constexpr float TrailingBroadcastDelaySeconds = 0.25f;
    float PositionToValue(const FGeometry& MyGeometry, const FVector2D& AbsolutePos);

    TAttribute<FLinearColor> MinThumbColor;
    TAttribute<FLinearColor> MaxThumbColor;
    TAttribute<FLinearColor> FillBarColor;
};
