#include "StartGallery.h"

#include "Blueprint/WidgetTree.h"
#include "Components/Border.h"
#include "Components/CanvasPanel.h"
#include "Components/CanvasPanelSlot.h"
#include "Components/Image.h"
#include "Components/Overlay.h"
#include "Components/OverlaySlot.h"
#include "Components/ScaleBox.h"
#include "Components/SizeBox.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Containers/Ticker.h"
#include "DatasetLoader.h"
#include "Engine/Engine.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "ImageUtils.h"
#include "Misc/Paths.h"
#include "UObject/UObjectIterator.h"

bool UStartGallery::bEnabled = true;

namespace
{
	// File-specific names throughout: the unity build shares one TU across several .cpp files, and two
	// helpers with the same name in two anonymous namespaces broke the clean Shipping package on 2 Oct.

	/** The screen the gallery belongs to: the Level_1 menu with the Start Sim / Select Optimization rail. */
	const TCHAR* const GalleryMenuClass = TEXT("1_MainMenu_C");

	/**
	 * Below the menu. AddToViewport adds 10, so this lands at 5 against the menu's 10: the rail and the
	 * bottom-right buttons always draw over the gallery, and so does any full-screen page opened on top.
	 * Never -1 or lower after the offset: SOverlay reads a negative order as "move to the top".
	 */
	constexpr int32 GalleryZOrder = -5;

	constexpr float GalleryHoldSeconds = 5.f;
	constexpr float GalleryFadeSeconds = 1.2f;

	/** The fixed card the ScaleBox fits into the free area: image area plus caption line. */
	constexpr float GalleryCardWidth = 1600.f;
	constexpr float GalleryCardHeight = 1000.f;

	enum class EGalleryAction : uint8 { Remove, Pause, Show };

	TWeakObjectPtr<UStartGallery> GGalleryWidget;
	FString GGalleryDecision = TEXT("not polled yet");
	FTSTicker::FDelegateHandle GGalleryTicker;

	FString GalleryDirectory()
	{
		return FPaths::ProjectDir() / TEXT("Data/Gallery");
	}

	/** Scanned once: the files are staged with the package and do not change while it runs. */
	const TArray<FString>& GalleryFiles()
	{
		static bool bScanned = false;
		static TArray<FString> Files;
		if (!bScanned)
		{
			bScanned = true;
			const FString Directory = GalleryDirectory();
			for (const TCHAR* Pattern : { TEXT("*.jpg"), TEXT("*.jpeg"), TEXT("*.png") })
			{
				TArray<FString> Found;
				IFileManager::Get().FindFiles(Found, *(Directory / Pattern), true, false);
				for (const FString& Name : Found)
				{
					Files.Add(Directory / Name);
				}
			}
			Files.Sort();
			UE_LOG(LogTemp, Log, TEXT("[UnrealVis] Gallery: %d image(s) in %s"),
				Files.Num(), *FPaths::ConvertRelativePathToFull(Directory));
		}
		return Files;
	}

	/** "03 Bacterial 70S ribosome - PDB 8B0X.jpg" -> "Bacterial 70S ribosome — PDB 8B0X". */
	FString GalleryCaptionFromFile(const FString& Path)
	{
		FString Name = FPaths::GetBaseFilename(Path);
		int32 Skip = 0;
		while (Skip < Name.Len() && FChar::IsDigit(Name[Skip]))
		{
			++Skip;
		}
		while (Skip < Name.Len() && (Name[Skip] == TEXT(' ') || Name[Skip] == TEXT('_') || Name[Skip] == TEXT('-')
			|| Name[Skip] == TEXT('.')))
		{
			++Skip;
		}
		Name.RightChopInline(Skip);
		Name.ReplaceInline(TEXT("_"), TEXT(" "));
		// Escaped rather than typed, so the source encoding cannot change it. The default font carries it.
		Name.ReplaceInline(TEXT(" - "), TEXT(" — "));
		return Name;
	}

	/**
	 * Drawn on screen right now: the widget and every Slate ancestor up to the window are visible. The UMG
	 * flag alone is not enough -- a screen embedded in the menu and collapsed with its parent still reports
	 * Visible on itself, and a screen removed from the viewport keeps its flag too.
	 */
	bool GalleryIsOnScreen(const UWidget* Widget)
	{
		TSharedPtr<SWidget> Last;
		for (TSharedPtr<SWidget> It = Widget->GetCachedWidget(); It.IsValid(); It = It->GetParentWidget())
		{
			if (!It->GetVisibility().IsVisible())
			{
				return false;
			}
			Last = It;
		}
		return Last.IsValid() && Last->Advanced_IsWindow();
	}

	/**
	 * Which of the three states the gallery should be in, and why. The order matters: anything that means a
	 * run or a resident dataset REMOVES it, so it can never share the screen with data; a WB_* page open over
	 * the menu (Start Sim, Analyze Performance -- neither covers the whole screen) only pauses it.
	 */
	EGalleryAction GalleryDecide(UWorld* World, FString& OutWhy)
	{
		if (!UStartGallery::bEnabled)
		{
			OutWhy = TEXT("off (unrealvis.Gallery 0)");
			return EGalleryAction::Remove;
		}

		const UUserWidget* Menu = nullptr;
		const UUserWidget* Page = nullptr;
		bool bRunHud = false;

		for (TObjectIterator<UUserWidget> It; It; ++It)
		{
			const UUserWidget* Screen = *It;
			if (!IsValid(Screen) || Screen->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject)
				|| Screen->IsA<UStartGallery>() || Screen->GetWorld() != World)
			{
				continue;
			}

			const FString ClassName = Screen->GetClass()->GetName();
			if (ClassName == GalleryMenuClass)
			{
				if (!Menu && GalleryIsOnScreen(Screen))
				{
					Menu = Screen;
				}
			}
			else if (ClassName.StartsWith(TEXT("WB_")) && GalleryIsOnScreen(Screen))
			{
				bRunHud |= ClassName.Contains(TEXT("SimulationHUD"));
				if (!Page)
				{
					Page = Screen;
				}
			}
		}

		if (bRunHud)
		{
			OutWhy = TEXT("removed: the run HUD is on screen");
			return EGalleryAction::Remove;
		}
		if (!Menu)
		{
			OutWhy = TEXT("removed: the main menu (1_MainMenu) is not on screen");
			return EGalleryAction::Remove;
		}
		if (UDatasetLoaderLib::GetLoadedDataset(World) != EUnrealVisDataset::None)
		{
			OutWhy = TEXT("removed: a dataset is resident");
			return EGalleryAction::Remove;
		}
		if (Page)
		{
			OutWhy = FString::Printf(TEXT("paused: %s is open over the menu"), *Page->GetClass()->GetName());
			return EGalleryAction::Pause;
		}
		OutWhy = TEXT("showing");
		return EGalleryAction::Show;
	}
}

UStartGallery::UStartGallery(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	// Decoration only: no part of it may ever take a click meant for the menu.
	SetVisibility(ESlateVisibility::HitTestInvisible);
}

bool UStartGallery::Initialize()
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
		PendingFiles = GalleryFiles();
	}
	return true;
}

void UStartGallery::BuildSkeleton()
{
	UCanvasPanel* Root = WidgetTree->ConstructWidget<UCanvasPanel>(UCanvasPanel::StaticClass(), TEXT("GalleryRoot"));
	WidgetTree->RootWidget = Root;

	// The free area of the menu, as fractions of the screen so it holds at any resolution: right of the
	// rail, under the header, above the GO TO MAIN MENU / EXIT / DELETE column (screenshots, 30 Jul).
	UScaleBox* Fit = WidgetTree->ConstructWidget<UScaleBox>(UScaleBox::StaticClass(), TEXT("GalleryFit"));
	Fit->SetStretch(EStretch::ScaleToFit);
	if (UCanvasPanelSlot* FitSlot = Root->AddChildToCanvas(Fit))
	{
		FitSlot->SetAnchors(FAnchors(0.22f, 0.14f, 0.95f, 0.78f));
		FitSlot->SetOffsets(FMargin(0.f));
	}

	// One card of fixed proportions, scaled as a whole: caption and frame keep their size relative to the
	// image whatever the window, and every image is letterboxed inside the same rectangle.
	USizeBox* Card = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(), TEXT("GalleryCard"));
	Card->SetWidthOverride(GalleryCardWidth);
	Card->SetHeightOverride(GalleryCardHeight);
	Fit->AddChild(Card);

	UBorder* Frame = WidgetTree->ConstructWidget<UBorder>(UBorder::StaticClass(), TEXT("GalleryFrame"));
	Frame->SetBrushColor(FLinearColor(0.02f, 0.02f, 0.03f, 0.80f));
	Frame->SetPadding(FMargin(18.f));
	Card->AddChild(Frame);

	UVerticalBox* Column = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("GalleryColumn"));
	Frame->AddChild(Column);

	UOverlay* Stack = WidgetTree->ConstructWidget<UOverlay>(UOverlay::StaticClass(), TEXT("GalleryStack"));
	if (UVerticalBoxSlot* StackSlot = Column->AddChildToVerticalBox(Stack))
	{
		StackSlot->SetSize(FSlateChildSize(ESlateSizeRule::Fill));
	}

	// Two layers for the cross-fade. Each sits in its own ScaleBox, because images differ in aspect ratio.
	auto AddLayer = [this, Stack](const TCHAR* FitName, const TCHAR* ImageName)
	{
		UScaleBox* LayerFit = WidgetTree->ConstructWidget<UScaleBox>(UScaleBox::StaticClass(), FitName);
		LayerFit->SetStretch(EStretch::ScaleToFit);
		if (UOverlaySlot* LayerSlot = Stack->AddChildToOverlay(LayerFit))
		{
			LayerSlot->SetHorizontalAlignment(HAlign_Fill);
			LayerSlot->SetVerticalAlignment(VAlign_Fill);
		}

		UImage* Image = WidgetTree->ConstructWidget<UImage>(UImage::StaticClass(), ImageName);
		// Transparent until it has a texture: the default brush is a white square.
		Image->SetRenderOpacity(0.f);
		LayerFit->AddChild(Image);
		return Image;
	};
	LayerA = AddLayer(TEXT("GalleryFitA"), TEXT("GalleryImageA"));
	LayerB = AddLayer(TEXT("GalleryFitB"), TEXT("GalleryImageB"));

	CaptionText = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("GalleryCaption"));
	FSlateFontInfo Font = CaptionText->GetFont();
	Font.Size = 28;
	CaptionText->SetFont(Font);
	CaptionText->SetJustification(ETextJustify::Center);
	CaptionText->SetColorAndOpacity(FSlateColor(FLinearColor(0.85f, 0.87f, 0.90f, 1.f)));
	if (UVerticalBoxSlot* CaptionSlot = Column->AddChildToVerticalBox(CaptionText))
	{
		CaptionSlot->SetHorizontalAlignment(HAlign_Center);
		CaptionSlot->SetPadding(FMargin(0.f, 14.f, 0.f, 0.f));
	}
}

void UStartGallery::LoadNextFile()
{
	const FString& Path = PendingFiles[NextPending++];
	UTexture2D* Texture = FImageUtils::ImportFileAsTexture2D(Path);
	if (!Texture)
	{
		UE_LOG(LogTemp, Warning, TEXT("[UnrealVis] Gallery: could not decode %s -- skipped."), *Path);
		return;
	}
	Textures.Add(Texture);
	Captions.Add(GalleryCaptionFromFile(Path));
}

void UStartGallery::SetLayerImage(UImage* Layer, int32 ImageIndex)
{
	Layer->SetBrushFromTexture(Textures[ImageIndex], true);
}

void UStartGallery::NativeTick(const FGeometry& MyGeometry, float InDeltaTime)
{
	Super::NativeTick(MyGeometry, InDeltaTime);

	// A hitch (a level load, the first frames) must not swallow a whole fade in one step.
	const float Dt = FMath::Min(InDeltaTime, 0.1f);

	if (NextPending < PendingFiles.Num())
	{
		LoadNextFile();
	}

	UImage* Front = bFrontIsA ? LayerA : LayerB;
	UImage* Back = bFrontIsA ? LayerB : LayerA;
	if (!Front || !Back || !CaptionText)
	{
		return;
	}

	if (Current == INDEX_NONE)
	{
		if (Textures.Num() > 0)
		{
			Current = 0;
			SetLayerImage(Front, Current);
			Front->SetRenderOpacity(1.f);
			CaptionText->SetText(FText::FromString(Captions[Current]));
			HoldClock = 0.f;
		}
		return;
	}

	if (Textures.Num() < 2)
	{
		return;
	}

	if (!bFading)
	{
		HoldClock += Dt;
		if (HoldClock < GalleryHoldSeconds)
		{
			return;
		}
		Next = (Current + 1) % Textures.Num();
		SetLayerImage(Back, Next);
		Back->SetRenderOpacity(0.f);
		FadeClock = 0.f;
		bFading = true;
	}

	FadeClock += Dt;
	const float T = FMath::Clamp(FadeClock / GalleryFadeSeconds, 0.f, 1.f);
	const float Eased = T * T * (3.f - 2.f * T);
	Back->SetRenderOpacity(Eased);
	Front->SetRenderOpacity(1.f - Eased);

	// The caption fades out on the first half and back in, changed, on the second.
	const FString& Caption = Captions[T < 0.5f ? Current : Next];
	if (!CaptionText->GetText().ToString().Equals(Caption))
	{
		CaptionText->SetText(FText::FromString(Caption));
	}
	CaptionText->SetRenderOpacity(FMath::Abs(1.f - 2.f * T));

	if (T >= 1.f)
	{
		bFrontIsA = !bFrontIsA;
		Current = Next;
		bFading = false;
		HoldClock = 0.f;
	}
}

void UStartGallery::Poll()
{
	if (!GEngine)
	{
		return;
	}

	for (const FWorldContext& Context : GEngine->GetWorldContexts())
	{
		UWorld* World = Context.World();
		if (!World || !World->IsGameWorld() || !Context.GameViewport || !World->HasBegunPlay() || World->bIsTearingDown)
		{
			continue;
		}

		FString Why;
		const EGalleryAction Action = GalleryDecide(World, Why);

		UStartGallery* Widget = GGalleryWidget.Get();
		if (Widget && Widget->GetWorld() != World)
		{
			Widget = nullptr;
			GGalleryWidget.Reset();
		}

		switch (Action)
		{
		case EGalleryAction::Remove:
			// Removed, not hidden: the textures go with the widget, so nothing of it outlives the menu.
			if (Widget)
			{
				Widget->RemoveFromParent();
				GGalleryWidget.Reset();
			}
			break;

		case EGalleryAction::Pause:
			if (Widget && Widget->GetVisibility() != ESlateVisibility::Collapsed)
			{
				Widget->SetVisibility(ESlateVisibility::Collapsed);
			}
			break;

		case EGalleryAction::Show:
			if (!Widget)
			{
				if (GalleryFiles().Num() == 0)
				{
					Why = FString::Printf(TEXT("nothing to show: no images in %s"), *GalleryDirectory());
					break;
				}
				Widget = CreateWidget<UStartGallery>(World, UStartGallery::StaticClass());
				if (!Widget)
				{
					Why = TEXT("could not create the widget");
					break;
				}
				GGalleryWidget = Widget;
			}
			if (!Widget->IsInViewport())
			{
				Widget->AddToViewport(GalleryZOrder);
			}
			if (Widget->GetVisibility() != ESlateVisibility::HitTestInvisible)
			{
				Widget->SetVisibility(ESlateVisibility::HitTestInvisible);
			}
			break;
		}

		if (Why != GGalleryDecision)
		{
			UE_LOG(LogTemp, Log, TEXT("[UnrealVis] Gallery: %s"), *Why);
			GGalleryDecision = Why;
		}

		// The app has one game world. Further ones are PIE clients, which the gallery does not serve.
		return;
	}
}

FString UStartGallery::DescribeState()
{
	const UStartGallery* Widget = GGalleryWidget.Get();
	FString WidgetState = TEXT("no widget");
	if (Widget)
	{
		WidgetState = FString::Printf(TEXT("widget %s, %d of %d image(s) decoded, on image %d"),
			Widget->GetVisibility() == ESlateVisibility::Collapsed ? TEXT("paused") : TEXT("on screen"),
			Widget->Textures.Num(), Widget->PendingFiles.Num(), Widget->Current);
	}
	return FString::Printf(TEXT("%s | %s | %d file(s) in %s"), *GGalleryDecision, *WidgetState,
		GalleryFiles().Num(), *FPaths::ConvertRelativePathToFull(GalleryDirectory()));
}

void UnrealVisRegisterStartGallery()
{
	if (!GGalleryTicker.IsValid())
	{
		// 10 Hz: a page opened over the menu hides the gallery within a tenth of a second.
		GGalleryTicker = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateLambda([](float)
			{
				UStartGallery::Poll();
				return true;
			}),
			0.1f);
	}
}

void UnrealVisUnregisterStartGallery()
{
	if (GGalleryTicker.IsValid())
	{
		FTSTicker::RemoveTicker(GGalleryTicker);
		GGalleryTicker.Reset();
	}
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GStartGalleryCommand(
	TEXT("unrealvis.Gallery"),
	TEXT("unrealvis.Gallery [0|1] -- the dataset slideshow on the main menu. 0 takes it off screen (figures, "
		 "video), 1 lets it come back. No argument prints what it is doing and why."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(
		[](const TArray<FString>& Args, UWorld* World, FOutputDevice& Ar)
		{
			if (Args.Num() > 0)
			{
				UStartGallery::bEnabled = FCString::Atoi(*Args[0]) != 0;
				UStartGallery::Poll();
			}
			Ar.Logf(TEXT("[UnrealVis] Gallery: %s"), *UStartGallery::DescribeState());
		}));
