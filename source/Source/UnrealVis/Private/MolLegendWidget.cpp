#include "MolLegendWidget.h"

#include "AtomInstancer.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/Image.h"
#include "Components/Overlay.h"
#include "Components/OverlaySlot.h"
#include "Components/SizeBox.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"

TWeakObjectPtr<UMolLegendWidget> UMolLegendWidget::Visible;

namespace
{
	/** Swatch side in slate units. Large enough to read a hue at figure scale, small enough to be a key. */
	constexpr float SwatchSize = 18.f;

	FSlateFontInfo SizedFont(const UTextBlock* From, int32 Size)
	{
		FSlateFontInfo Font = From->GetFont();
		Font.Size = Size;
		return Font;
	}
}

UMolLegendWidget::UMolLegendWidget(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	// The key must never eat a click meant for the panel underneath it.
	SetVisibility(ESlateVisibility::HitTestInvisible);
}

bool UMolLegendWidget::Initialize()
{
	if (!Super::Initialize())
	{
		return false;
	}

	// A native-only UUserWidget has no generated class to bring a WidgetTree, so it makes its own.
	// Checked rather than assumed: without this the first ConstructWidget dereferences null.
	if (!WidgetTree)
	{
		WidgetTree = NewObject<UWidgetTree>(this, TEXT("WidgetTree"));
	}
	if (!WidgetTree->RootWidget)
	{
		BuildSkeleton();
	}
	return true;
}

void UMolLegendWidget::BuildSkeleton()
{
	UOverlay* Root = WidgetTree->ConstructWidget<UOverlay>(UOverlay::StaticClass(), TEXT("LegendRoot"));
	WidgetTree->RootWidget = Root;

	// Bottom-left: the corner a figure crop is least likely to need, and the one a reader's eye
	// reaches after the render rather than before it.
	UBorder* Frame = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("LegendFrame"));
	Frame->SetBrushColor(FLinearColor(0.02f, 0.02f, 0.03f, 0.72f));
	Frame->SetPadding(FMargin(14.f, 10.f));
	if (UOverlaySlot* FrameSlot = Cast<UOverlaySlot>(Root->AddChild(Frame)))
	{
		FrameSlot->SetHorizontalAlignment(HAlign_Left);
		FrameSlot->SetVerticalAlignment(VAlign_Bottom);
		FrameSlot->SetPadding(FMargin(36.f, 36.f));
	}

	// Fixed width so the note wraps at a readable measure instead of stretching to the viewport.
	USizeBox* Width = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(), TEXT("LegendWidth"));
	Width->SetWidthOverride(430.f);
	Frame->AddChild(Width);

	UVerticalBox* Column = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("LegendColumn"));
	Width->AddChild(Column);

	TitleText = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("LegendTitle"));
	TitleText->SetFont(SizedFont(TitleText, 15));
	TitleText->SetColorAndOpacity(FSlateColor(FLinearColor(0.95f, 0.95f, 0.95f, 1.f)));
	if (UVerticalBoxSlot* TitleSlot = Cast<UVerticalBoxSlot>(Column->AddChild(TitleText)))
	{
		TitleSlot->SetPadding(FMargin(0.f, 0.f, 0.f, 6.f));
	}

	RowBox = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("LegendRows"));
	Column->AddChild(RowBox);

	NoteText = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("LegendNote"));
	NoteText->SetFont(SizedFont(NoteText, 11));
	NoteText->SetAutoWrapText(true);
	NoteText->SetColorAndOpacity(FSlateColor(FLinearColor(0.72f, 0.74f, 0.78f, 1.f)));
	if (UVerticalBoxSlot* NoteSlot = Cast<UVerticalBoxSlot>(Column->AddChild(NoteText)))
	{
		NoteSlot->SetPadding(FMargin(0.f, 8.f, 0.f, 0.f));
	}
}

void UMolLegendWidget::Refresh()
{
	if (!RowBox || !TitleText || !NoteText)
	{
		UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] Legend: skeleton missing, nothing to refresh."));
		return;
	}

	TArray<FMolLegendEntry> Entries;
	FString Title, Note;
	UAtomInstancer::GetColourLegend(this, Entries, Title, Note);

	TitleText->SetText(FText::FromString(Title.IsEmpty() ? TEXT("Colour key") : Title));
	NoteText->SetText(FText::FromString(Note));

	RowBox->ClearChildren();
	for (const FMolLegendEntry& Entry : Entries)
	{
		UHorizontalBox* Row = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass());

		UImage* Swatch = WidgetTree->ConstructWidget<UImage>(UImage::StaticClass());
		FSlateBrush Brush;
		Brush.ImageSize = FVector2D(SwatchSize, SwatchSize);
		// No texture: a tinted brush IS the colour, so the swatch shows exactly the linear value that
		// was written into per-instance custom data, with nothing sampled in between.
		Brush.TintColor = FSlateColor(Entry.Colour);
		Swatch->SetBrush(Brush);
		if (UHorizontalBoxSlot* SwatchSlot = Cast<UHorizontalBoxSlot>(Row->AddChild(Swatch)))
		{
			SwatchSlot->SetVerticalAlignment(VAlign_Center);
			SwatchSlot->SetPadding(FMargin(0.f, 0.f, 10.f, 0.f));
		}

		UTextBlock* Label = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass());
		Label->SetFont(SizedFont(Label, 13));
		Label->SetColorAndOpacity(FSlateColor(FLinearColor(0.90f, 0.91f, 0.93f, 1.f)));
		Label->SetText(FText::FromString(FString::Printf(TEXT("%s   %s atoms  (%.1f %%)"),
			*Entry.Label, *FString::FormatAsNumber(Entry.AtomCount), Entry.Fraction * 100.f)));
		if (UHorizontalBoxSlot* LabelSlot = Cast<UHorizontalBoxSlot>(Row->AddChild(Label)))
		{
			LabelSlot->SetVerticalAlignment(VAlign_Center);
		}

		if (UVerticalBoxSlot* RowSlot = Cast<UVerticalBoxSlot>(RowBox->AddChild(Row)))
		{
			RowSlot->SetPadding(FMargin(0.f, 2.f));
		}
	}

	UE_LOG(LogTemp, Display, TEXT("[UnrealVis] Legend: %d row(s) -- %s"), Entries.Num(),
		Title.IsEmpty() ? TEXT("(no encoding applied)") : *Title);
}

UMolLegendWidget* UMolLegendWidget::ShowLegend(UObject* WorldContextObject, bool bShow)
{
	if (!bShow)
	{
		if (UMolLegendWidget* Current = Visible.Get())
		{
			Current->RemoveFromParent();
		}
		Visible.Reset();
		return nullptr;
	}

	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	if (!World)
	{
		UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] Legend: no world."));
		return nullptr;
	}

	UMolLegendWidget* Widget = Visible.Get();
	if (!Widget || Widget->GetWorld() != World)
	{
		Widget = CreateWidget<UMolLegendWidget>(World, UMolLegendWidget::StaticClass());
		Visible = Widget;
	}
	if (!Widget)
	{
		UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] Legend: could not create the widget."));
		return nullptr;
	}

	Widget->Refresh();
	if (!Widget->IsInViewport())
	{
		// Above the panel: a key that the panel can cover is a key nobody reads.
		Widget->AddToViewport(1000);
	}
	return Widget;
}

bool UMolLegendWidget::ToggleLegend(UObject* WorldContextObject)
{
	const UMolLegendWidget* Current = Visible.Get();
	const bool bWasVisible = Current && Current->IsInViewport();
	return ShowLegend(WorldContextObject, !bWasVisible) != nullptr;
}

void UMolLegendWidget::RefreshIfVisible()
{
	if (UMolLegendWidget* Current = Visible.Get())
	{
		if (Current->IsInViewport())
		{
			Current->Refresh();
		}
	}
}

static FAutoConsoleCommandWithWorldAndArgs GMolLegendShowCommand(
	TEXT("unrealvis.MolLegendShow"),
	TEXT("unrealvis.MolLegendShow [0|1] -- show the molecular colour key over the viewport. Rows come "
		 "from the colouring that was actually applied (unrealvis.MolColor)."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World)
	{
		const bool bShow = (Args.Num() > 0) ? (FCString::Atoi(*Args[0]) != 0) : true;
		UMolLegendWidget::ShowLegend(World, bShow);
	}));
