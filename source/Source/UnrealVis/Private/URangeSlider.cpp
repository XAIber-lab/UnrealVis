#include "URangeSlider.h"
#include "SRangeSlider.h"

URangeSlider::URangeSlider(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer)
{
    // Load default styling from the engine so it isn't invisible when you first drag it in!
    WidgetStyle = FCoreStyle::Get().GetWidgetStyle<FSliderStyle>("Slider");
}

TSharedRef<SWidget> URangeSlider::RebuildWidget()
{
    if (!bDefaultRangeCaptured)
    {
        // Read the authored range here, once: from now on HandleOnValueChanged overwrites
        // MinValue/MaxValue on every drag, and the original would be gone.
        DefaultMinValue = MinValue;
        DefaultMaxValue = MaxValue;
        bDefaultRangeCaptured = true;
    }

    MyRangeSlider = SNew(SRangeSlider)
        .WidgetStyle(&WidgetStyle)
        .MinValue(MinValue)
        .MaxValue(MaxValue)
        .MinThumbColor(MinThumbColor) 
        .MaxThumbColor(MaxThumbColor)
        .FillBarColor(FillBarColor)
        .OnValueChanged(BIND_UOBJECT_DELEGATE(FOnRangeValueChanged, HandleOnValueChanged));

    return MyRangeSlider.ToSharedRef();
}

void URangeSlider::ReleaseSlateResources(bool bReleaseChildren)
{
    Super::ReleaseSlateResources(bReleaseChildren);
    MyRangeSlider.Reset();
}

void URangeSlider::HandleOnValueChanged(float InMin, float InMax)
{
    MinValue = InMin;
    MaxValue = InMax;
    OnValueChanged.Broadcast(InMin, InMax); // Pushes the values to Blueprint
}

void URangeSlider::SetValues(float InMin, float InMax, bool bBroadcast)
{
    MinValue = FMath::Clamp(FMath::Min(InMin, InMax), 0.0f, 1.0f);
    MaxValue = FMath::Clamp(FMath::Max(InMin, InMax), 0.0f, 1.0f);

    if (MyRangeSlider.IsValid())
    {
        MyRangeSlider->SetValues(MinValue, MaxValue, false);
    }

    // Broadcast from here, not from Slate: the UObject mirror is already updated, so a listener
    // that reads MinValue/MaxValue sees the new pair whichever path it came through.
    if (bBroadcast)
    {
        OnValueChanged.Broadcast(MinValue, MaxValue);
    }
}

void URangeSlider::ResetRange(bool bBroadcast)
{
    SetValues(DefaultMinValue, DefaultMaxValue, bBroadcast);
}

void URangeSlider::SynchronizeProperties()
{
    Super::SynchronizeProperties();

    // Questo fa si' che se cambi il colore nel pannello Details, si aggiorna subito nel designer!
    if (MyRangeSlider.IsValid())
    {
        MyRangeSlider->SetMinThumbColor(MinThumbColor);
        MyRangeSlider->SetMaxThumbColor(MaxThumbColor);
        MyRangeSlider->SetFillBarColor(FillBarColor);
        // Values too, or editing them in Details moves nothing and the Designer preview
        // disagrees with the property panel.
        MyRangeSlider->SetValues(MinValue, MaxValue, false);
    }
}