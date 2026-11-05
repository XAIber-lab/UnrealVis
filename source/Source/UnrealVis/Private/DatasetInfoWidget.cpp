#include "DatasetInfoWidget.h"

#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/Button.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/Overlay.h"
#include "Components/OverlaySlot.h"
#include "Components/SizeBox.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Misc/Paths.h"

TWeakObjectPtr<UDatasetInfoWidget> UDatasetInfoWidget::Visible;
bool UDatasetInfoWidget::bCollapsed = false;
FDatasetLoadResult UDatasetInfoWidget::LastResult;
FString UDatasetInfoWidget::LastStructure;

namespace
{
	// File-specific names on purpose: the unity build puts this file in one TU with MolLegendWidget.cpp,
	// whose anonymous namespace already has a SizedFont. The incremental builds passed only because the
	// adaptive build compiled this file alone; the clean Shipping package did not (2 Oct).
	FSlateFontInfo InfoCardFont(const UTextBlock* From, int32 Size)
	{
		FSlateFontInfo Font = From->GetFont();
		Font.Size = Size;
		return Font;
	}

	/**
	 * The card's text for one load. Every figure here is either counted by the load itself or printed
	 * in system.tex with its source in UnrealVis_Data_Numbers.md -- the card must not be the one place
	 * in the app that states a number the paper does not.
	 */
	void DescribeLoadedDataset(const FDatasetLoadResult& Result, const FString& Structure, FString& OutTitle, TArray<FString>& OutLines)
	{
		switch (Result.Dataset)
		{
		case EUnrealVisDataset::PointCloud:
			OutTitle = TEXT("Airborne LiDAR — Amsterdam Centrum");
			OutLines.Add(TEXT("Sub-tile 25GN1_02 of the Dutch national elevation survey (AHN5)."));
			OutLines.Add(TEXT("29.2 M points over 1040 × 1290 m, about 21.8 points/m², colour per point."));
			OutLines.Add(TEXT("Visibility-bound: the cost follows how many points reach the screen, so culling "
				"and LOD pay differently depending on where the camera stands."));
			OutLines.Add(TEXT("Fidelity band scalar: elevation."));
			break;

		case EUnrealVisDataset::NaniteSurface:
			OutTitle = TEXT("Materials micro-CT — glass-fibre composite");
			OutLines.Add(TEXT("Unidirectional glass-fibre-reinforced polymer, high-magnification X-ray scan: "
				"630 slices over 0.70 mm³."));
			OutLines.Add(TEXT("Isosurface extracted offline (Otsu threshold, marching cubes): 63.2 M triangles, "
				"rendered with Nanite."));
			OutLines.Add(TEXT("Geometry-build-bound: without Nanite the engine cannot build this mesh at all."));
			OutLines.Add(TEXT("Fidelity band scalar: intensity gradient magnitude."));
			break;

		case EUnrealVisDataset::Molecular:
		{
			const FString Lower = Structure.ToLower();
			const bool bRibosome = Lower.Contains(TEXT("8b0x"));
			if (bRibosome)
			{
				OutTitle = TEXT("Bacterial 70S ribosome — PDB 8B0X");
			}
			else if (Lower.Contains(TEXT("1equ")))
			{
				OutTitle = TEXT("17β-hydroxysteroid dehydrogenase — PDB 1EQU");
			}
			else
			{
				OutTitle = FString::Printf(TEXT("Molecular structure — %s"), *FPaths::GetBaseFilename(Structure));
			}

			// Counted by this load, never typed: a partial bundle reads a smaller number here, which is
			// exactly what the reader needs to see.
			OutLines.Add(FString::Printf(TEXT("%s atoms read from the Protein Data Bank file at load time, water excluded."),
				*FString::FormatAsNumber(Result.PrimitiveCount)));
			if (bRibosome)
			{
				OutLines.Add(TEXT("Both parts of the two-part PDB bundle are loaded: the whole structure, not a fraction."));
			}
			OutLines.Add(TEXT("Each atom is a sphere at its van der Waals radius, drawn as a camera-facing impostor."));
			OutLines.Add(TEXT("Lighting-bound: global illumination dominates the frame, so geometric optimizations "
				"have little to act on."));
			OutLines.Add(TEXT("Fidelity band scalar: B-factor (Å²)."));
			break;
		}

		default:
			break;
		}
	}
}

UDatasetInfoWidget::UDatasetInfoWidget(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	// Only the -/+ button takes clicks; the rest of the card must never eat a click meant for the HUD
	// or the viewport underneath it. Each container below is set the same way, child by child.
	SetVisibility(ESlateVisibility::SelfHitTestInvisible);
}

bool UDatasetInfoWidget::Initialize()
{
	if (!Super::Initialize())
	{
		return false;
	}

	// Native-only widget: no generated class brings a WidgetTree (see MolLegendWidget::Initialize).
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

void UDatasetInfoWidget::BuildSkeleton()
{
	UOverlay* Root = WidgetTree->ConstructWidget<UOverlay>(UOverlay::StaticClass(), TEXT("InfoRoot"));
	Root->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	WidgetTree->RootWidget = Root;

	// Bottom-right, lifted clear of what sits in that corner: End Run in the HUD, and in the SIMULATION
	// menu the GO TO MAIN MENU / EXIT / DELETE column, which reaches ~200 units up (screenshot, 2 Oct).
	UBorder* Frame = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("InfoFrame"));
	Frame->SetBrushColor(FLinearColor(0.02f, 0.02f, 0.03f, 0.72f));
	Frame->SetPadding(FMargin(14.f, 10.f));
	Frame->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	if (UOverlaySlot* FrameSlot = Cast<UOverlaySlot>(Root->AddChild(Frame)))
	{
		FrameSlot->SetHorizontalAlignment(HAlign_Right);
		FrameSlot->SetVerticalAlignment(VAlign_Bottom);
		FrameSlot->SetPadding(FMargin(0.f, 0.f, 24.f, 220.f));
	}

	USizeBox* Width = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(), TEXT("InfoWidth"));
	Width->SetWidthOverride(420.f);
	Width->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	Frame->AddChild(Width);

	UVerticalBox* Column = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("InfoColumn"));
	Column->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	Width->AddChild(Column);

	// Title row: the title fills, the -/+ sits at the right edge.
	UHorizontalBox* Header = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), TEXT("InfoHeader"));
	Header->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	Column->AddChild(Header);

	TitleText = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("InfoTitle"));
	TitleText->SetFont(InfoCardFont(TitleText, 15));
	TitleText->SetAutoWrapText(true);
	TitleText->SetVisibility(ESlateVisibility::HitTestInvisible);
	TitleText->SetColorAndOpacity(FSlateColor(FLinearColor(0.95f, 0.95f, 0.95f, 1.f)));
	if (UHorizontalBoxSlot* TitleSlot = Cast<UHorizontalBoxSlot>(Header->AddChild(TitleText)))
	{
		TitleSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
		TitleSlot->SetVerticalAlignment(VAlign_Center);
	}

	UButton* Collapse = WidgetTree->ConstructWidget<UButton>(UButton::StaticClass(), TEXT("InfoCollapse"));
	Collapse->SetBackgroundColor(FLinearColor(0.18f, 0.18f, 0.22f, 1.f));
	Collapse->SetToolTipText(FText::FromString(TEXT("Fold / unfold the dataset description")));
	Collapse->OnClicked.AddDynamic(this, &UDatasetInfoWidget::OnCollapseClicked);
	if (UHorizontalBoxSlot* ButtonSlot = Cast<UHorizontalBoxSlot>(Header->AddChild(Collapse)))
	{
		ButtonSlot->SetVerticalAlignment(VAlign_Top);
		ButtonSlot->SetPadding(FMargin(10.f, 0.f, 0.f, 0.f));
	}

	CollapseGlyph = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("InfoCollapseGlyph"));
	CollapseGlyph->SetFont(InfoCardFont(CollapseGlyph, 14));
	CollapseGlyph->SetColorAndOpacity(FSlateColor(FLinearColor(0.95f, 0.95f, 0.95f, 1.f)));
	CollapseGlyph->SetVisibility(ESlateVisibility::HitTestInvisible);
	Collapse->AddChild(CollapseGlyph);

	LineBox = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("InfoLines"));
	LineBox->SetVisibility(ESlateVisibility::SelfHitTestInvisible);
	if (UVerticalBoxSlot* LinesSlot = Cast<UVerticalBoxSlot>(Column->AddChild(LineBox)))
	{
		LinesSlot->SetPadding(FMargin(0.f, 6.f, 0.f, 0.f));
	}

	ApplyCollapsed();
}

void UDatasetInfoWidget::ApplyCollapsed()
{
	if (LineBox)
	{
		LineBox->SetVisibility(bCollapsed ? ESlateVisibility::Collapsed : ESlateVisibility::SelfHitTestInvisible);
	}
	if (CollapseGlyph)
	{
		// ASCII on purpose: the default font is not guaranteed to carry U+2212.
		CollapseGlyph->SetText(FText::FromString(bCollapsed ? TEXT("+") : TEXT("-")));
	}
}

void UDatasetInfoWidget::OnCollapseClicked()
{
	bCollapsed = !bCollapsed;
	ApplyCollapsed();
}

void UDatasetInfoWidget::SetContent(const FString& Title, const TArray<FString>& Lines)
{
	if (!TitleText || !LineBox)
	{
		return;
	}

	TitleText->SetText(FText::FromString(Title));
	LineBox->ClearChildren();
	for (const FString& Line : Lines)
	{
		UTextBlock* Text = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass());
		Text->SetFont(InfoCardFont(Text, 12));
		Text->SetAutoWrapText(true);
		Text->SetVisibility(ESlateVisibility::HitTestInvisible);
		Text->SetColorAndOpacity(FSlateColor(FLinearColor(0.80f, 0.82f, 0.86f, 1.f)));
		Text->SetText(FText::FromString(Line));
		if (UVerticalBoxSlot* LineSlot = Cast<UVerticalBoxSlot>(LineBox->AddChild(Text)))
		{
			LineSlot->SetPadding(FMargin(0.f, 2.f));
		}
	}
}

void UDatasetInfoWidget::ShowForLoad(UObject* WorldContextObject, const FDatasetLoadResult& Result, const FString& Structure)
{
	LastResult = Result;
	LastStructure = Structure;

	FString Title;
	TArray<FString> Lines;
	if (Result.bLoaded)
	{
		DescribeLoadedDataset(Result, Structure, Title, Lines);
	}
	if (Title.IsEmpty())
	{
		Hide();
		return;
	}

	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	if (!World || !World->IsGameWorld())
	{
		return;
	}

	UDatasetInfoWidget* Widget = Visible.Get();
	if (!Widget || Widget->GetWorld() != World)
	{
		Widget = CreateWidget<UDatasetInfoWidget>(World, UDatasetInfoWidget::StaticClass());
		Visible = Widget;
	}
	if (!Widget)
	{
		UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] DatasetInfo: could not create the widget."));
		return;
	}

	Widget->SetContent(Title, Lines);
	if (!Widget->IsInViewport())
	{
		Widget->AddToViewport(900);
	}
}

void UDatasetInfoWidget::Hide()
{
	if (UDatasetInfoWidget* Current = Visible.Get())
	{
		Current->RemoveFromParent();
	}
	Visible.Reset();
}

bool UDatasetInfoWidget::ShowCurrent(UObject* WorldContextObject)
{
	// Only what is still resident: bringing the card back after an unload must not resurrect a
	// description of data that has left.
	if (UDatasetLoaderLib::GetLoadedDataset(WorldContextObject) != LastResult.Dataset)
	{
		return false;
	}
	ShowForLoad(WorldContextObject, LastResult, LastStructure);
	return Visible.IsValid();
}

bool UDatasetInfoWidget::ToggleDatasetInfo(UObject* WorldContextObject)
{
	const UDatasetInfoWidget* Current = Visible.Get();
	if (Current && Current->IsInViewport())
	{
		Hide();
		return false;
	}
	return ShowCurrent(WorldContextObject);
}

static FAutoConsoleCommandWithWorldAndArgs GDatasetInfoCommand(
	TEXT("unrealvis.DatasetInfo"),
	TEXT("unrealvis.DatasetInfo [0|1] -- hide or show the card describing the loaded dataset (bottom-right). "
		 "No argument toggles."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic([](const TArray<FString>& Args, UWorld* World)
	{
		if (Args.Num() == 0)
		{
			UDatasetInfoWidget::ToggleDatasetInfo(World);
		}
		else if (FCString::Atoi(*Args[0]) == 0)
		{
			UDatasetInfoWidget::Hide();
		}
		else
		{
			UDatasetInfoWidget::ShowCurrent(World);
		}
	}));
